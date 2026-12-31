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

use super::bands::Bands;
use super::extension::{Channel, Extension, Header};
use super::extension_tables::NOISE;
use super::filterbank::LONG;
use super::qmf::{Analysis, Slots, Workspace, AHEAD, BANDS, HISTORY, LOW_BANDS, ROOM, SLOTS};

const SCALE: f32 = 1.0 / (1u32 << 30) as f32;
const TINY: f32 = 1e-12 * SCALE;
const HIGHEST_GAIN: f32 = 1e5;
const HIGHEST_BOOST: f32 = 1.584_893_2;
const LIMITS: [f32; 4] = [0.707_95, 1.0, 1.412_54, 1e10];
const SMOOTHED: usize = 4;
const SMOOTHING: [f32; SMOOTHED + 1] = [
    0.031_830_5,
    0.115_163_83,
    0.218_169_5,
    0.301_502_83,
    0.333_333_33,
];
const LANES: usize = 8;
const PAIRED: usize = 4;
const SUMMED: usize = 36;
const RELAXED: f64 = 0.999_999;
const STRONGEST: f64 = 16.0;

type Point = (f32, f32);

pub struct Highs {
    analysis: Analysis,
    pub low: [Slots; LOW_BANDS],
    pub all: [Slots; BANDS],
    bottom: usize,
    gains: [[f32; SMOOTHED]; BANDS],
    noises: [[f32; SMOOTHED]; BANDS],
    fresh: bool,
    tops: [usize; 2],
}

struct Levels {
    wanted: [f32; BANDS],
    found: [f32; BANDS],
    gain: [f32; BANDS],
    noise: [f32; BANDS],
    sine: [f32; BANDS],
}

impl Highs {
    pub const NEW: Self = Self {
        analysis: Analysis::NEW,
        low: [Slots::ZERO; LOW_BANDS],
        all: [Slots::ZERO; BANDS],
        bottom: LOW_BANDS,
        gains: [[0.0; SMOOTHED]; BANDS],
        noises: [[0.0; SMOOTHED]; BANDS],
        fresh: true,
        tops: [LOW_BANDS; 2],
    };

    pub fn run(
        &mut self,
        wave: &[f32; LONG],
        extension: Option<&Extension>,
        channel: usize,
        number: u32,
        room: &mut Workspace,
    ) {
        let known = extension.filter(|extension| extension.present);
        let top = known.map_or(LOW_BANDS, |extension| extension.bands.top().max(LOW_BANDS));
        let reached = self.tops.into_iter().fold(top, usize::max);
        self.tops = [top, self.tops[0]];
        for slots in self.low.iter_mut().chain(&mut self.all[..reached]) {
            slots.re.copy_within(SLOTS.., 0);
            slots.im.copy_within(SLOTS.., 0);
        }
        self.analysis.run(wave, &mut self.low, room);
        let header = known.and_then(|extension| extension.header.as_ref());
        let (bottom, from) = match (known, header) {
            (Some(extension), Some(header)) => {
                let grid = &extension.channels[channel].grid;
                let from = HISTORY + 2 * grid.borders[0];
                self.clear(from, reached);
                for slots in self
                    .low
                    .iter_mut()
                    .take(extension.bands.bottom())
                    .skip(self.bottom)
                {
                    slots.re[..HISTORY + AHEAD].fill(0.0);
                    slots.im[..HISTORY + AHEAD].fill(0.0);
                }
                self.raise(&extension.bands, &extension.channels[channel]);
                self.fresh |= extension.renewed;
                let first = number.wrapping_mul(SLOTS as u32);
                self.adjust(
                    header,
                    &extension.bands,
                    &extension.channels[channel],
                    first,
                );
                (extension.bands.bottom(), from)
            }
            _ => {
                self.clear(HISTORY, reached);
                (LOW_BANDS, HISTORY)
            }
        };
        for (band, (all, low)) in self.all.iter_mut().zip(&self.low).enumerate() {
            let from = if band < self.bottom { HISTORY } else { from };
            let to = if band < bottom { HISTORY + SLOTS } else { from };
            if from < to {
                all.re[from..to].copy_from_slice(&low.re[from..to]);
                all.im[from..to].copy_from_slice(&low.im[from..to]);
            }
        }
        self.bottom = bottom;
    }

    fn clear(&mut self, from: usize, reached: usize) {
        for slots in &mut self.all[..reached] {
            slots.re[from..].fill(0.0);
            slots.im[from..].fill(0.0);
        }
    }

    fn raise(&mut self, bands: &Bands, channel: &Channel) {
        let from = HISTORY + 2 * channel.grid.borders[0];
        let to = HISTORY + 2 * channel.grid.end();
        let mut weights = [None; LOW_BANDS];
        for (part, edges) in bands.noise.windows(2).enumerate() {
            let chirp = channel.chirps[part];
            for band in edges[0]..edges[1] {
                let Some(source) = bands.sources[band].filter(|&source| source < LOW_BANDS) else {
                    continue;
                };
                let low = &self.low[source];
                let high = &mut self.all[band];
                if chirp == 0.0 {
                    high.re[from..to].copy_from_slice(&low.re[from..to]);
                    high.im[from..to].copy_from_slice(&low.im[from..to]);
                    continue;
                }
                let [one, two] = *weights[source].get_or_insert_with(|| flatten(low));
                let one = (one.0 * chirp, one.1 * chirp);
                let two = (two.0 * chirp * chirp, two.1 * chirp * chirp);
                let at = |back: usize| {
                    let range = from - back..to - back;
                    low.re[range.clone()].iter().zip(&low.im[range])
                };
                let out = high.re[from..to].iter_mut().zip(&mut high.im[from..to]);
                for (((out, x), y), z) in out.zip(at(0)).zip(at(1)).zip(at(2)) {
                    *out.0 = x.0 + one.0 * y.0 - one.1 * y.1 + two.0 * z.0 - two.1 * z.1;
                    *out.1 = x.1 + one.0 * y.1 + one.1 * y.0 + two.0 * z.1 + two.1 * z.0;
                }
            }
        }
    }

    fn adjust(&mut self, header: &Header, bands: &Bands, channel: &Channel, first: u32) {
        let grid = &channel.grid;
        for envelope in 0..grid.envelopes {
            let from = HISTORY + 2 * grid.borders[envelope];
            let to = HISTORY + 2 * grid.borders[envelope + 1];
            if from == to {
                continue;
            }
            let quiet =
                grid.transient == Some(envelope) || envelope == 0 && channel.transient_before;
            let mut levels = self.levels(header, bands, channel, envelope, quiet);
            limit(&mut levels, header, bands, quiet);
            let smoothed = header.smoothed && !quiet;
            for band in bands.bottom()..bands.top() {
                let (gain, noise) = (levels.gain[band], levels.noise[band]);
                if self.fresh {
                    self.gains[band] = [gain; SMOOTHED];
                    self.noises[band] = [noise; SMOOTHED];
                }
                let count = to - from;
                let gains = steps(&mut self.gains[band], gain, count, smoothed);
                let noises = steps(&mut self.noises[band], noise, count, smoothed);
                let slots = &mut self.all[band];
                let points = slots.re[from..to].iter_mut().zip(&mut slots.im[from..to]);
                for ((re, im), gain) in points.zip(&gains) {
                    *re *= gain;
                    *im *= gain;
                }
                let sine = levels.sine[band];
                let slot = first.wrapping_add((from - HISTORY) as u32);
                let points = slots.re[from..to].iter_mut().zip(&mut slots.im[from..to]);
                if sine != 0.0 {
                    let other = if band % 2 == 0 { sine } else { -sine };
                    for ((re, im), slot) in points.zip(slot..) {
                        match slot % 4 {
                            0 => *re += sine,
                            1 => *im += other,
                            2 => *re -= sine,
                            _ => *im -= other,
                        }
                    }
                } else if !quiet {
                    let step = (bands.top() - bands.bottom()) as u32;
                    let place = step
                        .wrapping_mul(slot)
                        .wrapping_add((band - bands.bottom()) as u32 + 1);
                    let mut place = place as usize;
                    let mut hiss = [[[0.0; 4]; ROOM / 4]; 2];
                    let [xs, ys] = &mut hiss;
                    for (x, y) in xs[..count.div_ceil(4)].iter_mut().zip(ys) {
                        let [a, b, c, d] = std::array::from_fn(|n| {
                            NOISE[place.wrapping_add(n * step as usize) % NOISE.len()]
                        });
                        *x = [a[0], b[0], c[0], d[0]];
                        *y = [a[1], b[1], c[1], d[1]];
                        place = place.wrapping_add(4 * step as usize);
                    }
                    let [xs, ys] = hiss.each_ref().map(|part| part.as_flattened());
                    for (((re, im), noise), (x, y)) in points.zip(&noises).zip(xs.iter().zip(ys)) {
                        *re += noise * x;
                        *im += noise * y;
                    }
                }
            }
            self.fresh = false;
        }
    }

    fn levels(
        &self,
        header: &Header,
        bands: &Bands,
        channel: &Channel,
        envelope: usize,
        quiet: bool,
    ) -> Levels {
        let grid = &channel.grid;
        let slots = HISTORY + 2 * grid.borders[envelope]..HISTORY + 2 * grid.borders[envelope + 1];
        let later = usize::from(grid.envelopes > 1 && grid.borders[envelope] >= grid.middle);
        let mut levels = Levels {
            wanted: [0.0; BANDS],
            found: [0.0; BANDS],
            gain: [0.0; BANDS],
            noise: [0.0; BANDS],
            sine: [0.0; BANDS],
        };
        for band in bands.bottom()..bands.top() {
            let points = &self.all[band];
            let sum = energy(&points.re[slots.clone()]) + energy(&points.im[slots.clone()]);
            levels.found[band] = sum / slots.len() as f32;
        }
        let sounds = |band: usize| {
            channel.sines[band]
                && (grid.transient.is_none_or(|transient| envelope >= transient)
                    || channel.sines_before[band])
        };
        let mut part = 0;
        for (n, edges) in bands.edges(grid.fine[envelope]).windows(2).enumerate() {
            let range = edges[0]..edges[1];
            while part + 2 < bands.noise.len() && bands.noise[part + 1] <= edges[0] {
                part += 1;
            }
            if !header.interpolated {
                let found = &mut levels.found[range.clone()];
                let mean = found.iter().sum::<f32>() / found.len() as f32;
                found.fill(mean);
            }
            let wanted = channel.levels[envelope][n] * SCALE;
            let ratio = channel.noise[later][part];
            let sined = range.clone().any(sounds);
            let tone = wanted / (1.0 + ratio);
            let hiss = tone * ratio;
            let copied = match (sined, quiet) {
                (true, _) => hiss,
                (false, true) => wanted,
                (false, false) => tone,
            };
            for band in range {
                levels.wanted[band] = wanted;
                levels.gain[band] = (copied / (levels.found[band] + SCALE)).sqrt();
                levels.noise[band] = hiss.sqrt();
                if sounds(band) {
                    levels.sine[band] = tone.sqrt();
                }
            }
        }
        levels
    }
}

fn total([a, b, c, d, e, f, g, h]: [f32; LANES]) -> f32 {
    ((a + e) + (c + g)) + ((b + f) + (d + h))
}

fn energy(values: &[f32]) -> f32 {
    let (chunks, rest) = values.as_chunks::<LANES>();
    let mut sums = [0.0; LANES];
    for chunk in chunks {
        for (sum, x) in sums.iter_mut().zip(chunk) {
            *sum += x * x;
        }
    }
    total(sums) + rest.iter().map(|x| x * x).sum::<f32>()
}

fn steps(before: &mut [f32; SMOOTHED], now: f32, count: usize, smoothed: bool) -> [f32; ROOM] {
    let mut out = [now; ROOM];
    let mut row = [now; 2 * SMOOTHED];
    row[..SMOOTHED].copy_from_slice(before);
    if smoothed {
        for (out, values) in out.iter_mut().zip(row.windows(SMOOTHED + 1)) {
            *out = values.iter().zip(SMOOTHING).map(|(x, by)| x * by).sum();
        }
    }
    let last = count.min(SMOOTHED);
    before.copy_from_slice(&row[last..last + SMOOTHED]);
    out
}

fn limit(levels: &mut Levels, header: &Header, bands: &Bands, quiet: bool) {
    for edges in bands.limited[header.limiter].windows(2) {
        let range = edges[0]..edges[1];
        let wanted: f32 = levels.wanted[range.clone()].iter().sum();
        let found: f32 = levels.found[range.clone()].iter().sum();
        let most = ((wanted + TINY) / (found + TINY)).sqrt() * LIMITS[header.limit];
        let most = most.min(HIGHEST_GAIN);
        let mut reached = 0.0;
        for band in range.clone() {
            let gain = &mut levels.gain[band];
            if most <= *gain {
                levels.noise[band] *= most / *gain;
                *gain = most;
            }
            let sine = levels.sine[band];
            reached += *gain * *gain * levels.found[band];
            reached += match (sine != 0.0, quiet) {
                (true, _) => sine * sine,
                (false, true) => 0.0,
                (false, false) => levels.noise[band] * levels.noise[band],
            };
        }
        let boost = ((wanted + TINY) / (reached + TINY)).sqrt();
        let boost = boost.min(HIGHEST_BOOST);
        for band in range {
            levels.gain[band] *= boost;
            levels.noise[band] *= boost;
            levels.sine[band] *= boost;
        }
    }
}

fn flatten(slots: &Slots) -> [Point; 2] {
    const LAST: usize = ROOM - 1;
    let re: [f64; ROOM] = slots.re.map(f64::from);
    let im: [f64; ROOM] = slots.im.map(f64::from);
    let product = |n: usize, back: usize| {
        let (a, b, c, d) = (re[n], im[n], re[n - back], im[n - back]);
        (a * c + b * d, b * c - a * d)
    };
    let correlated = |from: usize, back: usize| {
        let mut sums = [[0.0; PAIRED]; 2];
        for n in (from..from + SUMMED).step_by(PAIRED) {
            for lane in 0..PAIRED {
                let (x, y) = product(n + lane, back);
                sums[0][lane] += x;
                sums[1][lane] += y;
            }
        }
        let [x, y] = sums.map(|sum| sum.iter().sum::<f64>());
        (from + SUMMED..LAST)
            .map(|n| product(n, back))
            .fold((x, y), |sum, more| (sum.0 + more.0, sum.1 + more.1))
    };
    let square = |n: usize| product(n, 0).0;
    let middle = correlated(HISTORY, 0).0 - square(LAST - 1);
    let once = middle + square(1) + square(LAST - 1);
    let twice = middle + square(0) + square(1);
    let near = correlated(HISTORY, 1);
    let (first, last) = (product(1, 1), product(LAST, 1));
    let next = (near.0 + first.0, near.1 + first.1);
    let near = (near.0 + last.0, near.1 + last.1);
    let far = correlated(HISTORY, 2);
    let last = product(LAST, 2);
    let far = (far.0 + last.0, far.1 + last.1);
    let whole = once * twice - (next.0 * next.0 + next.1 * next.1) * RELAXED;
    let two = if whole == 0.0 {
        (0.0, 0.0)
    } else {
        (
            (near.0 * next.0 - near.1 * next.1 - far.0 * once) / whole,
            (near.1 * next.0 + near.0 * next.1 - far.1 * once) / whole,
        )
    };
    let one = if once == 0.0 {
        (0.0, 0.0)
    } else {
        (
            -(near.0 + two.0 * next.0 + two.1 * next.1) / once,
            -(near.1 + two.1 * next.0 - two.0 * next.1) / once,
        )
    };
    let strong = |x: (f64, f64)| x.0 * x.0 + x.1 * x.1 >= STRONGEST;
    if strong(one) || strong(two) {
        return [(0.0, 0.0); 2];
    }
    [one, two].map(|x| (x.0 as f32, x.1 as f32))
}
