// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Monkey's Audio License Agreement (3 clause BSD)
//
// Copyright 2000-2027 Matthew T. Ashland. All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
// 1) Redistributions of source code must retain the above copyright notice,
// this list of conditions and the following disclaimer.
// 2) Redistributions in binary form must reproduce the above copyright
// notice, this list of conditions and the following disclaimer in the
// documentation and/or other materials provided with the distribution.
// 3) Neither the name of the copyright holder nor the names of its
// contributors may be used to endorse or promote products derived from this
// software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE FOR
// ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
// SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
// CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
// LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
// OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
// DAMAGE.
//
// Changed by CamelPlayer: written anew in Rust after the Monkey's Audio SDK 13.74.

const WINDOW: usize = 512;

#[derive(Debug, Clone)]
#[repr(align(64))]
struct Weights<const N: usize>([i16; N]);

#[derive(Debug, Clone)]
pub struct Filter<const N: usize, const SHIFT: u32> {
    weights: Weights<N>,
    samples: Vec<i16>,
    steps: Vec<i16>,
    at: usize,
    average: i32,
}

impl<const N: usize, const SHIFT: u32> Filter<N, SHIFT> {
    fn new() -> Self {
        Self {
            weights: Weights([0; N]),
            samples: vec![0; N + WINDOW],
            steps: vec![0; N + WINDOW],
            at: N,
            average: 0,
        }
    }

    fn start(&mut self) {
        self.weights.0.fill(0);
        self.samples[..N].fill(0);
        self.steps[..N].fill(0);
        self.at = N;
        self.average = 0;
    }

    #[inline(always)]
    fn next(&mut self, input: i32, old: bool, wide: bool) -> i32 {
        let before = self.at - N;
        let (Some(samples), Some(steps)) = (
            self.samples[before..].first_chunk(),
            self.steps[before..].first_chunk(),
        ) else {
            return input;
        };
        let sum = camel_simd::adapt(&mut self.weights.0, samples, steps, input);
        let half = 1 << (SHIFT - 1);
        let predicted = if wide {
            ((i64::from(sum) + i64::from(half)) >> SHIFT) as i32
        } else {
            sum.wrapping_add(half) >> SHIFT
        };
        let output = input.wrapping_add(predicted);
        let step = if old {
            self.weaken([4, 8]);
            4
        } else {
            self.weaken([1, 2, 8]);
            self.step(output.wrapping_abs())
        };
        self.steps[self.at] = (step * output.signum()) as i16;
        self.samples[self.at] = output.clamp(i16::MIN.into(), i16::MAX.into()) as i16;
        self.at += 1;
        if self.at == self.samples.len() {
            self.samples.copy_within(WINDOW.., 0);
            self.steps.copy_within(WINDOW.., 0);
            self.at = N;
        }
        output
    }

    #[inline(always)]
    fn weaken<const COUNT: usize>(&mut self, back: [usize; COUNT]) {
        for back in back {
            self.steps[self.at - back] >>= 1;
        }
    }

    #[inline(always)]
    fn step(&mut self, size: i32) -> i32 {
        let average = self.average;
        self.average = average.wrapping_add(size.wrapping_sub(average) / 16);
        if size > average.wrapping_mul(3) {
            32
        } else if size > average.wrapping_mul(4) / 3 {
            16
        } else {
            8
        }
    }
}

pub trait Filters: Clone {
    fn new() -> Self;
    fn start(&mut self);
    fn next(&mut self, coded: i32, old: bool, wide: bool) -> i32;
}

impl Filters for () {
    fn new() -> Self {}

    fn start(&mut self) {}

    #[inline(always)]
    fn next(&mut self, coded: i32, _old: bool, _wide: bool) -> i32 {
        coded
    }
}

impl<const N: usize, const SHIFT: u32> Filters for Filter<N, SHIFT> {
    fn new() -> Self {
        Self::new()
    }

    fn start(&mut self) {
        self.start();
    }

    #[inline(always)]
    fn next(&mut self, coded: i32, old: bool, wide: bool) -> i32 {
        self.next(coded, old, wide)
    }
}

impl<A: Filters, B: Filters> Filters for (A, B) {
    fn new() -> Self {
        (A::new(), B::new())
    }

    fn start(&mut self) {
        self.0.start();
        self.1.start();
    }

    #[inline(always)]
    fn next(&mut self, coded: i32, old: bool, wide: bool) -> i32 {
        self.1.next(self.0.next(coded, old, wide), old, wide)
    }
}

pub type Normal = Filter<16, 11>;
pub type High = Filter<64, 11>;
pub type ExtraHigh = (Filter<32, 10>, Filter<256, 13>);
pub type Insane = (Filter<16, 11>, (Filter<256, 13>, Filter<1280, 15>));

#[derive(Debug, Clone)]
pub struct Predictor<F> {
    version: u16,
    wide: bool,
    filters: F,
    own: [i32; 4],
    own_weights: [i32; 4],
    other: [i32; 5],
    other_weights: [i32; 5],
    last: i32,
    last_output: i32,
    last_other: i32,
}

impl<F: Filters> Predictor<F> {
    pub fn new(version: u16) -> Self {
        Self {
            version,
            wide: false,
            filters: F::new(),
            own: [0; 4],
            own_weights: [0; 4],
            other: [0; 5],
            other_weights: [0; 5],
            last: 0,
            last_output: 0,
            last_other: 0,
        }
    }

    pub fn uses_other(&self) -> bool {
        self.version >= 3950
    }

    pub fn start(&mut self, wide: bool) {
        self.wide = wide;
        self.filters.start();
        self.own = [0; 4];
        self.own_weights = [360, 317, -109, 98];
        self.other = [0; 5];
        self.other_weights = [0; 5];
        self.last = 0;
        self.last_output = 0;
        self.last_other = 0;
    }

    #[inline(always)]
    pub fn next(&mut self, coded: i32, other: i32) -> i32 {
        let old_steps = self.version < 3980;
        let input = self.filters.next(coded, old_steps, self.wide);
        let [a, b, c, _] = self.own;
        self.own = [self.last, self.last.wrapping_sub(a), b, c];
        let predicted = if self.uses_other() {
            let first = other.wrapping_sub(mostly(self.last_other));
            self.last_other = other;
            let [a, b, c, d, _] = self.other;
            self.other = [first, first.wrapping_sub(a), b, c, d];
            let predicted = if self.wide {
                let own: i64 = products(&self.own, &self.own_weights).sum();
                let other: i64 = products(&self.other, &self.other_weights).sum();
                ((own + (other >> 1)) >> 10) as i32
            } else {
                let own = wrapped(&self.own, &self.own_weights);
                let other = wrapped(&self.other, &self.other_weights);
                own.wrapping_add(other >> 1) >> 10
            };
            learn(&mut self.own_weights, &self.own, input, i32::signum);
            learn(&mut self.other_weights, &self.other, input, i32::signum);
            predicted
        } else {
            let predicted = wrapped(&self.own, &self.own_weights) >> 9;
            learn(&mut self.own_weights, &self.own, input, |value| {
                value >> 31 | 1
            });
            predicted
        };
        self.last = input.wrapping_add(predicted);
        self.last_output = self.last.wrapping_add(mostly(self.last_output));
        self.last_output
    }
}

fn mostly(value: i32) -> i32 {
    value.wrapping_mul(31) >> 5
}

fn products<'a>(values: &'a [i32], weights: &'a [i32]) -> impl Iterator<Item = i64> + 'a {
    values
        .iter()
        .zip(weights)
        .map(|(&value, &weight)| i64::from(value) * i64::from(weight))
}

fn wrapped<const N: usize>(values: &[i32; N], weights: &[i32; N]) -> i32 {
    (0..N).fold(0, |sum: i32, at| {
        sum.wrapping_add(values[at].wrapping_mul(weights[at]))
    })
}

fn learn<const N: usize>(
    weights: &mut [i32; N],
    values: &[i32; N],
    input: i32,
    sign: impl Fn(i32) -> i32,
) {
    let direction = input.signum();
    for (weight, &value) in weights.iter_mut().zip(values) {
        *weight = weight.wrapping_add(sign(value) * direction);
    }
}
