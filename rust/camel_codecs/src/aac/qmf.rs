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

use super::extension_tables::PROTOTYPE;
use super::filterbank::{eight, fma, four, times, Point, LONG};
use std::f64::consts::PI;
use std::sync::LazyLock;

pub const SLOTS: usize = 32;
pub const HISTORY: usize = 2;
pub const AHEAD: usize = 6;
pub const ROOM: usize = HISTORY + AHEAD + SLOTS;
pub const LOW_BANDS: usize = 32;
pub const BANDS: usize = 64;
pub const LANES: usize = 4;
const PARTS: usize = 4;
const GROUP: usize = PARTS * LANES;

const WINDOW: usize = 640;
const NARROW_WINDOW: usize = WINDOW / 2;
const NARROW_TURN: usize = 2 * LOW_BANDS;
const NARROW_KEPT: usize = NARROW_WINDOW - LOW_BANDS;
const PAST: usize = 9;

type Lanes = [f32; LANES];
type Group = [Lanes; PARTS];

#[derive(Clone, Copy)]
pub struct Slots {
    pub re: [f32; ROOM],
    pub im: [f32; ROOM],
}

impl Slots {
    pub const ZERO: Self = Self {
        re: [0.0; ROOM],
        im: [0.0; ROOM],
    };
}

#[derive(Clone, Copy)]
struct Wide<const ROWS: usize, const COLUMNS: usize> {
    re: [[Group; COLUMNS]; ROWS],
    im: [[Group; COLUMNS]; ROWS],
}

impl<const ROWS: usize, const COLUMNS: usize> Wide<ROWS, COLUMNS> {
    const ZERO: Self = Self {
        re: [[[[0.0; LANES]; PARTS]; COLUMNS]; ROWS],
        im: [[[[0.0; LANES]; PARTS]; COLUMNS]; ROWS],
    };

    #[inline(always)]
    fn at(&self, place: usize) -> [&[f32]; 2] {
        let (row, column) = (place / COLUMNS, place % COLUMNS);
        [&self.re, &self.im].map(|part| part[row][column].as_flattened())
    }

    #[inline(always)]
    fn at_mut(&mut self, place: usize) -> [&mut [f32]; 2] {
        let (row, column) = (place / COLUMNS, place % COLUMNS);
        [&mut self.re, &mut self.im].map(|part| part[row][column].as_flattened_mut())
    }
}

struct Transform<const ROWS: usize> {
    from: Wide<ROWS, 8>,
    between: Wide<ROWS, 8>,
    out: Wide<8, ROWS>,
}

impl<const ROWS: usize> Transform<ROWS> {
    const EMPTY: Self = Self {
        from: Wide::ZERO,
        between: Wide::ZERO,
        out: Wide::ZERO,
    };
}

pub struct Workspace {
    analysis: Transform<4>,
    synthesis: Transform<8>,
    folded: [[[f32; SLOTS]; LOW_BANDS]; 2],
    sums: [[f32; SLOTS]; BANDS],
}

impl Workspace {
    pub const EMPTY: Self = Self {
        analysis: Transform::EMPTY,
        synthesis: Transform::EMPTY,
        folded: [[[0.0; SLOTS]; LOW_BANDS]; 2],
        sums: [[0.0; SLOTS]; BANDS],
    };
}

fn turn(part: f64) -> Point {
    let (im, re) = (-2.0 * PI * part).sin_cos();
    (re as f32, im as f32)
}

type Mix = [[f32; 2]; 2];

struct Shared {
    window: [f32; WINDOW],
    turns_32: [[Point; 8]; 8],
    turns_64: [[Point; 8]; 8],
    analysis_before: [Mix; LOW_BANDS],
    analysis_after: [(usize, Mix); LOW_BANDS],
    synthesis_before: [(usize, Mix); BANDS],
    synthesis_after: [Mix; BANDS],
    narrow_turns: [[Point; LOW_BANDS]; NARROW_TURN],
}

static SHARED: LazyLock<Shared> = LazyLock::new(|| {
    let turns = |size: usize| {
        std::array::from_fn(|n| std::array::from_fn(|k| turn((n * k) as f64 / size as f64)))
    };
    let half = |k: usize| k as f64 + 0.5;
    let place = |band: usize, bands: usize| match band % 2 {
        0 => (band / 2, 1.0),
        _ => (bands - 1 - band / 2, -1.0),
    };
    Shared {
        window: std::array::from_fn(|n| {
            let value = PROTOTYPE[n.min(WINDOW - n)];
            if n / 128 % 2 == 1 {
                -value
            } else {
                value
            }
        }),
        turns_32: turns(32),
        turns_64: turns(64),
        analysis_before: std::array::from_fn(|n| {
            let (re, im) = turn(n as f64 / 128.0);
            [[2.0 * re, -2.0 * im], [2.0 * im, 2.0 * re]]
        }),
        analysis_after: std::array::from_fn(|k| {
            let (re, im) = turn(half(k) / 256.0);
            let (place, sign) = place(k, LOW_BANDS);
            (place, [[-sign * im, re], [sign * re, im]])
        }),
        synthesis_before: std::array::from_fn(|k| {
            let (re, im) = turn(127.5 * half(k) / 128.0);
            let (re, im) = (re / BANDS as f32, im / BANDS as f32);
            let (place, sign) = place(k, BANDS);
            (place, [[sign * im, sign * re], [re, -im]])
        }),
        synthesis_after: std::array::from_fn(|n| {
            let (re, im) = turn(n as f64 / 256.0);
            [[im, re], [-re, im]]
        }),
        narrow_turns: std::array::from_fn(|n| {
            std::array::from_fn(|k| {
                let (re, im) = turn(-half(k) * (2.0 * n as f64 - 127.5) / 128.0);
                (re / BANDS as f32, im / BANDS as f32)
            })
        }),
    }
});

#[inline(always)]
fn fourier<const ROWS: usize>(
    room: &mut Transform<ROWS>,
    turns: &[[Point; 8]; 8],
    first: impl Fn([Point; ROWS]) -> [Point; ROWS],
) {
    let Transform { from, between, out } = room;
    for column in 0..8 {
        for part in 0..PARTS {
            for n in 0..LANES {
                let done = first(std::array::from_fn(|row| {
                    let (re, im) = (&from.re[row][column], &from.im[row][column]);
                    (re[part][n], im[part][n])
                }));
                for row in 0..ROWS {
                    let point = times(done[row], turns[column][row]);
                    let (re, im) = (&mut between.re[row][column], &mut between.im[row][column]);
                    (re[part][n], im[part][n]) = point;
                }
            }
        }
    }
    for row in 0..ROWS {
        for part in 0..PARTS {
            for n in 0..LANES {
                let done = eight(std::array::from_fn(|column| {
                    let (re, im) = (&between.re[row][column], &between.im[row][column]);
                    (re[part][n], im[part][n])
                }));
                for column in 0..8 {
                    let (re, im) = (&mut out.re[column][row], &mut out.im[column][row]);
                    (re[part][n], im[part][n]) = done[column];
                }
            }
        }
    }
}

#[inline(always)]
fn stretch<const SIZE: usize>(row: &[f32], at: usize) -> &[f32; SIZE] {
    row[at..].first_chunk().unwrap_or(&[0.0; SIZE])
}

#[inline(never)]
pub fn woven([a, b, c, d]: [&[f32]; LANES], out: &mut [[f32; LANES]]) {
    for ((((out, a), b), c), d) in out.iter_mut().zip(a).zip(b).zip(c).zip(d) {
        *out = [*a, *b, *c, *d];
    }
}

#[inline(never)]
pub fn unwoven(from: &[[f32; LANES]], [a, b, c, d]: [&mut [f32]; LANES]) {
    for ((((from, a), b), c), d) in from.iter().zip(a).zip(b).zip(c).zip(d) {
        [*a, *b, *c, *d] = *from;
    }
}

type Taps<'a, const COUNT: usize> = [(&'a [f32; SLOTS], f32); COUNT];

#[inline(always)]
fn windowed<const COUNT: usize>(taps: Taps<COUNT>, out: &mut [f32; SLOTS]) {
    for (slot, out) in out.iter_mut().enumerate() {
        *out = taps
            .iter()
            .fold(0.0, |sum, (row, by)| fma(row[slot], *by, sum));
    }
}

#[inline(always)]
fn mixed(re: &[f32], im: &[f32], mix: &Mix, out: [&mut [f32]; 2]) {
    for (out, [by_re, by_im]) in out.into_iter().zip(mix) {
        let from = re
            .as_chunks::<LANES>()
            .0
            .iter()
            .zip(im.as_chunks::<LANES>().0);
        let out = out.as_chunks_mut::<LANES>().0.iter_mut();
        for (out, (x, y)) in out.zip(from).take(PARTS) {
            *out = std::array::from_fn(|n| fma(x[n], *by_re, y[n] * by_im));
        }
    }
}

pub struct Analysis {
    rows: [[f32; PAST + SLOTS]; LOW_BANDS],
}

impl Analysis {
    pub const NEW: Self = Self {
        rows: [[0.0; PAST + SLOTS]; LOW_BANDS],
    };

    pub fn run(&mut self, wave: &[f32; LONG], out: &mut [Slots; LOW_BANDS], room: &mut Workspace) {
        const LAST: usize = LOW_BANDS - 1;
        let shared = &*SHARED;
        for row in &mut self.rows {
            row.copy_within(SLOTS.., 0);
        }
        for (n, rows) in self.rows.as_chunks_mut::<4>().0.iter_mut().enumerate() {
            let square: [[f32; LANES]; SLOTS] =
                std::array::from_fn(|slot| *stretch(wave, slot * LOW_BANDS + LANES * n));
            unwoven(&square, rows.each_mut().map(|row| &mut row[PAST..]));
        }
        for (part, folded) in room.folded.iter_mut().enumerate() {
            for (n, folded) in folded.iter_mut().enumerate() {
                let row = &self.rows[LAST - n];
                let taps: Taps<5> = std::array::from_fn(|step| {
                    let by = shared.window[2 * (n + part * LOW_BANDS) + 128 * step];
                    (stretch(row, PAST - part - 2 * step), by)
                });
                windowed(taps, folded);
            }
        }
        for first in (0..SLOTS).step_by(GROUP) {
            let [odd, even] = &room.folded;
            for (n, by) in shared.analysis_before.iter().enumerate() {
                let out = room.analysis.from.at_mut(n);
                mixed(&even[n][first..], &odd[n][first..], by, out);
            }
            fourier(&mut room.analysis, &shared.turns_32, |[a, b, c, d]| {
                four(a, b, c, d)
            });
            let at = HISTORY + AHEAD + first;
            for (band, out) in out.iter_mut().enumerate() {
                let (place, by) = &shared.analysis_after[band];
                let [re, im] = room.analysis.out.at(*place);
                mixed(re, im, by, [&mut out.re[at..], &mut out.im[at..]]);
            }
        }
    }
}

pub struct Synthesis {
    rows: [[[f32; PAST + SLOTS]; 2]; BANDS],
}

impl Synthesis {
    pub const NEW: Self = Self {
        rows: [[[0.0; PAST + SLOTS]; 2]; BANDS],
    };

    pub fn run(&mut self, bands: &[Slots; BANDS], out: &mut [f32; 2 * LONG], room: &mut Workspace) {
        let shared = &*SHARED;
        for row in self.rows.as_flattened_mut() {
            row.copy_within(SLOTS.., 0);
        }
        for first in (0..SLOTS).step_by(GROUP) {
            for (band, slots) in bands.iter().enumerate() {
                let (place, by) = &shared.synthesis_before[band];
                let at = HISTORY + first;
                let out = room.synthesis.from.at_mut(*place);
                mixed(&slots.re[at..], &slots.im[at..], by, out);
            }
            fourier(&mut room.synthesis, &shared.turns_64, eight);
            for (n, [low, high]) in self.rows.iter_mut().enumerate() {
                let [re, im] = room.synthesis.out.at(n);
                let out = [&mut low[PAST + first..], &mut high[PAST + first..]];
                mixed(re, im, &shared.synthesis_after[n], out);
            }
        }
        for (n, sums) in room.sums.iter_mut().enumerate() {
            let taps: Taps<10> = std::array::from_fn(|step| {
                let by = shared.window[64 * step + n];
                (stretch(&self.rows[n][step % 2], PAST - step), by)
            });
            windowed(taps, sums);
        }
        for (n, sums) in room.sums.as_chunks::<4>().0.iter().enumerate() {
            let mut square = [[0.0; LANES]; SLOTS];
            woven(sums.each_ref().map(|row| &row[..]), &mut square);
            for (slot, values) in square.iter().enumerate() {
                out[slot * BANDS + LANES * n..][..4].copy_from_slice(values);
            }
        }
    }
}

pub struct NarrowSynthesis {
    kept: [f32; NARROW_KEPT],
}

impl NarrowSynthesis {
    pub const NEW: Self = Self {
        kept: [0.0; NARROW_KEPT],
    };

    pub fn run(&mut self, bands: &[Slots; BANDS], out: &mut [f32; LONG]) {
        let shared = &*SHARED;
        let mut sound = [0.0; LONG + NARROW_KEPT];
        sound[..NARROW_KEPT].copy_from_slice(&self.kept);
        for slot in 0..SLOTS {
            let at = HISTORY + slot;
            let turned: [f32; NARROW_TURN] = std::array::from_fn(|n| {
                let turns = bands.iter().zip(&shared.narrow_turns[n]);
                turns.fold(0.0, |sum, (band, (re, im))| {
                    fma(band.re[at], *re, fma(-band.im[at], *im, sum))
                })
            });
            let window = shared.window.iter().step_by(2);
            let sound = sound[slot * LOW_BANDS..].iter_mut();
            for (n, (sound, by)) in sound.zip(window).enumerate() {
                *sound = fma(turned[n % NARROW_TURN], *by, *sound);
            }
        }
        let (now, later) = sound.split_at(LONG);
        out.copy_from_slice(now);
        self.kept.copy_from_slice(later);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn wave(length: usize) -> Vec<f32> {
        let mut state = 7u32;
        let mut smooth = [0.0; 2];
        (0..length)
            .map(|_| {
                state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                let x = (state >> 16) as f32 / 65536.0 - 0.5;
                smooth = [0.5 * (smooth[0] + x), 0.5 * (smooth[1] + smooth[0])];
                smooth[1]
            })
            .collect()
    }

    #[test]
    fn the_analysis_is_the_sum_of_turned_samples() {
        let wave = wave(LONG);
        let mut out = [Slots::ZERO; LOW_BANDS];
        let mut analysis = Analysis::NEW;
        analysis.run(wave.first_chunk().unwrap(), &mut out, &mut {
            Workspace::EMPTY
        });
        for slot in [9, 12, 31] {
            for band in [0, 1, 17, 31] {
                let (mut re, mut im) = (0.0, 0.0);
                for n in 0..320 {
                    let x = 2.0 * f64::from(wave[32 * slot + 31 - n] * SHARED.window[2 * n]);
                    let angle = PI / 64.0 * (band as f64 + 0.5) * (2.0 * (n % 64) as f64 - 0.5);
                    re += x * angle.cos();
                    im += x * angle.sin();
                }
                let place = HISTORY + AHEAD + slot;
                let found = (out[band].re[place], out[band].im[place]);
                assert!((f64::from(found.0) - re).abs() < 1e-5, "{slot} {band}");
                assert!((f64::from(found.1) - im).abs() < 1e-5, "{slot} {band}");
            }
        }
    }

    #[test]
    fn the_synthesis_is_the_sum_of_turned_bands() {
        let mut bands = [Slots::ZERO; BANDS];
        let values = wave(2 * BANDS);
        let slot = 11;
        for (band, value) in bands.iter_mut().zip(values.as_chunks::<2>().0) {
            [band.re[HISTORY + slot], band.im[HISTORY + slot]] = *value;
        }
        let mut out = [0.0; 2 * LONG];
        let mut synthesis = Synthesis::NEW;
        synthesis.run(&bands, &mut out, &mut { Workspace::EMPTY });
        for (n, &found) in out.iter().enumerate() {
            let mut sum = 0.0;
            if let Some(n) = n.checked_sub(slot * BANDS).filter(|&n| n < WINDOW) {
                for (band, value) in values.as_chunks::<2>().0.iter().enumerate() {
                    let angle = PI / 128.0 * (band as f64 + 0.5) * (2.0 * (n % 128) as f64 - 255.0);
                    let (im, re) = angle.sin_cos();
                    sum += f64::from(value[0]) * re - f64::from(value[1]) * im;
                }
                sum *= f64::from(SHARED.window[n]) / 64.0;
            }
            assert!((sum - f64::from(found)).abs() < 1e-6, "{n}: {sum} {found}");
        }
    }

    #[test]
    fn a_wave_comes_back_at_twice_the_rate() {
        let wave = wave(4 * LONG);
        let (mut analysis, mut synthesis) = (Analysis::NEW, Synthesis::NEW);
        let mut bands = [Slots::ZERO; BANDS];
        let mut out = Vec::new();
        for part in wave.as_chunks::<LONG>().0 {
            for band in &mut bands {
                band.re.copy_within(SLOTS.., 0);
                band.im.copy_within(SLOTS.., 0);
            }
            analysis.run(part, bands.first_chunk_mut().unwrap(), &mut {
                Workspace::EMPTY
            });
            let mut sound = [0.0; 2 * LONG];
            synthesis.run(&bands, &mut sound, &mut { Workspace::EMPTY });
            out.extend(sound);
        }
        let error_at = |delay: usize| {
            (LONG..3 * LONG)
                .map(|n| (out[2 * n + delay] - wave[n]).powi(2))
                .sum::<f32>()
        };
        let power: f32 = wave[LONG..3 * LONG].iter().map(|x| x * x).sum();
        let (delay, least) = (0..2000)
            .map(|delay| (delay, error_at(delay) / power))
            .min_by(|a, b| a.1.total_cmp(&b.1))
            .unwrap();
        assert!(least < 1e-5, "{delay} {least}");
        assert_eq!(delay, 962);
    }

    #[test]
    fn a_wave_comes_back_at_its_own_rate() {
        let wave = wave(4 * LONG);
        let (mut analysis, mut synthesis) = (Analysis::NEW, NarrowSynthesis::NEW);
        let mut bands = [Slots::ZERO; BANDS];
        let mut out = Vec::new();
        for part in wave.as_chunks::<LONG>().0 {
            for band in &mut bands {
                band.re.copy_within(SLOTS.., 0);
                band.im.copy_within(SLOTS.., 0);
            }
            analysis.run(part, bands.first_chunk_mut().unwrap(), &mut {
                Workspace::EMPTY
            });
            let mut sound = [0.0; LONG];
            synthesis.run(&bands, &mut sound);
            out.extend(sound);
        }
        let error_at = |delay: usize| {
            (LONG..3 * LONG)
                .map(|n| (out[n + delay] - wave[n]).powi(2))
                .sum::<f32>()
        };
        let power: f32 = wave[LONG..3 * LONG].iter().map(|x| x * x).sum();
        let (delay, least) = (0..1000)
            .map(|delay| (delay, error_at(delay) / power))
            .min_by(|a, b| a.1.total_cmp(&b.1))
            .unwrap();
        assert!(least < 1e-5, "{delay} {least}");
        assert_eq!(delay, 481);
    }
}
