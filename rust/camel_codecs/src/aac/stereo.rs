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

use super::books::Book;
use super::extension_tables::{
    EIGHT_CHANNELS, LEVEL_BANDS, LEVEL_FINE_BANDS, LEVEL_FINE_TIME, LEVEL_TIME, LIKENESS_BANDS,
    LIKENESS_TIME, TWO_CHANNELS,
};
use super::filterbank::{fma, times};
use super::qmf::{unwoven, woven, Slots, AHEAD, BANDS, HISTORY, LANES, LOW_BANDS, SLOTS};
use crate::bits::Cache;
use std::f64::consts::{PI, SQRT_2};
use std::ops::Range;
use std::sync::LazyLock;

const PLACES: usize = 34;
const BINS: usize = 20;
const MOST_SCENES: usize = 5;
const COUNTS: [usize; 3] = [10, 20, 34];
const LIKENESS_CENTRE: i32 = 7;
const LEAST_ALIKE: i32 = 7;

const COARSE_LEVELS: [f64; 8] = [0.0, 2.0, 4.0, 7.0, 10.0, 14.0, 18.0, 25.0];
const FINE_LEVELS: [f64; 16] = [
    0.0, 2.0, 4.0, 6.0, 8.0, 10.0, 13.0, 16.0, 19.0, 22.0, 25.0, 30.0, 35.0, 40.0, 45.0, 50.0,
];
const ANGLES: [f64; 8] = [
    0.0,
    0.178_427_666_4,
    0.285_667_300_2,
    0.463_072_359_6,
    0.597_163_140_8,
    0.785_398_185_3,
    1.100_308_537_5,
    1.570_796_370_5,
];

const SPLIT_BANDS: usize = 3;
const SPLIT: usize = 10;
const DIFFUSED: usize = 23;
const LATE: usize = 35;
const DIFFUSED_PATHS: usize = SPLIT + DIFFUSED - SPLIT_BANDS;
const GROUPS: usize = DIFFUSED_PATHS.div_ceil(LANES);
const LATE_DELAY: usize = 14;
const NEAR_DELAY: usize = 2;
const LINKS: usize = 3;
const LINK_DELAYS: [usize; LINKS] = [3, 4, 5];
const LINK_DECAYS: [f32; LINKS] = [0.651_439_07, 0.564_718_13, 0.489_541_65];
const LINK_TURNS: [f64; LINKS] = [0.43, 0.75, 0.347];
const FIRST_TURN: f64 = 0.39;
const FIRST_FADED: f32 = 3.0;
const FADE: f32 = 0.05;
const TAPS: usize = 13;
const PEAK_DECAY: f32 = 0.765_928_34;
const FOLLOWED: f32 = 0.25;
const ATTACK: f32 = 1.5;
const SPLIT_BINS: [usize; SPLIT] = [0, 1, 2, 3, 1, 0, 5, 4, 6, 7];
const SPLIT_PLACES: [f64; SPLIT] = [
    0.125, 0.375, 0.625, 0.875, -0.375, -0.125, 1.75, 1.25, 2.25, 2.75,
];
const SPLIT_FROM: [usize; SPLIT] = [0, 0, 0, 0, 0, 0, 1, 1, 2, 2];
const LAST_SPLIT_BIN: usize = 7;
const BIN_BANDS: [usize; BINS - LAST_SPLIT_BIN] = [3, 4, 5, 6, 7, 8, 9, 11, 14, 18, 23, 35, 64];

type Track = [[f32; SLOTS]; 2];
type Turn = (f32, f32);

struct Shared {
    levels: [[Book; 2]; 2],
    likeness: [Book; 2],
    mixes: [Vec<[[f32; 4]; 8]>; 2],
}

static SHARED: LazyLock<Shared> = LazyLock::new(|| {
    let book = Book::of_numbers;
    Shared {
        levels: [
            [book(&LEVEL_BANDS), book(&LEVEL_TIME)],
            [book(&LEVEL_FINE_BANDS), book(&LEVEL_FINE_TIME)],
        ],
        likeness: [book(&LIKENESS_BANDS), book(&LIKENESS_TIME)],
        mixes: [mixes(&COARSE_LEVELS), mixes(&FINE_LEVELS)],
    }
});

fn mixes(levels: &[f64]) -> Vec<[[f32; 4]; 8]> {
    let loudness = |level: f64| SQRT_2 / (1.0 + 10f64.powf(level / 10.0)).sqrt();
    let quieter = levels[1..].iter().rev().map(|level| -level);
    quieter
        .chain(levels.iter().copied())
        .map(|level| {
            let (right, left) = (loudness(level), loudness(-level));
            ANGLES.map(|angle| {
                let turn = angle * (right - left) / SQRT_2;
                let (one, two) = ((turn + angle).sin_cos(), (turn - angle).sin_cos());
                [left * one.1, right * two.1, left * one.0, right * two.0].map(|x| x as f32)
            })
        })
        .collect()
}

#[derive(Clone, Copy, Default)]
struct Kind {
    on: bool,
    fine: usize,
    detail: usize,
}

impl Kind {
    fn read(b: &mut Cache) -> Option<Self> {
        let on = b.take(1) == 1;
        let mode = if on { b.take(3) as usize } else { 0 };
        let fine = usize::from(mode > 2);
        let detail = mode - 3 * fine;
        (detail < COUNTS.len()).then_some(Self { on, fine, detail })
    }

    fn read_changes(
        &self,
        b: &mut Cache,
        books: &[Book; 2],
        centre: i32,
        scenes: &mut [Scene; MOST_SCENES],
        count: usize,
        places: fn(&mut Scene) -> &mut Changes,
    ) {
        for scene in &mut scenes[..count] {
            let changes = places(scene);
            *changes = Changes::NONE;
            if self.on {
                changes.timewise = b.take(1) == 1;
                let book = &books[usize::from(changes.timewise)];
                for value in &mut changes.values[..COUNTS[self.detail]] {
                    *value = book.read(b) - centre;
                }
            }
        }
    }

    fn follow(&self, changes: &mut Changes, before: &[i32; PLACES], lowest: i32, highest: i32) {
        let step = if self.detail == 0 { 2 } else { 1 };
        let count = COUNTS[self.detail];
        let mut last = 0;
        for (n, value) in changes.values[..count].iter_mut().enumerate() {
            let from = if changes.timewise {
                before[n * step]
            } else {
                last
            };
            *value = (from + *value).clamp(lowest, highest);
            last = *value;
        }
        if step == 2 {
            for n in (1..2 * count).rev() {
                changes.values[n] = changes.values[n / 2];
            }
        }
    }
}

#[derive(Clone, Copy)]
struct Changes {
    timewise: bool,
    values: [i32; PLACES],
}

impl Changes {
    const NONE: Self = Self {
        timewise: false,
        values: [0; PLACES],
    };
}

#[derive(Clone, Copy)]
struct Scene {
    end: usize,
    levels: Changes,
    likeness: Changes,
}

impl Scene {
    const FIRST: Self = Self {
        end: SLOTS,
        levels: Changes::NONE,
        likeness: Changes::NONE,
    };
}

pub struct Picture {
    levels: Kind,
    likeness: Kind,
    more: bool,
    known: bool,
    settled: bool,
    scenes: [Scene; MOST_SCENES],
    count: usize,
}

impl Picture {
    pub fn new() -> Self {
        let mut picture = Self {
            levels: Kind::default(),
            likeness: Kind::default(),
            more: false,
            known: false,
            settled: false,
            scenes: [Scene::FIRST; MOST_SCENES],
            count: 1,
        };
        picture.repeat();
        picture
    }

    pub fn forget(&mut self) {
        self.scenes = [Scene::FIRST; MOST_SCENES];
        self.settled = false;
        self.repeat();
    }

    pub fn settled(&self) -> bool {
        self.settled
    }

    pub fn repeat(&mut self) {
        self.scenes[0] = self.scenes[self.count - 1];
        self.scenes[0].end = SLOTS;
        self.count = 1;
    }

    pub fn read(&mut self, b: &mut Cache) -> Option<()> {
        if b.take(1) == 1 {
            self.levels = Kind::read(b)?;
            self.likeness = Kind::read(b)?;
            self.more = b.take(1) == 1;
            self.known = true;
        }
        if !self.known {
            return Some(());
        }
        let before = self.scenes[self.count - 1];
        let placed = b.take(1) == 1;
        let index = b.take(2) as usize;
        let told = if placed {
            index + 1
        } else {
            [0, 1, 2, 4][index]
        };
        if told == 0 {
            let last = &mut self.scenes[self.count - 1];
            for (kind, changes) in [
                (self.levels, &mut last.levels),
                (self.likeness, &mut last.likeness),
            ] {
                if !kind.on {
                    *changes = Changes::NONE;
                }
            }
            return Some(());
        }
        let mut scenes = [Scene::FIRST; MOST_SCENES];
        for (n, scene) in scenes[..told].iter_mut().enumerate() {
            scene.end = if placed {
                b.take(5) as usize + 1
            } else {
                (n + 1) * SLOTS / told
            };
        }
        let shared = &*SHARED;
        let fine = self.levels.fine;
        let highest = [COARSE_LEVELS.len(), FINE_LEVELS.len()][fine] as i32 - 1;
        self.levels.read_changes(
            b,
            &shared.levels[fine],
            2 * highest,
            &mut scenes,
            told,
            |scene| &mut scene.levels,
        );
        self.likeness.read_changes(
            b,
            &shared.likeness,
            LIKENESS_CENTRE,
            &mut scenes,
            told,
            |scene| &mut scene.likeness,
        );
        self.settled |= !scenes[0].levels.timewise && !scenes[0].likeness.timewise;
        let mut last = before;
        for scene in &mut scenes[..told] {
            self.levels
                .follow(&mut scene.levels, &last.levels.values, -highest, highest);
            self.likeness
                .follow(&mut scene.likeness, &last.likeness.values, 0, LEAST_ALIKE);
            last = *scene;
        }
        self.count = told;
        if last.end < SLOTS {
            scenes[told] = Scene { end: SLOTS, ..last };
            self.count += 1;
        }
        let mut from = 0;
        for (n, scene) in scenes[..self.count].iter_mut().enumerate() {
            scene.end = scene.end.max(from + 1).min(SLOTS + 1 + n - self.count);
            from = scene.end;
        }
        self.scenes = scenes;
        Some(())
    }
}

struct Path {
    bin: usize,
    delay: usize,
    turn: Turn,
    links: [(Turn, f32); LINKS],
}

static PATHS: LazyLock<Vec<Path>> = LazyLock::new(|| {
    let split = (0..SPLIT).map(|n| (SPLIT_BINS[n], SPLIT_PLACES[n], NEAR_DELAY, 1.0));
    let whole = (SPLIT_BANDS..BANDS).map(|band| {
        let bin = BIN_BANDS.partition_point(|&from| from <= band) + LAST_SPLIT_BIN;
        let delay = match band {
            ..DIFFUSED => NEAR_DELAY,
            DIFFUSED..LATE => LATE_DELAY,
            _ => 1,
        };
        let faded = 1.0 - FADE * (band as f32 - FIRST_FADED);
        (bin, band as f64 + 0.5, delay, faded.clamp(0.0, 1.0))
    });
    let turned = |by: f64, place: f64| {
        let (im, re) = (-PI * by * place).sin_cos();
        (re as f32, im as f32)
    };
    split
        .chain(whole)
        .map(|(bin, place, delay, faded)| Path {
            bin,
            delay,
            turn: turned(FIRST_TURN, place),
            links: std::array::from_fn(|n| (turned(LINK_TURNS[n], place), LINK_DECAYS[n] * faded)),
        })
        .collect()
});

const LONGEST_LINK: usize = LINK_DELAYS[LINKS - 1];

const RAMP: [f32; SLOTS] = {
    let mut ramp = [0.0; SLOTS];
    let mut n = 0;
    while n < SLOTS {
        ramp[n] = (n + 1) as f32;
        n += 1;
    }
    ramp
};

type Lane = [f32; LANES];

#[derive(Clone, Copy)]
struct Link {
    past: [[Lane; LONGEST_LINK + SLOTS]; 2],
}

#[derive(Clone, Copy)]
struct Trail {
    direct: [[Lane; NEAR_DELAY + SLOTS]; 2],
    links: [Link; LINKS],
}

struct Turns {
    first: [Lane; 2],
    links: [([Lane; 2], Lane); LINKS],
}

static TURNS: LazyLock<[Turns; GROUPS]> = LazyLock::new(|| {
    let lanes = |group: usize, value: &dyn Fn(&Path) -> f32| -> Lane {
        std::array::from_fn(|lane| {
            let path = PATHS[..DIFFUSED_PATHS].get(group * LANES + lane);
            path.map_or(0.0, value)
        })
    };
    std::array::from_fn(|group| Turns {
        first: [
            lanes(group, &|path| path.turn.0),
            lanes(group, &|path| path.turn.1),
        ],
        links: std::array::from_fn(|link| {
            let turn = [
                lanes(group, &|path| path.links[link].0 .0),
                lanes(group, &|path| path.links[link].0 .1),
            ];
            (turn, lanes(group, &|path| path.links[link].1))
        }),
    })
});

impl Trail {
    const EMPTY: Self = Self {
        direct: [[[0.0; LANES]; NEAR_DELAY + SLOTS]; 2],
        links: [Link {
            past: [[[0.0; LANES]; LONGEST_LINK + SLOTS]; 2],
        }; LINKS],
    };

    fn diffused(&mut self, sounds: [[&[f32]; LANES]; 2], turns: &Turns) -> [Track; LANES] {
        let mut late = [[[0.0; LANES]; SLOTS]; 2];
        for (row, sounds) in self.direct.iter_mut().zip(sounds) {
            row.copy_within(SLOTS.., 0);
            woven(sounds, &mut row[NEAR_DELAY..]);
        }
        for Link { past } in &mut self.links {
            for row in past {
                row.copy_within(SLOTS.., 0);
            }
        }
        for slot in 0..SLOTS {
            let (mut re, mut im) = ([0.0; LANES], [0.0; LANES]);
            for lane in 0..LANES {
                let x = (self.direct[0][slot][lane], self.direct[1][slot][lane]);
                (re[lane], im[lane]) = times(x, (turns.first[0][lane], turns.first[1][lane]));
            }
            for (link, (turn, decays)) in turns.links.iter().enumerate() {
                let [res, ims] = &mut self.links[link].past;
                let back = LONGEST_LINK - LINK_DELAYS[link] + slot;
                let (late_re, late_im) = (res[back], ims[back]);
                let (to_re, to_im) = (&mut res[LONGEST_LINK + slot], &mut ims[LONGEST_LINK + slot]);
                for lane in 0..LANES {
                    let decay = decays[lane];
                    let x = (re[lane], im[lane]);
                    let late = times(
                        (late_re[lane], late_im[lane]),
                        (turn[0][lane], turn[1][lane]),
                    );
                    let y = (fma(-decay, x.0, late.0), fma(-decay, x.1, late.1));
                    to_re[lane] = fma(decay, y.0, x.0);
                    to_im[lane] = fma(decay, y.1, x.1);
                    (re[lane], im[lane]) = y;
                }
            }
            (late[0][slot], late[1][slot]) = (re, im);
        }
        let mut out = [[[0.0; SLOTS]; 2]; LANES];
        for (part, late) in late.iter().enumerate() {
            unwoven(late, out.each_mut().map(|track| &mut track[part][..]));
        }
        out
    }
}

#[derive(Clone, Copy)]
struct Late([[f32; LATE_DELAY + SLOTS]; 2]);

impl Late {
    const EMPTY: Self = Self([[0.0; LATE_DELAY + SLOTS]; 2]);

    fn delayed(&mut self, sounds: [&[f32]; 2], delay: usize) -> [&[f32]; 2] {
        for (row, sound) in self.0.iter_mut().zip(sounds) {
            row.copy_within(SLOTS.., 0);
            row[LATE_DELAY..].copy_from_slice(sound);
        }
        self.0
            .each_ref()
            .map(|row| &row[LATE_DELAY - delay..][..SLOTS])
    }
}

#[derive(Clone, Copy)]
struct Followers {
    peak: [f32; BINS],
    fall: [f32; BINS],
    power: [f32; BINS],
}

impl Followers {
    const NEW: Self = Self {
        peak: [0.0; BINS],
        fall: [0.0; BINS],
        power: [0.0; BINS],
    };

    fn calm(&mut self, powers: &[[f32; SLOTS]; BINS]) -> [[f32; SLOTS]; BINS] {
        let mut out = [[0.0; SLOTS]; BINS];
        for slot in 0..SLOTS {
            let mut calm = [0.0; BINS];
            let powers: [f32; BINS] = std::array::from_fn(|bin| powers[bin][slot]);
            for bin in 0..BINS {
                let power = powers[bin];
                let peak = (self.peak[bin] * PEAK_DECAY).max(power);
                let fall = fma(FOLLOWED, peak - power - self.fall[bin], self.fall[bin]);
                let slow = fma(FOLLOWED, power - self.power[bin], self.power[bin]);
                (self.peak[bin], self.fall[bin], self.power[bin]) = (peak, fall, slow);
                let steep = ATTACK * fall;
                let less = slow / steep;
                calm[bin] = if steep <= slow { 1.0 } else { less };
            }
            for (out, calm) in out.iter_mut().zip(calm) {
                out[slot] = calm;
            }
        }
        out
    }
}

pub struct Stage {
    ahead: [[[f32; TAPS - 1 + SLOTS]; 2]; SPLIT_BANDS],
    trails: [Trail; GROUPS],
    late: [Late; BANDS - DIFFUSED],
    followers: Followers,
    mix: [[f32; 4]; BINS],
    reached: usize,
}

impl Stage {
    pub fn new() -> Self {
        Self {
            ahead: [[[0.0; TAPS - 1 + SLOTS]; 2]; SPLIT_BANDS],
            trails: [Trail::EMPTY; GROUPS],
            late: [Late::EMPTY; BANDS - DIFFUSED],
            followers: Followers::NEW,
            mix: [[1.0, 1.0, 0.0, 0.0]; BINS],
            reached: BANDS,
        }
    }

    pub fn spread(
        &mut self,
        picture: &Picture,
        low: &[Slots; LOW_BANDS],
        left: &mut [Slots; BANDS],
        right: &mut [Slots; BANDS],
    ) {
        const OUT: Range<usize> = HISTORY..HISTORY + SLOTS;
        const HUSH: [f32; SLOTS] = [0.0; SLOTS];
        let paths = &*PATHS;
        let silent = |slots: &Slots| {
            let points = slots.re[OUT].iter().zip(&slots.im[OUT]);
            points.fold(0, |all, (x, y)| all | x.to_bits() | y.to_bits()) << 1 == 0
        };
        let top = BANDS - left.iter().rev().take_while(|slots| silent(slots)).count();
        let top = top.max(DIFFUSED);
        let split = self.split(low);
        let whole = |band: usize| [&left[band].re[OUT], &left[band].im[OUT]];
        let sounds = |n: usize| match n.checked_sub(SPLIT) {
            None => split[n].each_ref().map(|row| &row[..]),
            Some(n) if n < DIFFUSED - SPLIT_BANDS => whole(SPLIT_BANDS + n),
            Some(_) => [&HUSH[..]; 2],
        };
        let mut powers = [[0.0; SLOTS]; BINS];
        let bands = (SPLIT_BANDS..top).map(whole);
        for (path, [re, im]) in paths.iter().zip((0..SPLIT).map(sounds).chain(bands)) {
            for ((power, re), im) in powers[path.bin].iter_mut().zip(re).zip(im) {
                *power += re * re + im * im;
            }
        }
        let mut mixes = self.mixes(picture);
        for ([_, _, three, four], calm) in mixes.iter_mut().zip(self.followers.calm(&powers)) {
            for ((c, d), calm) in three.iter_mut().zip(four).zip(calm) {
                *c *= calm;
                *d *= calm;
            }
        }
        let mut sides = [[[[0.0; SLOTS]; 2]; LANES]; GROUPS];
        for (n, (trail, sides)) in self.trails.iter_mut().zip(&mut sides).enumerate() {
            let group: [_; LANES] = std::array::from_fn(|lane| sounds(n * LANES + lane));
            let parts = [0, 1].map(|part| group.map(|sound| sound[part]));
            *sides = trail.diffused(parts, &TURNS[n]);
        }
        let sides = sides.as_flattened();
        for slots in left[..SPLIT_BANDS]
            .iter_mut()
            .chain(&mut right[..SPLIT_BANDS])
        {
            slots.re[OUT].fill(0.0);
            slots.im[OUT].fill(0.0);
        }
        for (n, sound) in split.iter().enumerate() {
            let (left, right) = (&mut left[SPLIT_FROM[n]], &mut right[SPLIT_FROM[n]]);
            let rows = [(&mut left.re, &mut right.re), (&mut left.im, &mut right.im)];
            for (part, (left, right)) in rows.into_iter().enumerate() {
                let (mut one, mut two) = (sound[part], [0.0; SLOTS]);
                blend(&mixes[paths[n].bin], &mut one, &sides[n][part], &mut two);
                for ((left, one), (right, two)) in left[OUT]
                    .iter_mut()
                    .zip(one)
                    .zip(right[OUT].iter_mut().zip(two))
                {
                    *left += one;
                    *right += two;
                }
            }
        }
        for band in SPLIT_BANDS..top {
            let n = SPLIT + band - SPLIT_BANDS;
            let (left, right) = (&mut left[band], &mut right[band]);
            let [re, im] = match n.checked_sub(DIFFUSED_PATHS) {
                None => sides[n].each_ref().map(|row| &row[..]),
                Some(late) => {
                    self.late[late].delayed([&left.re[OUT], &left.im[OUT]], paths[n].delay)
                }
            };
            let mix = &mixes[paths[n].bin];
            blend(mix, &mut left.re[OUT], re, &mut right.re[OUT]);
            blend(mix, &mut left.im[OUT], im, &mut right.im[OUT]);
        }
        for band in top..self.reached {
            self.late[band - DIFFUSED] = Late::EMPTY;
            right[band].re[OUT].fill(0.0);
            right[band].im[OUT].fill(0.0);
        }
        self.reached = top;
    }

    fn mixes(&mut self, picture: &Picture) -> [[[f32; SLOTS]; 4]; BINS] {
        let mut out = [[[0.0; SLOTS]; 4]; BINS];
        let table = &SHARED.mixes[picture.levels.fine];
        let highest = table.len() as i32 / 2;
        let mut from = 0;
        for scene in &picture.scenes[..picture.count] {
            let levels = coarser(&picture.levels, &scene.levels.values);
            let likeness = coarser(&picture.likeness, &scene.likeness.values);
            let count = scene.end - from;
            for bin in 0..BINS {
                let place = (levels[bin].clamp(-highest, highest) + highest) as usize;
                let next = table[place][likeness[bin] as usize];
                for (part, row) in out[bin].iter_mut().enumerate() {
                    let step = (next[part] - self.mix[bin][part]) / count as f32;
                    let first = self.mix[bin][part];
                    for (x, slot) in row[from..scene.end].iter_mut().zip(&RAMP) {
                        *x = first + step * slot;
                    }
                }
                self.mix[bin] = next;
            }
            from = scene.end;
        }
        out
    }

    fn split(&mut self, low: &[Slots; LOW_BANDS]) -> [Track; SPLIT] {
        let mut out = [[[0.0; SLOTS]; 2]; SPLIT];
        for (rows, slots) in self.ahead.iter_mut().zip(low) {
            for (row, new) in rows.iter_mut().zip([&slots.re, &slots.im]) {
                row.copy_within(SLOTS.., 0);
                row[TAPS - 1..].copy_from_slice(&new[HISTORY + AHEAD..]);
            }
        }
        let [first, rest @ ..] = &self.ahead;
        let eighth = |step: usize| (PI / 8.0 * step as f64).sin_cos();
        for q in 0..4 {
            let (mut even, mut odd) = ([[0.0; SLOTS]; 2], [[0.0; SLOTS]; 2]);
            fold(first, &mut even, 0, EIGHT_CHANNELS[0] / 2.0, 1.0);
            for (tap, by) in EIGHT_CHANNELS.iter().enumerate().skip(1) {
                let (sin, cos) = eighth((2 * q + 1) * tap);
                fold(first, &mut even, tap, by * cos as f32, 1.0);
                fold(first, &mut odd, tap, by * sin as f32, -1.0);
            }
            let other = [5, 4, 2, 3][q];
            for slot in 0..SLOTS {
                let (a, b) = (even[0][slot], even[1][slot]);
                let (c, d) = (-odd[1][slot], odd[0][slot]);
                out[q][0][slot] += a + c;
                out[q][1][slot] += b + d;
                out[other][0][slot] += a - c;
                out[other][1][slot] += b - d;
            }
        }
        for (band, rows) in rest.iter().enumerate() {
            let (mut even, mut odd) = ([[0.0; SLOTS]; 2], [[0.0; SLOTS]; 2]);
            fold(rows, &mut even, 0, TWO_CHANNELS[0] / 2.0, 1.0);
            for tap in (1..=TAPS / 2).step_by(2) {
                fold(rows, &mut odd, tap, TWO_CHANNELS[tap], 1.0);
            }
            let at = 6 + 2 * band;
            for part in 0..2 {
                for slot in 0..SLOTS {
                    out[at][part][slot] = even[part][slot] + odd[part][slot];
                    out[at + 1][part][slot] = even[part][slot] - odd[part][slot];
                }
            }
        }
        out
    }
}

fn blend(mix: &[[f32; SLOTS]; 4], left: &mut [f32], side: &[f32], right: &mut [f32]) {
    let [one, two, three, four] = mix;
    let mixes = one.iter().zip(two).zip(three.iter().zip(four));
    for (((left, right), side), ((a, b), (c, d))) in left.iter_mut().zip(right).zip(side).zip(mixes)
    {
        let middle = *left;
        *left = a * middle + c * side;
        *right = b * middle + d * side;
    }
}

fn fold(rows: &[[f32; TAPS - 1 + SLOTS]; 2], out: &mut Track, tap: usize, by: f32, sign: f32) {
    let middle = TAPS / 2;
    for (row, out) in rows.iter().zip(out) {
        let before = &row[middle - tap..][..SLOTS];
        let after = &row[middle + tap..][..SLOTS];
        for ((out, x), y) in out.iter_mut().zip(before).zip(after) {
            *out += by * (x + sign * y);
        }
    }
}

fn coarser(kind: &Kind, values: &[i32; PLACES]) -> [i32; BINS] {
    if kind.detail < 2 {
        return std::array::from_fn(|n| values[n]);
    }
    let half = |n: usize| (values[n] + values[n + 1]).div_euclid(2);
    [
        (2 * values[0] + values[1]) / 3,
        (values[1] + 2 * values[2]) / 3,
        (2 * values[3] + values[4]) / 3,
        (values[4] + 2 * values[5]) / 3,
        half(6),
        half(8),
        values[10],
        values[11],
        half(12),
        half(14),
        values[16],
        values[17],
        values[18],
        values[19],
        half(20),
        half(22),
        half(24),
        half(26),
        values[28..32].iter().sum::<i32>().div_euclid(4),
        half(32),
    ]
}
