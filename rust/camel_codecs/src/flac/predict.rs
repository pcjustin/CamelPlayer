// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

pub const HISTORY: usize = camel_simd::LONGEST;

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

fn sum_up<const N: usize>(first: &[i32], rest: &mut [i32]) {
    let mut row: [i32; N] = std::array::from_fn(|at| first[at]);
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

pub fn linear(coefficients: &[i32], shift: u32, depth: u32, samples: &mut [i32]) {
    let residuals = &samples[HISTORY + coefficients.len()..];
    let largest = residuals.iter().fold(0, |bits, &r| bits | (r ^ r >> 31)) as u64;
    let narrow = (largest + 1 + (1 << (depth - 1))) << shift <= i32::MAX as u64;
    camel_simd::predict(coefficients, shift, narrow, samples);
}
