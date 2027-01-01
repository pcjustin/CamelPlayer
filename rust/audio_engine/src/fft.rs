// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! 64-bit float FFTs of power-of-two sizes for the convolver: a complex transform and a real
//! transform of twice its size built on it. Plans are made once; transforms never allocate.

use std::f64::consts::PI;
use std::ops::{Add, AddAssign, Mul, Sub};

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub(crate) struct Complex {
    pub re: f64,
    pub im: f64,
}

impl Complex {
    pub(crate) const ZERO: Complex = Complex { re: 0.0, im: 0.0 };

    pub(crate) fn new(re: f64, im: f64) -> Self {
        Complex { re, im }
    }

    // e^(i·angle)
    pub(crate) fn unit(angle: f64) -> Self {
        let (sin, cos) = angle.sin_cos();
        Complex::new(cos, sin)
    }

    pub(crate) fn conj(self) -> Self {
        Complex::new(self.re, -self.im)
    }

    pub(crate) fn norm(self) -> f64 {
        self.re.hypot(self.im)
    }

    pub(crate) fn scale(self, factor: f64) -> Self {
        Complex::new(self.re * factor, self.im * factor)
    }

    pub(crate) fn div(self, other: Complex) -> Self {
        let d = other.re * other.re + other.im * other.im;
        Complex::new(
            (self.re * other.re + self.im * other.im) / d,
            (self.im * other.re - self.re * other.im) / d,
        )
    }
}

impl Add for Complex {
    type Output = Complex;
    fn add(self, other: Complex) -> Complex {
        Complex::new(self.re + other.re, self.im + other.im)
    }
}

impl AddAssign for Complex {
    fn add_assign(&mut self, other: Complex) {
        self.re += other.re;
        self.im += other.im;
    }
}

impl Sub for Complex {
    type Output = Complex;
    fn sub(self, other: Complex) -> Complex {
        Complex::new(self.re - other.re, self.im - other.im)
    }
}

impl Mul for Complex {
    type Output = Complex;
    fn mul(self, other: Complex) -> Complex {
        Complex::new(
            self.re * other.re - self.im * other.im,
            self.re * other.im + self.im * other.re,
        )
    }
}

// A complex FFT of `n` points, n a power of two.
struct ComplexFft {
    n: usize,
    reversed: Vec<u32>,
    twiddles_by_pass: Vec<Vec<QuarterTwiddles>>,
}

struct QuarterTwiddles {
    of_half_block: Complex,
    of_block: Complex,
    of_block_a_quarter_on: Complex,
}

const POINTS_SWEPT_PASS_BY_PASS: usize = 1 << 10;

impl ComplexFft {
    fn new(n: usize) -> Self {
        assert!(n.is_power_of_two() && u32::try_from(n).is_ok());
        let bits = n.trailing_zeros();
        let unit = |k: usize| Complex::unit(-2.0 * PI * k as f64 / n as f64);
        let mut twiddles_by_pass = Vec::new();
        let mut block = if bits.is_multiple_of(2) { 4 } else { 8 };
        while block <= n {
            let (quarter, step) = (block / 4, n / block);
            twiddles_by_pass.push(
                (0..quarter)
                    .map(|k| QuarterTwiddles {
                        of_half_block: unit(2 * k * step),
                        of_block: unit(k * step),
                        of_block_a_quarter_on: unit((k + quarter) * step),
                    })
                    .collect(),
            );
            block *= 4;
        }
        ComplexFft {
            n,
            reversed: (0..n)
                .map(|i| {
                    if bits == 0 {
                        0
                    } else {
                        (i.reverse_bits() >> (usize::BITS - bits)) as u32
                    }
                })
                .collect(),
            twiddles_by_pass,
        }
    }

    fn starts_with_pairs(&self) -> bool {
        !self.n.trailing_zeros().is_multiple_of(2)
    }

    fn transform_bit_reversed(&self, data: &mut [Complex]) {
        debug_assert_eq!(data.len(), self.n);
        self.merge_block(data, self.twiddles_by_pass.len());
    }

    fn merge_block(&self, data: &mut [Complex], passes: usize) {
        if passes > 0 && data.len() > POINTS_SWEPT_PASS_BY_PASS {
            for quarter in data.chunks_exact_mut(data.len() / 4) {
                self.merge_block(quarter, passes - 1);
            }
            merge_quarters(data, &self.twiddles_by_pass[passes - 1]);
            return;
        }
        if self.starts_with_pairs() {
            for pair in data.as_chunks_mut::<2>().0 {
                let (a, b) = (pair[0], pair[1]);
                pair[0] = a + b;
                pair[1] = a - b;
            }
        }
        for twiddles in &self.twiddles_by_pass[..passes] {
            for block in data.chunks_exact_mut(4 * twiddles.len()) {
                merge_quarters(block, twiddles);
            }
        }
    }

    fn transform_to_bit_reversed(&self, data: &mut [Complex]) {
        debug_assert_eq!(data.len(), self.n);
        self.split_block(data, self.twiddles_by_pass.len());
    }

    fn split_block(&self, data: &mut [Complex], passes: usize) {
        if passes > 0 && data.len() > POINTS_SWEPT_PASS_BY_PASS {
            split_quarters(data, &self.twiddles_by_pass[passes - 1]);
            for quarter in data.chunks_exact_mut(data.len() / 4) {
                self.split_block(quarter, passes - 1);
            }
            return;
        }
        for twiddles in self.twiddles_by_pass[..passes].iter().rev() {
            for block in data.chunks_exact_mut(4 * twiddles.len()) {
                split_quarters(block, twiddles);
            }
        }
        if self.starts_with_pairs() {
            for pair in data.as_chunks_mut::<2>().0 {
                let (a, b) = (pair[0], pair[1]);
                pair[0] = a + b;
                pair[1] = a - b;
            }
        }
    }

    #[cfg(test)]
    fn bit_reversed_to_natural(&self, data: &mut [Complex]) {
        for (i, &j) in self.reversed.iter().enumerate() {
            if i < j as usize {
                data.swap(i, j as usize);
            }
        }
    }
}

fn split_quarters(data: &mut [Complex], twiddles: &[QuarterTwiddles]) {
    let (low, high) = data.split_at_mut(data.len() / 2);
    let (first, second) = low.split_at_mut(low.len() / 2);
    let (third, fourth) = high.split_at_mut(high.len() / 2);
    let quarters = first.iter_mut().zip(second).zip(third).zip(fourth);
    for ((((a, b), c), d), w) in quarters.zip(twiddles) {
        let (a1, c1) = (*a + *c, (*a - *c) * w.of_block);
        let (b1, d1) = (*b + *d, (*b - *d) * w.of_block_a_quarter_on);
        *a = a1 + b1;
        *b = (a1 - b1) * w.of_half_block;
        *c = c1 + d1;
        *d = (c1 - d1) * w.of_half_block;
    }
}

fn merge_quarters(data: &mut [Complex], twiddles: &[QuarterTwiddles]) {
    let (low, high) = data.split_at_mut(data.len() / 2);
    let (first, second) = low.split_at_mut(low.len() / 2);
    let (third, fourth) = high.split_at_mut(high.len() / 2);
    let quarters = first.iter_mut().zip(second).zip(third).zip(fourth);
    for ((((a, b), c), d), w) in quarters.zip(twiddles) {
        let (b1, d1) = (*b * w.of_half_block, *d * w.of_half_block);
        let (a1, b2) = (*a + b1, *a - b1);
        let (c1, d2) = (*c + d1, *c - d1);
        let (c2, d3) = (c1 * w.of_block, d2 * w.of_block_a_quarter_on);
        *a = a1 + c2;
        *c = a1 - c2;
        *b = b2 + d3;
        *d = b2 - d3;
    }
}

/// A real FFT of `n` points (a power of two, at least 2) giving `n / 2 + 1` bins, through a complex FFT of `n / 2`.
pub(crate) struct RealFft {
    n: usize,
    half: ComplexFft,
    twiddles_bit_reversed: Vec<Complex>,
}

impl RealFft {
    pub(crate) fn new(n: usize) -> Self {
        assert!(n.is_power_of_two() && n >= 2);
        let half = ComplexFft::new(n / 2);
        RealFft {
            n,
            twiddles_bit_reversed: half
                .reversed
                .iter()
                .map(|&k| Complex::unit(-2.0 * PI * f64::from(k) / n as f64))
                .collect(),
            half,
        }
    }

    pub(crate) fn position_of_bin(&self, bin: usize) -> usize {
        self.half
            .reversed
            .get(bin)
            .map_or(bin, |&position| position as usize)
    }

    pub(crate) fn forward_unordered(
        &self,
        input: &[f64],
        output: &mut Spectrum,
        scratch: &mut [Complex],
    ) {
        let m = self.n / 2;
        let scratch = &mut scratch[..m];
        for (z, pair) in scratch.iter_mut().zip(input.as_chunks::<2>().0) {
            *z = Complex::new(pair[0], pair[1]);
        }
        self.half.transform_to_bit_reversed(scratch);
        let dc = scratch[0];
        (output.re[0], output.im[0]) = (dc.re + dc.im, 0.0);
        (output.re[m], output.im[m]) = (dc.re - dc.im, 0.0);
        let mut low = 1;
        while low < m {
            let octave = low..2 * low;
            let mirrored = scratch[octave.clone()].iter().rev();
            let bins = output.re[octave.clone()]
                .iter_mut()
                .zip(&mut output.im[octave.clone()]);
            let twiddles = &self.twiddles_bit_reversed[octave.clone()];
            for (((bin, &w), &zk), zc) in bins.zip(twiddles).zip(&scratch[octave]).zip(mirrored) {
                let zc = zc.conj();
                let even = (zk + zc).scale(0.5);
                let odd = (zk - zc) * Complex::new(0.0, -0.5);
                let value = even + w * odd;
                (*bin.0, *bin.1) = (value.re, value.im);
            }
            low *= 2;
        }
    }

    pub(crate) fn inverse_unordered(
        &self,
        input: &Spectrum,
        output: &mut [f64],
        scratch: &mut [Complex],
    ) {
        let m = self.n / 2;
        let scratch = &mut scratch[..m];
        let bin = |at: usize| Complex::new(input.re[at], input.im[at]);
        scratch[0] = unordered_bin_to_half(bin(0), bin(m), self.twiddles_bit_reversed[0]);
        let mut low = 1;
        while low < m {
            let octave = low..2 * low;
            let bins = input.re[octave.clone()]
                .iter()
                .zip(&input.im[octave.clone()]);
            let mirrored = bins.clone().rev();
            let twiddles = &self.twiddles_bit_reversed[octave.clone()];
            let halves = scratch[octave].iter_mut();
            for (((z, &w), a), b) in halves.zip(twiddles).zip(bins).zip(mirrored) {
                *z = unordered_bin_to_half(Complex::new(*a.0, *a.1), Complex::new(*b.0, *b.1), w);
            }
            low *= 2;
        }
        self.half.transform_bit_reversed(scratch);
        let scale = 1.0 / m as f64;
        for (pair, z) in output.as_chunks_mut::<2>().0.iter_mut().zip(scratch.iter()) {
            let z = z.conj().scale(scale);
            pair[0] = z.re;
            pair[1] = z.im;
        }
    }
}

#[derive(Clone)]
pub(crate) struct Spectrum {
    re: Vec<f64>,
    im: Vec<f64>,
}

impl Spectrum {
    pub(crate) fn zeros(bins: usize) -> Self {
        Spectrum {
            re: vec![0.0; bins],
            im: vec![0.0; bins],
        }
    }

    pub(crate) fn clear(&mut self) {
        self.re.fill(0.0);
        self.im.fill(0.0);
    }

    pub(crate) fn bin(&self, at: usize) -> Complex {
        Complex::new(self.re[at], self.im[at])
    }

    pub(crate) fn add_product(&mut self, a: &Spectrum, b: &Spectrum) {
        let factors = a.re.iter().zip(&a.im).zip(b.re.iter().zip(&b.im));
        let sums = self.re.iter_mut().zip(&mut self.im);
        for ((re, im), ((ar, ai), (br, bi))) in sums.zip(factors) {
            *re += ar * br - ai * bi;
            *im += ar * bi + ai * br;
        }
    }
}

fn unordered_bin_to_half(bin: Complex, mirrored: Complex, twiddle: Complex) -> Complex {
    let b = mirrored.conj();
    let even = (bin + b).scale(0.5);
    let odd = ((bin - b) * twiddle.conj()).scale(0.5);
    // The inverse of a forward transform by conjugation: conj(FFT(conj(Z))).
    (even + Complex::new(-odd.im, odd.re)).conj()
}

#[cfg(test)]
mod tests {
    use super::{Complex, ComplexFft, RealFft, Spectrum};
    use std::f64::consts::PI;

    fn noise(n: usize, seed: u64) -> Vec<f64> {
        let mut state = seed;
        (0..n)
            .map(|_| {
                state = state
                    .wrapping_mul(6_364_136_223_846_793_005)
                    .wrapping_add(1_442_695_040_888_963_407);
                (state >> 11) as f64 / (1u64 << 53) as f64 - 0.5
            })
            .collect()
    }

    fn dft(input: &[f64]) -> Vec<Complex> {
        let n = input.len();
        (0..=n / 2)
            .map(|k| {
                input
                    .iter()
                    .enumerate()
                    .fold(Complex::ZERO, |sum, (t, &x)| {
                        sum + Complex::unit(-2.0 * PI * (k * t) as f64 / n as f64).scale(x)
                    })
            })
            .collect()
    }

    fn stage_by_stage(data: &mut [Complex]) {
        let n = data.len();
        let mut size = 2;
        while size <= n {
            let half = size / 2;
            for start in (0..n).step_by(size) {
                for k in 0..half {
                    let w = Complex::unit(-2.0 * PI * (k * (n / size)) as f64 / n as f64);
                    let a = data[start + k];
                    let b = data[start + k + half] * w;
                    data[start + k] = a + b;
                    data[start + k + half] = a - b;
                }
            }
            size *= 2;
        }
    }

    #[test]
    fn passes_of_four_give_what_stages_of_two_give() {
        for bits in 0..=13 {
            let n = 1usize << bits;
            let values = noise(2 * n, 7 + n as u64);
            let mut merged: Vec<Complex> = values
                .as_chunks::<2>()
                .0
                .iter()
                .map(|v| Complex::new(v[0], v[1]))
                .collect();
            let mut staged = merged.clone();
            let fft = ComplexFft::new(n);
            fft.transform_bit_reversed(&mut merged);
            stage_by_stage(&mut staged);
            assert_eq!(merged, staged, "n {n}");

            let mut split = merged.clone();
            fft.transform_to_bit_reversed(&mut split);
            fft.bit_reversed_to_natural(&mut split);
            fft.bit_reversed_to_natural(&mut staged);
            stage_by_stage(&mut staged);
            for (got, want) in split.iter().zip(&staged) {
                assert!((*got - *want).norm() < 1e-9 * n as f64, "n {n}");
            }
        }
    }

    #[test]
    fn the_real_transform_matches_the_definition_and_inverts() {
        for n in [2, 4, 8, 64, 256, 1024] {
            let fft = RealFft::new(n);
            let input = noise(n, n as u64);
            let mut bins = Spectrum::zeros(n / 2 + 1);
            let mut scratch = vec![Complex::ZERO; n / 2];
            fft.forward_unordered(&input, &mut bins, &mut scratch);
            for (k, want) in dft(&input).into_iter().enumerate() {
                let got = bins.bin(fft.position_of_bin(k));
                assert!((got - want).norm() < 1e-9 * n as f64, "n {n}");
            }
            let mut back = vec![0.0; n];
            fft.inverse_unordered(&bins, &mut back, &mut scratch);
            for (got, want) in back.iter().zip(&input) {
                assert!((got - want).abs() < 1e-12, "n {n}");
            }
        }
    }
}
