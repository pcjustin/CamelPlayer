// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! The inner loops of camel_codecs that the compiler does not turn into vector instructions by itself, kept apart since
//! they need unsafe code, which camel_codecs forbids. Every function here is safe to call.

mod lanes;

use lanes::{Lanes, Sum};

/// The longest predictor.
pub const LONGEST: usize = 32;

/// Turns residuals into samples in place: to each is added the sum of the samples before it times the coefficients, the
/// nearest sample's first, shifted down by `shift`. `samples` begins with LONGEST places of no meaning, then as many
/// samples as there are coefficients, then the residuals. `narrow` says that no sum exceeds 32 bits. Sums wrap.
///
/// # Panics
/// With more than LONGEST coefficients, or `samples` too short to hold what it begins with.
pub fn predict(coefficients: &[i32], shift: u32, narrow: bool, samples: &mut [i32]) {
    assert!(coefficients.len() <= LONGEST && samples.len() >= LONGEST + coefficients.len());
    #[cfg(all(target_arch = "x86_64", not(miri)))]
    if std::arch::is_x86_feature_detected!("avx2") {
        // SAFETY: the processor has AVX2.
        return unsafe { lanes::avx2::predict(coefficients, shift, narrow, samples) };
    }
    #[cfg(all(target_arch = "aarch64", not(miri)))]
    return by_width::<lanes::neon::Narrow4, lanes::neon::Wide4>(
        coefficients,
        shift,
        narrow,
        samples,
    );
    #[cfg(any(miri, not(target_arch = "aarch64")))]
    by_width::<[i32; 4], [i64; 4]>(coefficients, shift, narrow, samples);
}

/// Turns packed 24-bit samples, `BIG` with their top byte first, into words.
///
/// # Panics
/// Unless `bytes` holds three bytes for each of `out`.
pub fn widen<const BIG: bool>(bytes: &[u8], out: &mut [i32]) {
    assert!(bytes.len() == out.len() * 3);
    #[cfg(all(target_arch = "x86_64", not(miri)))]
    if std::arch::is_x86_feature_detected!("avx2") {
        // SAFETY: the processor has AVX2.
        return unsafe { lanes::avx2::widen::<BIG>(bytes, out) };
    }
    #[cfg(all(target_arch = "aarch64", not(miri)))]
    return in_fours::<BIG>(bytes, out, lanes::neon::shuffle);
    #[cfg(any(miri, not(target_arch = "aarch64")))]
    in_fours::<BIG>(bytes, out, |bytes, places| {
        std::array::from_fn(|at| {
            let byte = |place: usize| bytes.get(usize::from(places[at * 4 + place]));
            i32::from_le_bytes(std::array::from_fn(|p| byte(p).copied().unwrap_or(0)))
        })
    });
}

/// `shuffle` gives the bytes at the places named, 0 for a place past them.
#[inline(always)]
fn in_fours<const BIG: bool>(
    bytes: &[u8],
    out: &mut [i32],
    shuffle: impl Fn(&[u8; 16], &[u8; 16]) -> [i32; 4],
) {
    const NONE: u8 = 0x80;
    const PLACES: [[u8; 16]; 2] = [
        [NONE, 0, 1, 2, NONE, 3, 4, 5, NONE, 6, 7, 8, NONE, 9, 10, 11],
        [NONE, 2, 1, 0, NONE, 5, 4, 3, NONE, 8, 7, 6, NONE, 11, 10, 9],
    ];
    let places = &PLACES[usize::from(BIG)];
    // Sixteen bytes are read for each twelve, so the last samples are left over.
    let fours = out.len().saturating_sub(2) / 4;
    let (most, rest) = out.split_at_mut(fours * 4);
    for (at, four) in most.as_chunks_mut::<4>().0.iter_mut().enumerate() {
        let Some(group) = bytes[at * 12..].first_chunk() else {
            return;
        };
        *four = shuffle(group, places).map(|top| top >> 8);
    }
    for (sample, &[a, b, c]) in rest.iter_mut().zip(bytes[fours * 12..].as_chunks().0) {
        let bytes = if BIG { [0, c, b, a] } else { [0, a, b, c] };
        *sample = i32::from_le_bytes(bytes) >> 8;
    }
}

#[inline(always)]
fn by_width<N: Lanes<Sum = i32>, W: Lanes<Sum = i64>>(
    c: &[i32],
    shift: u32,
    narrow: bool,
    samples: &mut [i32],
) {
    match narrow {
        true => by_order::<N>(c, shift, samples),
        false => by_order::<W>(c, shift, samples),
    }
}

// An order in between takes the next with zeros: the samples they multiply lie in the places of no meaning.
#[inline(always)]
fn by_order<L: Lanes>(coefficients: &[i32], shift: u32, samples: &mut [i32]) {
    match coefficients.len() {
        0..=4 => rounds::<4, L>(coefficients, shift, samples),
        5..=8 => rounds::<8, L>(coefficients, shift, samples),
        9..=12 => rounds::<12, L>(coefficients, shift, samples),
        13..=16 => rounds::<16, L>(coefficients, shift, samples),
        _ => rounds::<LONGEST, L>(coefficients, shift, samples),
    }
}

/// Four samples a round. Each waits for the one before it, so the samples of this round and the last are multiplied one by
/// one; those before are known in time to be multiplied for all four at once.
#[inline(always)]
fn rounds<const N: usize, L: Lanes>(coefficients: &[i32], shift: u32, samples: &mut [i32]) {
    let coefficient = |at: usize| coefficients.get(at).copied().unwrap_or(0);
    let [c0, c1, c2, c3, c4, c5, c6] = std::array::from_fn(coefficient);
    let rows: [L::Row; N] =
        std::array::from_fn(|back| L::row(std::array::from_fn(|ahead| coefficient(back + ahead))));
    let mut at = LONGEST + coefficients.len();
    while at + 4 <= samples.len() {
        let (before, rest) = samples.split_at_mut(at);
        let (Some(before), Some(group)) = (before.last_chunk::<N>(), rest.first_chunk_mut::<4>())
        else {
            return;
        };
        let mut sums = L::none();
        for back in (4..N).rev() {
            sums = sums.add(before[N - 1 - back], rows[back]);
        }
        let [sum_a, sum_b, sum_c, sum_d] = sums.lanes();
        let [w, x, y, z] = [before[N - 4], before[N - 3], before[N - 2], before[N - 1]];
        let sum = sum_a.plus(w, c3).plus(x, c2).plus(y, c1).plus(z, c0);
        let a = group[0].wrapping_add(sum.shifted(shift));
        let sum = sum_b
            .plus(w, c4)
            .plus(x, c3)
            .plus(y, c2)
            .plus(z, c1)
            .plus(a, c0);
        let b = group[1].wrapping_add(sum.shifted(shift));
        let sum = sum_c
            .plus(w, c5)
            .plus(x, c4)
            .plus(y, c3)
            .plus(z, c2)
            .plus(a, c1)
            .plus(b, c0);
        let c = group[2].wrapping_add(sum.shifted(shift));
        let sum = sum_d
            .plus(w, c6)
            .plus(x, c5)
            .plus(y, c4)
            .plus(z, c3)
            .plus(a, c2)
            .plus(b, c1)
            .plus(c, c0);
        let d = group[3].wrapping_add(sum.shifted(shift));
        *group = [a, b, c, d];
        at += 4;
    }
    for at in at..samples.len() {
        samples[at] =
            samples[at].wrapping_add(sum::<L::Sum>(coefficients, &samples[..at]).shifted(shift));
    }
}

fn sum<S: Sum>(coefficients: &[i32], before: &[i32]) -> S {
    let pairs = coefficients.iter().zip(before.iter().rev());
    pairs.fold(S::default(), |sum, (&coefficient, &sample)| {
        sum.plus(sample, coefficient)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn numbers() -> impl FnMut() -> u32 {
        let mut state = 0x9E37_79B9u32;
        move || {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            state
        }
    }

    fn plainly<S: Sum>(coefficients: &[i32], shift: u32, samples: &mut [i32]) {
        for at in LONGEST + coefficients.len()..samples.len() {
            samples[at] =
                samples[at].wrapping_add(sum::<S>(coefficients, &samples[..at]).shifted(shift));
        }
    }

    #[test]
    fn packed_samples_keep_their_value() {
        let mut next = numbers();
        for length in (0..40).chain([1000]) {
            let wanted: Vec<i32> = (0..length).map(|_| next() as i32 >> 8).collect();
            let little: Vec<u8> =
                (wanted.iter().flat_map(|v| v.to_le_bytes()[..3].to_vec())).collect();
            let big: Vec<u8> =
                (wanted.iter().flat_map(|v| v.to_be_bytes()[1..].to_vec())).collect();
            let mut got = vec![0; length];
            widen::<false>(&little, &mut got);
            assert_eq!(got, wanted);
            got.fill(0);
            widen::<true>(&big, &mut got);
            assert_eq!(got, wanted);
        }
    }

    #[test]
    fn every_order_gives_what_the_formula_does() {
        let mut next = numbers();
        for order in 0..=LONGEST {
            for (narrow, length) in [(true, 41), (false, 43), (true, 2), (false, 0)] {
                let shift = next() % 16;
                let coefficients: Vec<i32> = (0..order).map(|_| next() as i32 >> 17).collect();
                let samples: Vec<i32> = (0..LONGEST + order + length)
                    .map(|_| next() as i32 >> 8)
                    .collect();
                let (mut wanted, mut got) = (samples.clone(), samples);
                match narrow {
                    true => plainly::<i32>(&coefficients, shift, &mut wanted),
                    false => plainly::<i64>(&coefficients, shift, &mut wanted),
                }
                predict(&coefficients, shift, narrow, &mut got);
                assert_eq!(got, wanted, "order {order}, narrow {narrow}");
            }
        }
    }
}
