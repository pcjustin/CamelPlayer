// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Copyright (C) 2018 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at:
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// Originally developed and contributed by Ittiam Systems Pvt. Ltd, Bangalore
//
// Changed by CamelPlayer: written anew in Rust after libxaac 0.1.14.

use std::f32::consts::FRAC_1_SQRT_2;
use std::f64::consts::PI;
use std::sync::LazyLock;

pub const LONG: usize = 1024;
pub const SHORT: usize = 128;
const FLAT: usize = (LONG - SHORT) / 2;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Sequence {
    Long,
    Start,
    Short,
    Stop,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Window {
    pub sequence: Sequence,
    pub kaiser: bool,
}

#[cfg(target_arch = "aarch64")]
#[inline(always)]
pub fn fma(a: f32, b: f32, c: f32) -> f32 {
    a.mul_add(b, c)
}
#[cfg(not(target_arch = "aarch64"))]
#[inline(always)]
pub fn fma(a: f32, b: f32, c: f32) -> f32 {
    a * b + c
}

pub type Point = (f32, f32);

#[inline(always)]
fn add(a: Point, b: Point) -> Point {
    (a.0 + b.0, a.1 + b.1)
}

#[inline(always)]
fn sub(a: Point, b: Point) -> Point {
    (a.0 - b.0, a.1 - b.1)
}

#[inline(always)]
pub fn times(a: Point, by: Point) -> Point {
    (fma(-a.1, by.1, a.0 * by.0), fma(a.1, by.0, a.0 * by.1))
}

#[inline(always)]
fn minus_i(a: Point) -> Point {
    (a.1, -a.0)
}

#[inline(always)]
fn eighth(a: Point) -> Point {
    ((a.0 + a.1) * FRAC_1_SQRT_2, (a.1 - a.0) * FRAC_1_SQRT_2)
}

#[inline(always)]
pub fn four(a: Point, b: Point, c: Point, d: Point) -> [Point; 4] {
    let (even, odd) = (add(a, c), add(b, d));
    let (even_less, odd_less) = (sub(a, c), minus_i(sub(b, d)));
    [
        add(even, odd),
        add(even_less, odd_less),
        sub(even, odd),
        sub(even_less, odd_less),
    ]
}

#[inline(always)]
pub fn eight(points: [Point; 8]) -> [Point; 8] {
    let [a, b, c, d] = four(points[0], points[2], points[4], points[6]);
    let [e, f, g, h] = four(points[1], points[3], points[5], points[7]);
    let (f, g, h) = (eighth(f), minus_i(g), eighth(minus_i(h)));
    [
        add(a, e),
        add(b, f),
        add(c, g),
        add(d, h),
        sub(a, e),
        sub(b, f),
        sub(c, g),
        sub(d, h),
    ]
}

#[derive(Clone, Copy)]
struct Complex<const COLUMNS: usize> {
    re: [[f32; COLUMNS]; 8],
    im: [[f32; COLUMNS]; 8],
}

impl<const COLUMNS: usize> Complex<COLUMNS> {
    const ZERO: Self = Self {
        re: [[0.0; COLUMNS]; 8],
        im: [[0.0; COLUMNS]; 8],
    };

    fn turned(part: impl Fn(usize, usize) -> f64) -> Self {
        let mut out = Self::ZERO;
        for row in 0..8 {
            for column in 0..COLUMNS {
                let (im, re) = (-2.0 * PI * part(row, column)).sin_cos();
                out.re[row][column] = re as f32;
                out.im[row][column] = im as f32;
            }
        }
        out
    }

    #[inline(never)]
    fn eights<const TURN: bool>(&self, turns: &Self, to: &mut Self) {
        for n in 0..COLUMNS {
            let out = eight(std::array::from_fn(|row| {
                (self.re[row][n], self.im[row][n])
            }));
            (to.re[0][n], to.im[0][n]) = out[0];
            for row in 1..8 {
                let turn = (turns.re[row][n], turns.im[row][n]);
                let out = if TURN {
                    times(out[row], turn)
                } else {
                    out[row]
                };
                (to.re[row][n], to.im[row][n]) = out;
            }
        }
    }
}

fn turn_over<const COLUMNS: usize>(from: &[[f32; COLUMNS]; 8], to: &mut [[f32; COLUMNS]; 8]) {
    let (blocks, _) = to.as_flattened_mut().as_chunks_mut::<8>();
    for (column, out) in blocks.iter_mut().enumerate() {
        for row in 0..8 {
            out[row] = from[row][column];
        }
    }
}

fn turn_blocks_over<const COLUMNS: usize>(
    from: &[[f32; COLUMNS]; 8],
    to: &mut [[f32; COLUMNS]; 8],
) {
    let (blocks, _) = to.as_flattened_mut().as_chunks_mut::<8>();
    for (n, out) in blocks.iter_mut().enumerate() {
        out.copy_from_slice(&from[n % 8][n / 8 * 8..][..8]);
    }
}

struct Transform<const COLUMNS: usize> {
    twist: Complex<COLUMNS>,
    turns: Complex<COLUMNS>,
    block_turns: Complex<COLUMNS>,
}

struct Scratch<const COLUMNS: usize>(Complex<COLUMNS>, Complex<COLUMNS>);

pub struct Room {
    long: Scratch<{ LONG / 16 }>,
    short: Scratch<{ SHORT / 16 }>,
    wave: [f32; LONG],
    whole: [f32; 2 * LONG],
}

impl Room {
    pub const NEW: Self = Self {
        long: Scratch(Complex::ZERO, Complex::ZERO),
        short: Scratch(Complex::ZERO, Complex::ZERO),
        wave: [0.0; LONG],
        whole: [0.0; 2 * LONG],
    };
}

impl<const COLUMNS: usize> Transform<COLUMNS> {
    const HALF: usize = COLUMNS * 8;

    fn new() -> Self {
        let place = |row: usize, column: usize| 8 * (row * COLUMNS + column) + 1;
        Self {
            twist: Complex::turned(|row, n| place(row, n) as f64 / (32 * Self::HALF) as f64),
            turns: Complex::turned(|row, n| (row * n) as f64 / Self::HALF as f64),
            block_turns: Complex::turned(|row, n| (row * (n / 8)) as f64 / COLUMNS as f64),
        }
    }

    #[inline(never)]
    fn before(&self, spectrum: &[f32], out: &mut Complex<COLUMNS>) {
        let (pairs, _) = spectrum.as_chunks::<2>();
        let twist = &self.twist;
        let (rows, _) = pairs.as_chunks::<COLUMNS>();
        for (row, (evens, odds)) in rows.iter().zip(rows.iter().rev()).enumerate().take(8) {
            for n in 0..COLUMNS {
                let x = (evens[n][0], odds[COLUMNS - 1 - n][1]);
                let x = times(x, (twist.re[row][n], twist.im[row][n]));
                (out.re[row][n], out.im[row][n]) = x;
            }
        }
    }

    #[inline(never)]
    fn after(&self, from: &Complex<COLUMNS>, out: &mut [f32]) {
        let (pairs, _) = out.as_chunks_mut::<2>();
        let twist = &self.twist;
        let (rows, _) = pairs.as_chunks_mut::<COLUMNS>();
        for (row, out) in rows.iter_mut().enumerate().take(8) {
            let back = 7 - row;
            for (n, pair) in out.iter_mut().enumerate() {
                let m = COLUMNS - 1 - n;
                let x = (from.re[row][n], from.im[row][n]);
                let y = (from.re[back][m], from.im[back][m]);
                *pair = [
                    times(x, (twist.re[row][n], twist.im[row][n])).0,
                    -times(y, (twist.re[back][m], twist.im[back][m])).1,
                ];
            }
        }
    }

    fn cosines(&self, spectrum: &[f32], scratch: &mut Scratch<COLUMNS>, out: &mut [f32]) {
        let Scratch(a, b) = scratch;
        self.before(spectrum, a);
        a.eights::<true>(&self.turns, b);
        turn_over(&b.re, &mut a.re);
        turn_over(&b.im, &mut a.im);
        if COLUMNS > 8 {
            a.eights::<true>(&self.block_turns, b);
            turn_blocks_over(&b.re, &mut a.re);
            turn_blocks_over(&b.im, &mut a.im);
        }
        a.eights::<false>(&self.turns, b);
        self.after(b, out);
    }
}

fn sine<const N: usize>() -> [f32; N] {
    std::array::from_fn(|n| (PI / (2 * N) as f64 * (n as f64 + 0.5)).sin() as f32)
}

fn kaiser<const N: usize>(alpha: f64) -> [f32; N] {
    let bessel = |x: f64| {
        let (mut sum, mut term) = (1.0, 1.0);
        for k in 1..60 {
            term *= (x / f64::from(2 * k)).powi(2);
            sum += term;
        }
        sum
    };
    let value = |n: usize| {
        let place = 2.0 * n as f64 / N as f64 - 1.0;
        bessel(PI * alpha * (1.0 - place * place).max(0.0).sqrt())
    };
    let whole: f64 = (0..=N).map(value).sum();
    let mut sum = 0.0;
    std::array::from_fn(|n| {
        sum += value(n);
        (sum / whole).sqrt() as f32
    })
}

struct Shared {
    long: Transform<{ LONG / 16 }>,
    short: Transform<{ SHORT / 16 }>,
    long_windows: [[f32; LONG]; 2],
    short_windows: [[f32; SHORT]; 2],
}

static SHARED: LazyLock<Shared> = LazyLock::new(|| Shared {
    long: Transform::new(),
    short: Transform::new(),
    long_windows: [sine(), kaiser(4.0)],
    short_windows: [sine(), kaiser(6.0)],
});

#[derive(Clone)]
pub struct Overlap {
    tail: [f32; LONG],
    kaiser: bool,
}

impl Overlap {
    pub const EMPTY: Self = Self {
        tail: [0.0; LONG],
        kaiser: false,
    };

    pub fn sound(
        &mut self,
        spectrum: &[f32; LONG],
        window: Window,
        room: &mut Room,
        out: &mut [f32; LONG],
    ) {
        const HALF: usize = LONG / 2;
        let shared = &*SHARED;
        let before = usize::from(self.kaiser);
        let after = usize::from(window.kaiser);
        self.kaiser = window.kaiser;
        if window.sequence == Sequence::Short {
            self.short(spectrum, before, after, room, out);
            return;
        }
        let wave = &mut room.wave;
        shared.long.cosines(spectrum, &mut room.long, wave);
        let [low, high] = halves::<HALF>(wave);
        let [out_low, out_high] = halves_mut::<HALF>(out);
        let [tail_low, tail_high] = halves_mut::<HALF>(&mut self.tail);
        if window.sequence == Sequence::Stop {
            let rise = &shared.short_windows[before];
            out_low[..FLAT].copy_from_slice(&tail_low[..FLAT]);
            for n in 0..FLAT {
                out_high[HALF - 1 - n] = tail_high[HALF - 1 - n] - high[n];
            }
            for n in FLAT..HALF {
                let place = n - FLAT;
                out_low[n] = tail_low[n] + rise[place] * high[n];
                out_high[HALF - 1 - n] =
                    tail_high[HALF - 1 - n] - rise[SHORT - 1 - place] * high[n];
            }
        } else {
            let [rise, fall] = halves::<HALF>(&shared.long_windows[before]);
            for n in 0..HALF {
                out_low[n] = tail_low[n] + rise[n] * high[n];
                out_high[n] = tail_high[n] - fall[n] * high[HALF - 1 - n];
            }
        }
        if window.sequence == Sequence::Start {
            let rise = &shared.short_windows[after];
            for n in 0..FLAT {
                tail_low[n] = -low[HALF - 1 - n];
                tail_high[HALF - 1 - n] = 0.0;
            }
            for n in FLAT..HALF {
                let place = n - FLAT;
                tail_low[n] = -rise[SHORT - 1 - place] * low[HALF - 1 - n];
                tail_high[HALF - 1 - n] = -rise[place] * low[HALF - 1 - n];
            }
        } else {
            let [rise, fall] = halves::<HALF>(&shared.long_windows[after]);
            for n in 0..HALF {
                tail_low[n] = -fall[HALF - 1 - n] * low[HALF - 1 - n];
                tail_high[n] = -rise[HALF - 1 - n] * low[n];
            }
        }
    }

    fn short(
        &mut self,
        spectrum: &[f32; LONG],
        before: usize,
        after: usize,
        room: &mut Room,
        out: &mut [f32; LONG],
    ) {
        const HALF: usize = SHORT / 2;
        let shared = &*SHARED;
        let whole = &mut room.whole;
        whole[..LONG].copy_from_slice(&self.tail);
        whole[LONG..].fill(0.0);
        let [fall_low, fall_high] = halves::<HALF>(&shared.short_windows[after]);
        let [mut rise_low, mut rise_high] = halves::<HALF>(&shared.short_windows[before]);
        let mut wave = [0.0; SHORT];
        for (index, lines) in spectrum.as_chunks::<SHORT>().0.iter().enumerate() {
            shared.short.cosines(lines, &mut room.short, &mut wave);
            let [low, high] = halves::<HALF>(&wave);
            let place = &mut whole[FLAT + index * SHORT..][..2 * SHORT];
            let (first, second) = place.split_at_mut(SHORT);
            let [one, two] = halves_mut::<HALF>(first);
            let [three, four] = halves_mut::<HALF>(second);
            for n in 0..HALF {
                let m = HALF - 1 - n;
                one[n] += rise_low[n] * high[n];
                two[n] -= rise_high[n] * high[m];
                three[n] -= fall_high[m] * low[m];
                four[n] -= fall_low[m] * low[n];
            }
            (rise_low, rise_high) = (fall_low, fall_high);
        }
        out.copy_from_slice(&whole[..LONG]);
        self.tail.copy_from_slice(&whole[LONG..]);
    }
}

fn halves<const HALF: usize>(x: &[f32]) -> [&[f32; HALF]; 2] {
    match x.as_chunks::<HALF>().0 {
        [low, high, ..] => [low, high],
        _ => [&[0.0; HALF]; 2],
    }
}

fn halves_mut<const HALF: usize>(x: &mut [f32]) -> [&mut [f32; HALF]; 2] {
    match x.as_chunks_mut::<HALF>().0 {
        [low, high, ..] => [low, high],
        _ => unreachable!(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn agrees<const COLUMNS: usize>() {
        let size = 16 * COLUMNS;
        let mut state = 7u32;
        let lines: Vec<f32> = (0..size)
            .map(|_| {
                state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                (state >> 16) as f32 / 32768.0 - 1.0
            })
            .collect();
        let mut out = vec![0.0; size];
        let mut scratch = Scratch(Complex::ZERO, Complex::ZERO);
        Transform::<COLUMNS>::new().cosines(&lines, &mut scratch, &mut out);
        for (n, &found) in out.iter().enumerate() {
            let sum: f64 = lines
                .iter()
                .enumerate()
                .map(|(k, &x)| {
                    let turn = ((2 * n + 1) * (2 * k + 1)) % (8 * size);
                    f64::from(x) * (PI * turn as f64 / (4 * size) as f64).cos()
                })
                .sum();
            assert!((sum - f64::from(found)).abs() < 1e-4, "{n}: {sum} {found}");
        }
    }

    #[test]
    fn the_transforms_are_the_sums_of_cosines() {
        agrees::<{ LONG / 16 }>();
        agrees::<{ SHORT / 16 }>();
    }
}
