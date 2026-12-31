// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

mod lanes;

use lanes::{Lanes, Sum};

pub const LONGEST: usize = 32;

pub struct Predictor {
    coefficients: [i32; LONGEST + 4],
    order: usize,
    shift: u32,
    narrow_to: i64,
}

impl Predictor {
    pub fn new(coefficients: &[i32], shift: u32, depth: u32) -> Self {
        assert!(coefficients.len() <= LONGEST);
        let mut padded = [0; LONGEST + 4];
        padded[..coefficients.len()].copy_from_slice(coefficients);
        Self {
            coefficients: padded,
            order: coefficients.len(),
            shift,
            narrow_to: (i64::from(i32::MAX) >> shift) - 1 - (1 << (depth - 1)),
        }
    }

    #[inline]
    pub fn run<E>(
        &self,
        samples: &mut [i32],
        fill: impl FnMut(&mut [i32]) -> Result<(), E>,
    ) -> Result<(), E> {
        assert!(samples.len() >= LONGEST + self.order);
        #[cfg(all(target_arch = "x86_64", not(miri)))]
        if std::arch::is_x86_feature_detected!("avx2") {
            let mut fill = fill;
            fill(&mut samples[LONGEST + self.order..])?;
            return unsafe { lanes::avx2::predict(self, samples, |_| Ok(())) };
        }
        #[cfg(all(target_arch = "aarch64", not(miri)))]
        return by_order::<lanes::neon::Narrow4, lanes::neon::Wide4, E>(self, samples, fill);
        #[cfg(any(miri, not(target_arch = "aarch64")))]
        by_order::<[i32; 4], [i64; 4], E>(self, samples, fill)
    }

    pub fn run_one_by_one(&self, samples: &mut [i32]) {
        let coefficients = &self.coefficients[..self.order];
        for at in LONGEST + self.order..samples.len() {
            let predicted = sum::<i64>(coefficients, &samples[..at]).shifted(self.shift);
            samples[at] = samples[at].wrapping_add(predicted);
        }
    }
}

#[inline]
pub fn adapt<const N: usize>(
    weights: &mut [i16; N],
    samples: &[i16; N],
    steps: &[i16; N],
    input: i32,
) -> i32 {
    #[cfg(all(target_arch = "x86_64", not(miri)))]
    if N.is_multiple_of(lanes::avx2::ADAPTED_AT_ONCE) && std::arch::is_x86_feature_detected!("avx2")
    {
        return unsafe { lanes::avx2::adapt(weights, samples, steps, input) };
    }
    #[cfg(all(target_arch = "aarch64", not(miri)))]
    if N.is_multiple_of(lanes::neon::ADAPTED_AT_ONCE) {
        return lanes::neon::adapt(weights, samples, steps, input);
    }
    by_sign(weights, samples, steps, input)
}

#[inline(always)]
fn by_sign<const N: usize>(
    weights: &mut [i16; N],
    samples: &[i16; N],
    steps: &[i16; N],
    input: i32,
) -> i32 {
    match input.signum() {
        1 => adapted(weights, samples, steps, i16::wrapping_add),
        -1 => adapted(weights, samples, steps, i16::wrapping_sub),
        _ => adapted(weights, samples, steps, |weight, _| weight),
    }
}

#[inline(always)]
fn adapted<const N: usize>(
    weights: &mut [i16; N],
    samples: &[i16; N],
    steps: &[i16; N],
    step: impl Fn(i16, i16) -> i16,
) -> i32 {
    let mut sum = 0i32;
    for ((weight, &sample), &by) in weights.iter_mut().zip(samples).zip(steps) {
        sum = sum.wrapping_add(i32::from(*weight) * i32::from(sample));
        *weight = step(*weight, by);
    }
    sum
}

const CRC: [[u32; 256]; 8] = {
    let mut tables = [[0; 256]; 8];
    let mut byte = 0;
    while byte < 256 {
        let mut crc = byte as u32;
        let mut bit = 0;
        while bit < 8 {
            crc = crc >> 1 ^ if crc & 1 != 0 { 0xEDB8_8320 } else { 0 };
            bit += 1;
        }
        tables[0][byte] = crc;
        byte += 1;
    }
    let mut byte = 0;
    while byte < 256 {
        let mut table = 1;
        while table < 8 {
            let before = tables[table - 1][byte];
            tables[table][byte] = before >> 8 ^ tables[0][(before & 0xFF) as usize];
            table += 1;
        }
        byte += 1;
    }
    tables
};

#[inline(always)]
fn crc32_of_bytes<const N: usize>(crc: u32, bytes: [u8; N]) -> u32 {
    let mut mixed = bytes;
    for (byte, of_crc) in mixed.iter_mut().zip(crc.to_le_bytes()) {
        *byte ^= of_crc;
    }
    let rest = if N < 4 { crc >> (8 * N) } else { 0 };
    (0..N).fold(rest, |crc, at| {
        crc ^ CRC[N - 1 - at][usize::from(mixed[at])]
    })
}

pub fn crc32_of_16(crc: u32, samples: &[i16]) -> u32 {
    #[cfg(all(target_arch = "aarch64", not(miri)))]
    if std::arch::is_aarch64_feature_detected!("crc") {
        return unsafe { lanes::neon::crc32_of_16(crc, samples) };
    }
    crc32_of_16_by_tables(crc, samples)
}

fn crc32_of_16_by_tables(crc: u32, samples: &[i16]) -> u32 {
    let (fours, rest) = samples.as_chunks::<4>();
    let crc = fours.iter().fold(crc, |crc, four| {
        let [[a, b], [c, d], [e, f], [g, h]] = four.map(i16::to_le_bytes);
        crc32_of_bytes(crc, [a, b, c, d, e, f, g, h])
    });
    rest.iter().fold(crc, |crc, &sample| {
        crc32_of_bytes(crc, sample.to_le_bytes())
    })
}

pub fn crc32_of_24(crc: u32, samples: &[i32]) -> u32 {
    #[cfg(all(target_arch = "aarch64", not(miri)))]
    if std::arch::is_aarch64_feature_detected!("crc") {
        return unsafe { lanes::neon::crc32_of_24(crc, samples) };
    }
    crc32_of_24_by_tables(crc, samples)
}

fn crc32_of_24_by_tables(crc: u32, samples: &[i32]) -> u32 {
    samples.iter().fold(crc, |crc, &sample| {
        let [a, b, c, _] = sample.to_le_bytes();
        crc32_of_bytes(crc, [a, b, c])
    })
}

pub const fn fold_keys(polynomial: u16) -> [u64; 2] {
    let mut keys = [0; 2];
    let mut power = 1u16;
    let mut exponent = 0;
    while exponent < 192 {
        power = power << 1 ^ if power & 0x8000 != 0 { polynomial } else { 0 };
        exponent += 1;
        if exponent == 128 {
            keys[0] = power as u64;
        }
    }
    keys[1] = power as u64;
    keys
}

pub fn folded(bytes: &[u8], keys: [u64; 2]) -> Option<([u8; 16], &[u8])> {
    let (first, more) = bytes.split_first_chunk::<16>()?;
    #[cfg(all(target_arch = "x86_64", not(miri)))]
    if std::arch::is_x86_feature_detected!("pclmulqdq")
        && std::arch::is_x86_feature_detected!("ssse3")
    {
        return Some(unsafe { lanes::avx2::folded(first, more, keys) });
    }
    #[cfg(all(target_arch = "aarch64", not(miri)))]
    if std::arch::is_aarch64_feature_detected!("aes") {
        return Some(unsafe { lanes::neon::folded(first, more, keys) });
    }
    let _ = (first, more, keys);
    None
}

pub fn widen<const BIG: bool>(bytes: &[u8], out: &mut [i32]) {
    assert!(bytes.len() == out.len() * 3);
    #[cfg(all(target_arch = "x86_64", not(miri)))]
    if std::arch::is_x86_feature_detected!("avx2") {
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
fn by_order<N: Lanes<Sum = i32>, W: Lanes<Sum = i64>, E>(
    predictor: &Predictor,
    samples: &mut [i32],
    fill: impl FnMut(&mut [i32]) -> Result<(), E>,
) -> Result<(), E> {
    match predictor.order {
        0..=8 => rounds::<8, N, W, E>(predictor, samples, fill),
        9..=12 => rounds::<12, N, W, E>(predictor, samples, fill),
        13..=16 => rounds::<16, N, W, E>(predictor, samples, fill),
        _ => rounds::<LONGEST, N, W, E>(predictor, samples, fill),
    }
}

#[inline(always)]
fn rows<const N: usize, L: Lanes>(predictor: &Predictor) -> [L::Row; N] {
    std::array::from_fn(|back| {
        L::row(std::array::from_fn(|ahead| {
            predictor.coefficients[back + ahead]
        }))
    })
}

#[inline(always)]
fn largest(residuals: &[i32]) -> i64 {
    residuals
        .iter()
        .fold(0, |bits, &r| bits | (r ^ r >> 31))
        .into()
}

#[inline(always)]
fn rounds<const N: usize, A: Lanes<Sum = i32>, W: Lanes<Sum = i64>, E>(
    predictor: &Predictor,
    samples: &mut [i32],
    mut fill: impl FnMut(&mut [i32]) -> Result<(), E>,
) -> Result<(), E> {
    let shift = predictor.shift;
    let near: [i32; 7] = std::array::from_fn(|at| predictor.coefficients[at]);
    let narrow_rows = rows::<N, A>(predictor);
    let wide_rows = rows::<N, W>(predictor);
    let mut at = LONGEST + predictor.order;
    let mut newest: [i32; 4] = std::array::from_fn(|back| samples[at - 4 + back]);
    while at + 4 <= samples.len() {
        let (before, rest) = samples.split_at_mut(at);
        let (Some(before), Some(group)) = (before.last_chunk::<N>(), rest.first_chunk_mut::<4>())
        else {
            break;
        };
        fill(group)?;
        newest = if largest(group) <= predictor.narrow_to {
            round::<N, A>(&narrow_rows, near, shift, before, newest, *group)
        } else {
            round::<N, W>(&wide_rows, near, shift, before, newest, *group)
        };
        *group = newest;
        at += 4;
    }
    fill(&mut samples[at..])?;
    let coefficients = &predictor.coefficients[..predictor.order];
    for at in at..samples.len() {
        let predicted = if largest(&samples[at..=at]) <= predictor.narrow_to {
            sum::<i32>(coefficients, &samples[..at]).shifted(shift)
        } else {
            sum::<i64>(coefficients, &samples[..at]).shifted(shift)
        };
        samples[at] = samples[at].wrapping_add(predicted);
    }
    Ok(())
}

#[inline(always)]
fn round<const N: usize, L: Lanes>(
    rows: &[L::Row; N],
    [c0, c1, c2, c3, c4, c5, c6]: [i32; 7],
    shift: u32,
    before: &[i32; N],
    [w, x, y, z]: [i32; 4],
    group: [i32; 4],
) -> [i32; 4] {
    let mut sums = L::none();
    for back in (4..N).rev() {
        sums = sums.add(before[N - 1 - back], rows[back]);
    }
    let [sum_a, sum_b, sum_c, sum_d] = sums.lanes();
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
    [a, b, c, d]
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
                let (mut wanted, mut got, mut one_by_one) =
                    (samples.clone(), samples.clone(), samples);
                match narrow {
                    true => plainly::<i32>(&coefficients, shift, &mut wanted),
                    false => plainly::<i64>(&coefficients, shift, &mut wanted),
                }
                let mut predictor = Predictor::new(&coefficients, shift, 1);
                predictor.narrow_to = if narrow { i64::MAX } else { -1 };
                assert_eq!(predictor.run(&mut got, |_| Ok::<(), ()>(())), Ok(()));
                assert_eq!(got, wanted, "order {order}, narrow {narrow}");
                if !narrow {
                    predictor.run_one_by_one(&mut one_by_one);
                    assert_eq!(one_by_one, wanted, "order {order}, one by one");
                }
            }
        }
    }

    #[test]
    fn folded_bytes_have_the_remainder_of_the_whole() {
        const POLYNOMIAL: u16 = 0x8005;
        fn remainder(bytes: &[u8]) -> u16 {
            bytes.iter().fold(0, |crc, &byte| {
                (0..8).fold(crc ^ u16::from(byte) << 8, |crc, _| {
                    crc << 1 ^ if crc & 0x8000 != 0 { POLYNOMIAL } else { 0 }
                })
            })
        }
        assert_eq!(remainder(b"123456789"), 0xFEE8);
        let keys = fold_keys(POLYNOMIAL);
        let mut next = numbers();
        for length in [0, 15, 16, 17, 31, 32, 33, 48, 100, 4099] {
            let bytes: Vec<u8> = (0..length).map(|_| next() as u8).collect();
            if let Some((head, rest)) = folded(&bytes, keys) {
                assert_eq!(rest.len(), length % 16);
                let short = [&head[..], rest].concat();
                assert_eq!(remainder(&short), remainder(&bytes), "length {length}");
            }
        }
    }

    #[test]
    fn a_checksum_is_the_same_bit_by_bit_by_tables_and_in_parts() {
        fn bit_by_bit(crc: u32, bytes: impl Iterator<Item = u8>) -> u32 {
            bytes.fold(crc, |crc, byte| {
                (0..8).fold(crc ^ u32::from(byte), |crc, _| {
                    crc >> 1 ^ if crc & 1 != 0 { 0xEDB8_8320 } else { 0 }
                })
            })
        }
        assert_eq!(!bit_by_bit(!0, b"123456789".iter().copied()), 0xCBF4_3926);
        let mut next = numbers();
        for length in [0, 1, 3, 4, 7, 8, 9, 31, 64, 1001] {
            let narrow: Vec<i16> = (0..length).map(|_| next() as i16).collect();
            let wide: Vec<i32> = (0..length).map(|_| next() as i32 >> 8).collect();
            let start = next();
            let of_narrow = bit_by_bit(start, narrow.iter().flat_map(|one| one.to_le_bytes()));
            let three = |one: &i32| one.to_le_bytes().into_iter().take(3);
            let of_wide = bit_by_bit(start, wide.iter().flat_map(three));
            assert_eq!(crc32_of_16(start, &narrow), of_narrow);
            assert_eq!(crc32_of_16_by_tables(start, &narrow), of_narrow);
            assert_eq!(crc32_of_24(start, &wide), of_wide);
            assert_eq!(crc32_of_24_by_tables(start, &wide), of_wide);
            for cut in [0, length / 3, length] {
                let first = crc32_of_16(start, &narrow[..cut]);
                assert_eq!(crc32_of_16(first, &narrow[cut..]), of_narrow);
                let first = crc32_of_24(start, &wide[..cut]);
                assert_eq!(crc32_of_24(first, &wide[cut..]), of_wide);
            }
        }
    }

    #[test]
    fn a_filter_step_sums_the_old_weights_and_moves_them_by_the_sign() {
        let mut next = numbers();
        fn checked<const N: usize>(next: &mut impl FnMut() -> u32) {
            let mut taken = || -> [i16; N] { std::array::from_fn(|_| next() as i16) };
            let (weights, samples, steps) = (taken(), taken(), taken());
            let products = weights.iter().zip(&samples);
            let sum = products.fold(0i32, |sum, (&weight, &sample)| {
                sum.wrapping_add(i32::from(weight) * i32::from(sample))
            });
            for (input, sign) in [(70_000, 1i16), (0, 0), (-1, -1)] {
                let mut moved = weights;
                assert_eq!(adapt(&mut moved, &samples, &steps, input), sum);
                let wanted = weights.iter().zip(&steps);
                let wanted = wanted.map(|(&w, &step)| w.wrapping_add(step.wrapping_mul(sign)));
                assert_eq!(moved.to_vec(), wanted.collect::<Vec<_>>());
            }
        }
        checked::<8>(&mut next);
        checked::<16>(&mut next);
        checked::<48>(&mut next);
        checked::<80>(&mut next);
        checked::<32>(&mut next);
        checked::<64>(&mut next);
        checked::<256>(&mut next);
        checked::<1280>(&mut next);
    }
}
