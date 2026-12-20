// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! The predictors (RFC 9639 §9.2.5, §9.2.6), which turn residuals into samples in place. Sums wrap: a frame whose
//! samples exceed its depth is damaged.

/// The places before a channel's first sample; the longest predictor reads this many.
pub const HISTORY: usize = camel_simd::LONGEST;

/// `samples` begins with HISTORY places of no meaning, then `order` samples, then the residuals.
pub fn fixed(order: usize, samples: &mut [i32]) {
    let (first, rest) = samples[HISTORY..].split_at_mut(order);
    match order {
        1 => sum_up::<1>(first, rest),
        2 => sum_up::<2>(first, rest),
        3 => sum_up::<3>(first, rest),
        4 => sum_up::<4>(first, rest),
        _ => {}
    }
}

/// The residual of order N is the N-th difference of the samples.
fn sum_up<const N: usize>(first: &[i32], rest: &mut [i32]) {
    let mut row: [i32; N] = std::array::from_fn(|at| first[at]);
    // The last sample, its change, the change of that and so on.
    let last: [i32; N] = std::array::from_fn(|level| {
        let last = row[N - 1];
        for at in (level + 1..N).rev() {
            row[at] = row[at].wrapping_sub(row[at - 1]);
        }
        last
    });
    let mut last = last;
    for sample in rest {
        let mut value = *sample;
        for sum in last.iter_mut().rev() {
            *sum = sum.wrapping_add(value);
            value = *sum;
        }
        *sample = value;
    }
}

/// `coefficients` begin with the last sample's; `depth` is that of the samples.
pub fn linear(coefficients: &[i32], shift: u32, depth: u32, samples: &mut [i32]) {
    // A prediction is a sample less its residual, so in a valid frame it is no larger than both together, and a sum that
    // fits in 32 bits comes out right even if its parts wrapped on the way.
    let residuals = &samples[HISTORY + coefficients.len()..];
    let largest = residuals.iter().fold(0, |bits, &r| bits | (r ^ r >> 31)) as u64;
    let narrow = (largest + 1 + (1 << (depth - 1))) << shift <= i32::MAX as u64;
    camel_simd::predict(coefficients, shift, narrow, samples);
}
