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

use super::bands::{Bands, Shape, MOST_BANDS, MOST_NOISE_BANDS};
use super::books::Book;
use super::extension_tables::{
    BALANCE_BANDS, BALANCE_FINE_BANDS, BALANCE_FINE_TIME, BALANCE_TIME, ENVELOPE_BANDS,
    ENVELOPE_FINE_BANDS, ENVELOPE_FINE_TIME, ENVELOPE_TIME, NOISE_BALANCE_TIME, NOISE_TIME,
};
use super::qmf::BANDS;
use super::stereo::Picture;
use crate::bits::Cache;
use std::f32::consts::SQRT_2;
use std::sync::LazyLock;

pub const PARTS: usize = 16;
pub const MOST_ENVELOPES: usize = 8;
const MOST_OVERLAP: usize = 3;
const CHECKSUM_BITS: u32 = 10;
const CHECKSUM: u32 = 0x233;
const STEREO: u32 = 2;
const HIGHEST_LEVEL: i32 = 70;
const HIGHEST_NOISE: i32 = 35;
const FIRST_LEVEL: i32 = 6;
const NOISE_ONE: i32 = 6;

struct Books {
    levels: [[[Book; 2]; 2]; 2],
    noise: [Book; 2],
}

static BOOKS: LazyLock<Books> = LazyLock::new(|| {
    let book = Book::of_numbers;
    Books {
        levels: [
            [
                [book(&ENVELOPE_FINE_BANDS), book(&ENVELOPE_FINE_TIME)],
                [book(&ENVELOPE_BANDS), book(&ENVELOPE_TIME)],
            ],
            [
                [book(&BALANCE_FINE_BANDS), book(&BALANCE_FINE_TIME)],
                [book(&BALANCE_BANDS), book(&BALANCE_TIME)],
            ],
        ],
        noise: [book(&NOISE_TIME), book(&NOISE_BALANCE_TIME)],
    }
});
const CENTRES: [[i32; 2]; 2] = [[60, 31], [24, 12]];
const FIRST_BITS: [[u32; 2]; 2] = [[7, 6], [6, 5]];
const FIRST_NOISE_BITS: u32 = 5;

#[derive(Clone, Copy)]
pub struct Header {
    shape: Shape,
    coarse: bool,
    pub limiter: usize,
    pub limit: usize,
    pub interpolated: bool,
    pub smoothed: bool,
}

impl Header {
    fn read(b: &mut Cache) -> Self {
        let coarse = b.take(1) == 1;
        let start = b.take(4) as u8;
        let stop = b.take(4) as u8;
        let crossover = b.take(3) as u8;
        b.take(2);
        let (more, limits) = (b.take(1) == 1, b.take(1) == 1);
        let (scale, altered, noise_bands) = if more {
            (b.take(2) as u8, b.take(1) == 1, b.take(2) as u8)
        } else {
            (2, true, 2)
        };
        let (limiter, limit, interpolated, smoothed) = if limits {
            let bands = b.take(2) as usize;
            (bands, b.take(2) as usize, b.take(1) == 1, b.take(1) == 0)
        } else {
            (2, 2, true, false)
        };
        Self {
            shape: Shape {
                start,
                stop,
                crossover,
                scale,
                altered,
                noise_bands,
            },
            coarse,
            limiter,
            limit,
            interpolated,
            smoothed,
        }
    }
}

#[derive(Clone, Copy, Default)]
pub struct Grid {
    pub envelopes: usize,
    pub borders: [usize; MOST_ENVELOPES + 1],
    pub fine: [bool; MOST_ENVELOPES],
    pub middle: usize,
    pub transient: Option<usize>,
    even: bool,
}

impl Grid {
    fn read(b: &mut Cache) -> Option<Self> {
        let kind = b.take(2);
        let mut grid = Self::default();
        if kind == 0 {
            grid.even = true;
            grid.envelopes = 1 << b.take(2);
            grid.fine = [b.take(1) == 1; MOST_ENVELOPES];
            for (n, border) in grid.borders.iter_mut().enumerate() {
                *border = (n * PARTS / grid.envelopes).min(PARTS);
            }
            grid.middle = grid.borders[grid.envelopes / 2];
            return Some(grid);
        }
        let first = if kind == 1 { 0 } else { b.take(2) as usize };
        let last = PARTS + if kind == 2 { 0 } else { b.take(2) as usize };
        let ahead = if kind == 1 { 0 } else { b.take(2) as usize };
        let behind = if kind == 2 { 0 } else { b.take(2) as usize };
        let count = ahead + behind + 1;
        grid.envelopes = count;
        grid.borders[0] = first;
        grid.borders[count] = last;
        let mut step = || 2 * b.take(2) as usize + 2;
        for n in 1..=ahead {
            grid.borders[n] = (grid.borders[n - 1] + step()).min(last);
        }
        for n in (count - behind..count).rev() {
            grid.borders[n] = grid.borders[n + 1].saturating_sub(step());
        }
        let pointer = b.take([1, 2, 2, 3, 3, 3, 3][count - 1]) as usize;
        if pointer > count {
            return None;
        }
        grid.transient = match (kind, pointer) {
            (_, 0) | (2, 1) => None,
            (2, _) => Some(pointer - 1),
            _ => Some(count + 1 - pointer),
        };
        for n in 0..count {
            let place = if kind == 1 { count - 1 - n } else { n };
            grid.fine[place] = b.take(1) == 1;
        }
        grid.middle = match (kind, pointer, grid.transient) {
            (2, 0, _) => grid.borders[1],
            (_, 0 | 1, _) | (_, _, None) => grid.borders[count - 1],
            (_, _, Some(transient)) => grid.borders[transient],
        };
        grid.is_sound().then_some(grid)
    }

    fn is_sound(&self) -> bool {
        let borders = &self.borders[..=self.envelopes];
        borders.is_sorted()
            && borders[0] < borders[self.envelopes]
            && borders[0] <= MOST_OVERLAP
            && (PARTS..=PARTS + MOST_OVERLAP).contains(&borders[self.envelopes])
    }

    pub fn end(&self) -> usize {
        self.borders[self.envelopes]
    }

    fn noises(&self) -> usize {
        self.envelopes.min(2)
    }
}

pub struct Channel {
    pub grid: Grid,
    pub levels: [[f32; MOST_BANDS]; MOST_ENVELOPES],
    pub noise: [[f32; MOST_NOISE_BANDS]; 2],
    pub chirps: [f32; MOST_NOISE_BANDS],
    pub sines: [bool; BANDS],
    pub sines_before: [bool; BANDS],
    pub transient_before: bool,
    timewise: [bool; MOST_ENVELOPES],
    noise_timewise: [bool; 2],
    steps: [[i32; MOST_BANDS]; MOST_ENVELOPES],
    noise_steps: [[i32; MOST_NOISE_BANDS]; 2],
    levels_before: [i32; MOST_BANDS],
    noise_before: [i32; MOST_NOISE_BANDS],
    modes: [usize; MOST_NOISE_BANDS],
    settled: bool,
    noise_settled: bool,
}

impl Channel {
    fn new() -> Self {
        Self {
            grid: Grid::default(),
            levels: [[0.0; MOST_BANDS]; MOST_ENVELOPES],
            noise: [[0.0; MOST_NOISE_BANDS]; 2],
            chirps: [0.0; MOST_NOISE_BANDS],
            sines: [false; BANDS],
            sines_before: [false; BANDS],
            transient_before: false,
            timewise: [false; MOST_ENVELOPES],
            noise_timewise: [false; 2],
            steps: [[0; MOST_BANDS]; MOST_ENVELOPES],
            noise_steps: [[0; MOST_NOISE_BANDS]; 2],
            levels_before: [0; MOST_BANDS],
            noise_before: [0; MOST_NOISE_BANDS],
            modes: [0; MOST_NOISE_BANDS],
            settled: false,
            noise_settled: false,
        }
    }

    fn take_grid(&mut self, grid: Grid) {
        self.transient_before = self.grid.transient == Some(self.grid.envelopes);
        self.grid = grid;
    }

    fn read_directions(&mut self, b: &mut Cache) {
        for timewise in &mut self.timewise[..self.grid.envelopes] {
            *timewise = b.take(1) == 1;
        }
        for timewise in &mut self.noise_timewise[..self.grid.noises()] {
            *timewise = b.take(1) == 1;
        }
        self.settled |= !self.timewise[0];
        self.noise_settled |= !self.noise_timewise[0];
    }

    fn take_modes(&mut self, modes: &[usize]) {
        const WIDTHS: [[f32; 4]; 4] = [
            [0.0, 0.6, 0.9, 0.98],
            [0.6, 0.75, 0.9, 0.98],
            [0.0, 0.75, 0.9, 0.98],
            [0.0, 0.75, 0.9, 0.98],
        ];
        for ((chirp, before), &now) in self.chirps.iter_mut().zip(&mut self.modes).zip(modes) {
            let wanted = WIDTHS[*before][now];
            let part = if wanted < *chirp { 0.75 } else { 0.90625 };
            let next = part * wanted + (1.0 - part) * *chirp;
            *chirp = if next < 0.015625 { 0.0 } else { next };
            *before = now;
        }
    }

    fn read_levels(
        &mut self,
        b: &mut Cache,
        bands: &Bands,
        coarse: bool,
        balance: bool,
    ) -> Option<()> {
        let (kind, amount) = (usize::from(balance), usize::from(coarse));
        let books = &BOOKS.levels[kind][amount];
        let centre = CENTRES[kind][amount];
        let highest = HIGHEST_LEVEL >> amount;
        let single = 2 * (bands.low.len() - 1) + 1 - bands.high.len();
        for level in &mut self.levels_before {
            *level = (*level).max(0);
        }
        for envelope in 0..self.grid.envelopes {
            let fine = self.grid.fine[envelope];
            let timewise = self.timewise[envelope];
            let book = &books[usize::from(timewise)];
            let mut value = 0;
            for band in 0..bands.edges(fine).len() - 1 {
                let places = if fine || band < single {
                    band..band + 1
                } else {
                    2 * band - single..2 * band - single + 2
                };
                if timewise {
                    value = self.levels_before[places.start];
                }
                value += if band == 0 && !timewise {
                    (b.take(FIRST_BITS[kind][amount]) as i32) << kind
                } else {
                    (book.read(b) - centre) << kind
                };
                if value > highest {
                    return None;
                }
                self.levels_before[places].fill(value);
                self.steps[envelope][band] = value.max(0);
            }
        }
        Some(())
    }

    fn read_noise(&mut self, b: &mut Cache, bands: &Bands, balance: bool) {
        let kind = usize::from(balance);
        let books = [&BOOKS.levels[kind][1][0], &BOOKS.noise[kind]];
        for level in &mut self.noise_before {
            *level = (*level).clamp(0, HIGHEST_NOISE);
        }
        for noise in 0..self.grid.noises() {
            let timewise = self.noise_timewise[noise];
            let mut value = 0;
            for band in 0..bands.noise.len() - 1 {
                if timewise {
                    value = self.noise_before[band];
                }
                value += if band == 0 && !timewise {
                    (b.take(FIRST_NOISE_BITS) as i32) << kind
                } else {
                    (books[usize::from(timewise)].read(b) - CENTRES[kind][1]) << kind
                };
                self.noise_before[band] = value;
                self.noise_steps[noise][band] = value.clamp(0, HIGHEST_NOISE);
            }
        }
    }

    fn read_sines(&mut self, b: &mut Cache, bands: &Bands) {
        self.sines_before = self.sines;
        self.sines = [false; BANDS];
        if b.take(1) == 1 {
            for edges in bands.high.windows(2) {
                self.sines[(edges[0] + edges[1]) / 2] = b.take(1) == 1;
            }
        }
    }

    fn weigh(&mut self, coarse: bool) {
        for (levels, steps) in self.levels.iter_mut().zip(&self.steps) {
            for (level, &step) in levels.iter_mut().zip(steps) {
                *level = power_of_halves(level_in_halves(step, coarse));
            }
        }
        for (levels, steps) in self.noise.iter_mut().zip(&self.noise_steps) {
            for (level, &step) in levels.iter_mut().zip(steps) {
                *level = power_of_halves(2 * (NOISE_ONE - step));
            }
        }
    }
}

fn level_in_halves(step: i32, coarse: bool) -> i32 {
    (step << u32::from(coarse)) + 2 * FIRST_LEVEL
}

fn power_of_halves(halves: i32) -> f32 {
    let whole = f32::from_bits(((halves >> 1) + 127) as u32 * (1 << 23));
    whole * [1.0, SQRT_2][(halves & 1) as usize]
}

fn weigh_joined(left: &mut Channel, right: &mut Channel, coarse: bool) {
    const MIDDLE: i32 = 24;
    let share = |whole: f32, balance: i32| {
        [-balance, balance].map(|other| whole / (1.0 + power_of_halves(other)))
    };
    for (n, steps) in left.steps.iter().enumerate() {
        for (band, &step) in steps.iter().enumerate() {
            let whole = power_of_halves(level_in_halves(step, coarse) + 2);
            let balance = (right.steps[n][band] << u32::from(coarse)) - MIDDLE;
            [left.levels[n][band], right.levels[n][band]] = share(whole, balance);
        }
    }
    for (n, steps) in left.noise_steps.iter().enumerate() {
        for (band, &step) in steps.iter().enumerate() {
            let whole = power_of_halves(2 * (NOISE_ONE + 1 - step));
            let balance = 2 * right.noise_steps[n][band] - MIDDLE;
            [left.noise[n][band], right.noise[n][band]] = share(whole, balance);
        }
    }
}

pub struct Extension {
    pub header: Option<Header>,
    pub bands: Bands,
    pub channels: Vec<Channel>,
    pub picture: Option<Picture>,
    pub present: bool,
    pub renewed: bool,
    told: bool,
}

impl Extension {
    pub fn new(channels: usize) -> Self {
        Self {
            header: None,
            bands: Bands::default(),
            channels: (0..channels).map(|_| Channel::new()).collect(),
            picture: None,
            present: false,
            renewed: false,
            told: false,
        }
    }

    pub fn forget(&mut self) {
        self.told = false;
        self.channels.fill_with(Channel::new);
        if let Some(picture) = &mut self.picture {
            picture.forget();
        }
    }

    pub fn begin(&mut self) {
        self.present = false;
        self.renewed = false;
        if let Some(picture) = &mut self.picture {
            picture.repeat();
        }
    }

    pub fn told(&self) -> bool {
        self.told
    }

    pub fn settled(&self) -> bool {
        self.channels
            .iter()
            .all(|channel| channel.settled && channel.noise_settled)
            && self.picture.as_ref().is_none_or(Picture::settled)
    }

    pub fn read(&mut self, b: &mut Cache, rate: u32, end: usize, checked: bool) -> Option<()> {
        if checked && b.take(CHECKSUM_BITS) != checksum(b, end) {
            return None;
        }
        if b.take(1) == 1 {
            self.take_header(Header::read(b), rate);
        }
        let Some(header) = self.header else {
            return Some(());
        };
        let bands = std::mem::take(&mut self.bands);
        let done = match &mut self.channels[..] {
            [channel] => read_one(b, &header, &bands, channel),
            [left, right] => read_two(b, &header, &bands, left, right),
            _ => None,
        };
        self.bands = bands;
        done?;
        if b.take(1) == 1 {
            self.read_more(b)?;
        }
        self.present = true;
        (b.position() <= end).then_some(())
    }

    fn take_header(&mut self, header: Header, rate: u32) {
        if self
            .header
            .is_none_or(|before| before.shape != header.shape)
        {
            let Some(bands) = Bands::new(rate, &header.shape) else {
                self.header = None;
                return;
            };
            self.bands = bands;
            self.renewed = true;
            for channel in &mut self.channels {
                channel.sines = [false; BANDS];
            }
        }
        self.header = Some(header);
        if !self.told {
            self.told = true;
            for channel in &mut self.channels {
                channel.settled = false;
                channel.noise_settled = false;
            }
        }
    }

    fn read_more(&mut self, b: &mut Cache) -> Option<()> {
        let mut bytes = b.take(4) as usize;
        if bytes == 15 {
            bytes += b.take(8) as usize;
        }
        let end = b.position() + 8 * bytes;
        if self.channels.len() == 1 && bytes > 0 && b.take(2) == STEREO {
            self.picture.get_or_insert_with(Picture::new).read(b)?;
        }
        b.skip(end.checked_sub(b.position())?);
        Some(())
    }
}

fn checksum(b: &Cache, end: usize) -> u32 {
    let mut rest = b.clone();
    let mut state = 0;
    for _ in 0..end.saturating_sub(b.position()) {
        let odd = state >> (CHECKSUM_BITS - 1) ^ rest.take(1);
        state = state << 1 & ((1 << CHECKSUM_BITS) - 1);
        if odd == 1 {
            state ^= CHECKSUM;
        }
    }
    state
}

fn read_modes(b: &mut Cache, bands: &Bands) -> Vec<usize> {
    let count = bands.noise.len() - 1;
    (0..count).map(|_| b.take(2) as usize).collect()
}

fn is_coarse(header: &Header, grid: &Grid) -> bool {
    header.coarse && !(grid.even && grid.envelopes == 1)
}

fn read_one(b: &mut Cache, header: &Header, bands: &Bands, channel: &mut Channel) -> Option<()> {
    if b.take(1) == 1 {
        b.take(4);
    }
    channel.take_grid(Grid::read(b)?);
    channel.read_directions(b);
    channel.take_modes(&read_modes(b, bands));
    let coarse = is_coarse(header, &channel.grid);
    channel.read_levels(b, bands, coarse, false)?;
    channel.read_noise(b, bands, false);
    channel.read_sines(b, bands);
    channel.weigh(coarse);
    Some(())
}

fn read_two(
    b: &mut Cache,
    header: &Header,
    bands: &Bands,
    left: &mut Channel,
    right: &mut Channel,
) -> Option<()> {
    if b.take(1) == 1 {
        b.take(8);
    }
    let joined = b.take(1) == 1;
    let grid = Grid::read(b)?;
    left.take_grid(grid);
    right.take_grid(if joined { grid } else { Grid::read(b)? });
    left.read_directions(b);
    right.read_directions(b);
    let modes = read_modes(b, bands);
    left.take_modes(&modes);
    right.take_modes(&if joined { modes } else { read_modes(b, bands) });
    let coarse = is_coarse(header, &left.grid);
    let right_coarse = is_coarse(header, &right.grid);
    left.read_levels(b, bands, coarse, false)?;
    if joined {
        left.read_noise(b, bands, false);
        right.read_levels(b, bands, right_coarse, true)?;
    } else {
        right.read_levels(b, bands, right_coarse, false)?;
        left.read_noise(b, bands, false);
    }
    right.read_noise(b, bands, joined);
    left.read_sines(b, bands);
    right.read_sines(b, bands);
    if joined {
        weigh_joined(left, right, coarse);
    } else {
        left.weigh(coarse);
        right.weigh(right_coarse);
    }
    Some(())
}
