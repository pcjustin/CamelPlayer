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

use super::qmf::{BANDS, LOW_BANDS};

pub const MOST_BANDS: usize = 48;
pub const MOST_NOISE_BANDS: usize = 5;
const MOST_LOW_BANDS: usize = 28;
const MOST_LIMITER_BANDS: usize = 12;
const MOST_PATCHES: usize = 6;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Shape {
    pub start: u8,
    pub stop: u8,
    pub crossover: u8,
    pub scale: u8,
    pub altered: bool,
    pub noise_bands: u8,
}

#[derive(Debug, Clone, Default)]
pub struct Bands {
    pub high: Vec<usize>,
    pub low: Vec<usize>,
    pub noise: Vec<usize>,
    pub limited: [Vec<usize>; 4],
    pub sources: Vec<Option<usize>>,
}

const STARTS: [(u32, u32, [i32; 16]); 10] = [
    (18_783, 16_000, OFFSETS[0]),
    (23_004, 22_050, OFFSETS[1]),
    (27_713, 24_000, OFFSETS[2]),
    (35_777, 32_000, OFFSETS[3]),
    (42_000, 40_000, OFFSETS[4]),
    (46_009, 44_100, OFFSETS[5]),
    (55_426, 48_000, OFFSETS[5]),
    (75_132, 64_000, OFFSETS[5]),
    (92_017, 88_200, OFFSETS[6]),
    (u32::MAX, 96_000, OFFSETS[6]),
];

const OFFSETS: [[i32; 16]; 7] = [
    [-8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7],
    [-5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13],
    [-5, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16],
    [-6, -4, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16],
    [-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 13, 15, 17, 19],
    [-4, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16, 20],
    [-2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 13, 16, 20, 24],
];

fn rounded(x: f64) -> usize {
    (x + 0.5) as usize
}

fn lowest_band(rate: u32, thousands: [u32; 3]) -> usize {
    let hertz = match rate {
        ..32_000 => thousands[0],
        32_000..64_000 => thousands[1],
        _ => thousands[2],
    } * 1000;
    rounded(f64::from(hertz * 128) / f64::from(rate))
}

fn widths(from: usize, to: usize, count: usize) -> Vec<usize> {
    let ratio = to as f64 / from as f64;
    let edge = |n: usize| rounded(from as f64 * ratio.powf(n as f64 / count as f64));
    let mut widths: Vec<usize> = (0..count).map(|n| edge(n + 1) - edge(n)).collect();
    widths.sort_unstable();
    widths
}

fn first_and_last(rate: u32, shape: &Shape) -> Option<(usize, usize)> {
    let &(_, nominal, offsets) = STARTS.iter().find(|&&(below, _, _)| rate < below)?;
    let lowest = lowest_band(nominal, [3, 4, 5]) as i32;
    let first = usize::try_from(lowest + offsets[usize::from(shape.start)]).ok()?;
    let last = match shape.stop {
        14 => 2 * first,
        15 => 3 * first,
        steps => {
            let lowest = lowest_band(rate, [6, 8, 10]);
            let widths = widths(lowest, BANDS.max(lowest), 13);
            lowest + widths[..usize::from(steps)].iter().sum::<usize>()
        }
    }
    .min(BANDS);
    let most = match rate {
        44_100 => 35,
        48_000.. => 32,
        _ => MOST_BANDS,
    };
    (first > 0 && last > first && last - first <= most).then_some((first, last))
}

fn even_widths(span: usize, altered: bool) -> Vec<usize> {
    let (width, count) = if altered {
        (2, (span + 2) / 4 * 2)
    } else {
        (1, span / 2 * 2)
    };
    let mut widths = vec![width; count];
    let reached = width * count;
    for width in widths.iter_mut().take(reached.saturating_sub(span)) {
        *width -= 1;
    }
    for width in widths.iter_mut().rev().take(span.saturating_sub(reached)) {
        *width += 1;
    }
    widths
}

fn octave_widths(first: usize, last: usize, shape: &Shape) -> Option<Vec<usize>> {
    let per_octave = 14 - 2 * usize::from(shape.scale);
    let count = |from: usize, to: usize, wider: f64| {
        let octaves = (to as f64 / from as f64).log2();
        2 * rounded(per_octave as f64 * octaves / wider / 2.0)
    };
    if 10_000 * last <= 22_449 * first {
        let widths = widths(first, last, count(first, last, 1.0));
        return (*widths.first()? > 0).then_some(widths);
    }
    let middle = 2 * first;
    let mut below = widths(first, middle, per_octave);
    let wider = if shape.altered { 1.3 } else { 1.0 };
    let mut above = widths(middle, last, count(middle, last, wider));
    let (least, most) = (*above.first()?, *above.last()?);
    let widest = *below.last()?;
    if least < widest {
        let change = (widest - least).min((most - least) / 2);
        *above.first_mut()? += change;
        *above.last_mut()? -= change;
        above.sort_unstable();
    }
    below.extend(above);
    Some(below)
}

fn edges(first: usize, widths: &[usize]) -> Vec<usize> {
    let mut at = first;
    let ends = widths.iter().map(|width| {
        at += width;
        at
    });
    std::iter::once(first).chain(ends).collect()
}

struct Patch {
    from: usize,
    to: usize,
    stride: usize,
}

fn patches(rate: u32, all: &[usize], bottom: usize) -> Option<Vec<Patch>> {
    let (lowest, top) = (*all.first()? as i32, *all.last()? as i32);
    let band = |found: Option<&usize>| found.map(|&band| band as i32);
    let goal = rounded(2.048e6 / f64::from(rate));
    let mut goal = band(all.iter().find(|&&band| band >= goal)).unwrap_or(top);
    let mut at = bottom as i32;
    let mut spare = at - lowest + 1;
    let mut patches: Vec<Patch> = Vec::new();
    let mut backwards = false;
    while at < top {
        if patches.len() == MOST_PATCHES {
            return None;
        }
        let mut count = goal - at;
        if count >= lowest - spare {
            let reached = lowest + ((at - spare) & !1);
            let nearest = all.iter().rfind(|&&band| band as i32 <= reached);
            count = band(nearest).unwrap_or(lowest) - at;
        }
        let stride = (count + at - lowest + 1) & !1;
        spare = 1;
        if goal - at - count < 3 {
            goal = top;
        }
        let little = count < 3 && !patches.is_empty() && at + count == top;
        if little || count < 0 && backwards {
            break;
        }
        backwards = count < 0;
        if !backwards {
            patches.push(Patch {
                from: at as usize,
                to: (at + count) as usize,
                stride: usize::try_from(stride).ok()?,
            });
            at += count;
        }
    }
    Some(patches)
}

fn limited(low: &[usize], patches: &[Patch], per_octave: f64) -> Vec<usize> {
    let ends = [low[0], low[low.len() - 1]];
    let kept = |band: usize| ends.contains(&band) || patches.iter().any(|patch| patch.from == band);
    let mut edges = low.to_vec();
    edges.extend(patches.iter().skip(1).map(|patch| patch.from));
    edges.sort_unstable();
    let mut at = 1;
    while at < edges.len() {
        let (before, here) = (edges[at - 1], edges[at]);
        let octaves = (here as f64 / before as f64).log2();
        if octaves * per_octave >= 0.49 {
            at += 1;
        } else if here == before || !kept(here) {
            edges.remove(at);
        } else if !kept(before) {
            edges.remove(at - 1);
        } else {
            at += 1;
        }
    }
    edges
}

impl Bands {
    pub fn new(rate: u32, shape: &Shape) -> Option<Self> {
        let (first, last) = first_and_last(rate, shape)?;
        let widths = if shape.scale == 0 {
            even_widths(last - first, shape.altered)
        } else {
            octave_widths(first, last, shape)?
        };
        if widths.contains(&0) {
            return None;
        }
        let all = edges(first, &widths);
        let crossover = usize::from(shape.crossover);
        let high = all.get(crossover..)?.to_vec();
        let count = high.len().checked_sub(1).filter(|&count| count > 0)?;
        let low: Vec<usize> = (0..=count)
            .filter(|n| *n == 0 || (count - n).is_multiple_of(2))
            .map(|n| high[n])
            .collect();
        let (bottom, top) = (*high.first()?, *high.last()?);
        if low.len() > MOST_LOW_BANDS + 1 || bottom > LOW_BANDS || bottom >= top {
            return None;
        }
        let octaves = (top as f64 / bottom as f64).log2();
        let noise_count = rounded(f64::from(shape.noise_bands) * octaves).max(1);
        if noise_count > MOST_NOISE_BANDS {
            return None;
        }
        let mut place = 0;
        let steps = (0..noise_count).map(|n| {
            place += (low.len() - 1 - place) / (noise_count - n);
            low[place]
        });
        let noise = std::iter::once(bottom).chain(steps).collect();
        let patches = patches(rate, &all, bottom)?;
        let limiter = [1.2, 2.0, 3.0].map(|per_octave| limited(&low, &patches, per_octave));
        if limiter
            .iter()
            .any(|edges| edges.len() > MOST_LIMITER_BANDS + 1)
        {
            return None;
        }
        let [one, two, three] = limiter;
        let sources = (0..BANDS)
            .map(|band| {
                let patch = patches
                    .iter()
                    .find(|patch| (patch.from..patch.to).contains(&band))?;
                band.checked_sub(patch.stride)
            })
            .collect();
        Some(Self {
            limited: [vec![bottom, top], one, two, three],
            high,
            low,
            noise,
            sources,
        })
    }

    pub fn bottom(&self) -> usize {
        self.high.first().copied().unwrap_or(LOW_BANDS)
    }

    pub fn top(&self) -> usize {
        self.high.last().copied().unwrap_or(LOW_BANDS)
    }

    pub fn edges(&self, fine: bool) -> &[usize] {
        if fine {
            &self.high
        } else {
            &self.low
        }
    }
}
