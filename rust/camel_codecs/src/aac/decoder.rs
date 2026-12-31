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

use super::books::{
    Book, Code, Tables, ESCAPE, LONG_SCALE, MOST, NOISE_BOOK, SCALE_CENTRE, TABLES,
};
use super::filterbank::{Overlap, Room, Sequence, Window, LONG, SHORT};
use super::tables::{LONG_BANDS, RATES_FROM, SHORT_BANDS, TNS_BANDS};
use crate::bits::{Bits, Cache};
use crate::{Error, Result};
use std::f64::consts::PI;

pub const FRAMES: usize = LONG;

const DAMAGED: Error = Error::Corrupt(c"a damaged AAC packet");
const COUPLED: Error = Error::Unsupported(c"AAC with coupled channels");

const NOISE_FROM: i32 = 90;
const NOISE_FIRST_BITS: u32 = 9;
const FARTHEST: i32 = 255;
const BANDS: usize = 128;
const GROUP_BANDS: usize = 16;
const MOST_ORDER: usize = 12;
const MOST_SHORT_ORDER: usize = 7;
const OUT_OF_PHASE: u8 = 14;
const IN_PHASE: u8 = 15;

#[derive(Clone, Copy)]
struct Layout {
    window: Window,
    bands: usize,
    groups: usize,
    lengths: [u8; 8],
}

impl Layout {
    fn is_short(&self) -> bool {
        self.window.sequence == Sequence::Short
    }

    fn larger(&self) -> f32 {
        if self.is_short() {
            (LONG / SHORT) as f32
        } else {
            1.0
        }
    }

    fn each_band(&self, mut each: impl FnMut(usize, usize, usize, usize)) {
        let mut first = 0;
        for group in 0..self.groups {
            let length = usize::from(self.lengths[group]);
            for band in 0..self.bands {
                each(group * GROUP_BANDS + band, band, first, length);
            }
            first += length;
        }
    }
}

struct Filter {
    from: usize,
    to: usize,
    downwards: bool,
    weights: [f64; MOST_ORDER],
}

struct Channel {
    layout: Layout,
    books: [u8; BANDS],
    scales: [i32; BANDS],
    filters: Vec<Filter>,
    spectrum: [f32; LONG],
    overlap: Overlap,
}

impl Channel {
    const NEW: Self = Self {
        layout: Layout {
            window: Window {
                sequence: Sequence::Long,
                kaiser: false,
            },
            bands: 0,
            groups: 1,
            lengths: [1; 8],
        },
        books: [0; BANDS],
        scales: [0; BANDS],
        filters: Vec::new(),
        spectrum: [0.0; LONG],
        overlap: Overlap::EMPTY,
    };
}

struct Rate {
    long: Vec<usize>,
    short: Vec<usize>,
    shaped: [usize; 2],
}

impl Rate {
    fn new(sample_rate: u32) -> Self {
        let index = RATES_FROM
            .iter()
            .position(|&from| sample_rate >= from)
            .unwrap_or(RATES_FROM.len());
        let places = |widths: &[u8]| {
            let mut at = 0;
            std::iter::once(0)
                .chain(widths.iter().map(|&width| {
                    at += usize::from(width);
                    at
                }))
                .collect()
        };
        Self {
            long: places(LONG_BANDS[index]),
            short: places(SHORT_BANDS[index]),
            shaped: TNS_BANDS[index],
        }
    }

    fn places(&self, layout: &Layout) -> &[usize] {
        if layout.is_short() {
            &self.short
        } else {
            &self.long
        }
    }
}

pub struct Decoder {
    rate: Rate,
    channels: Vec<Channel>,
    extended: bool,
    room: Box<Room>,
    waves: Box<[[f32; LONG]; 2]>,
}

impl Decoder {
    pub fn new(sample_rate: u32, channels: u32) -> Self {
        Self {
            rate: Rate::new(sample_rate),
            channels: (0..channels).map(|_| Channel::NEW).collect(),
            extended: false,
            room: Box::new(Room::NEW),
            waves: Box::new([[0.0; LONG]; 2]),
        }
    }

    pub fn reset(&mut self) {
        for channel in &mut self.channels {
            channel.overlap = Overlap::EMPTY;
        }
    }

    pub fn extended(&self) -> bool {
        self.extended
    }

    pub fn read(&mut self, packet: &[u8], number: u32) -> Result<()> {
        let mut b = Cache::new(&Bits {
            bytes: packet,
            at: 0,
        });
        let mut filled = 0;
        self.extended = false;
        loop {
            match b.take(3) {
                0 | 3 => {
                    b.take(4);
                    self.single(&mut b, filled, number)?;
                    filled += 1;
                }
                1 => {
                    b.take(4);
                    self.pair(&mut b, filled, number)?;
                    filled += 2;
                }
                2 => return Err(COUPLED),
                4 => skip_data(&mut b),
                5 => skip_program(&mut b),
                6 => self.extended |= skip_fill(&mut b),
                _ => break,
            }
            if b.past_end() {
                return Err(DAMAGED);
            }
        }
        if b.past_end() || filled != self.channels.len() {
            return Err(DAMAGED);
        }
        Ok(())
    }

    fn single(&mut self, b: &mut Cache, at: usize, number: u32) -> Result<()> {
        let channel = self.channels.get_mut(at).ok_or(DAMAGED)?;
        read_channel(b, &self.rate, channel, None)?;
        noise(&self.rate, channel, |_| at, number);
        shape(channel);
        Ok(())
    }

    fn pair(&mut self, b: &mut Cache, at: usize, number: u32) -> Result<()> {
        let pair = self.channels.get_mut(at..at + 2).ok_or(DAMAGED)?;
        let [left, right] = pair else {
            return Err(DAMAGED);
        };
        let common = b.take(1) == 1;
        let mut joined = [false; BANDS];
        let mut chosen = false;
        let mut shared = None;
        if common {
            let layout = read_layout(b, &self.rate)?;
            let mask = b.take(2);
            layout.each_band(|index, _, _, _| {
                joined[index] = mask > 1 || mask == 1 && b.take(1) == 1;
            });
            chosen = mask == 1;
            shared = Some(layout);
        }
        read_channel(b, &self.rate, left, shared)?;
        read_channel(b, &self.rate, right, shared)?;
        if common {
            join(&self.rate, left, right, &joined, chosen);
        }
        noise(&self.rate, left, |_| at, number);
        let left_books = left.books;
        let alike = |index: usize| joined[index] && left_books[index] == NOISE_BOOK;
        noise(
            &self.rate,
            right,
            |index| if alike(index) { at } else { at + 1 },
            number,
        );
        shape(left);
        shape(right);
        Ok(())
    }

    pub fn sound(&mut self, out: &mut [f32]) -> Result<()> {
        let count = self.channels.len();
        let order = order(count);
        let mut finite = true;
        let Self {
            channels,
            room,
            waves,
            ..
        } = self;
        let mut sound = |channel: &mut Channel, wave: &mut [f32; LONG]| {
            channel
                .overlap
                .sound(&channel.spectrum, channel.layout.window, room, wave);
            finite &= wave.iter().fold(true, |all, x| all & x.is_finite());
        };
        if let [left, right] = &mut channels[..] {
            let [one, two] = &mut **waves;
            sound(left, one);
            sound(right, two);
            for ((frame, x), y) in out.as_chunks_mut::<2>().0.iter_mut().zip(one).zip(two) {
                *frame = [*x, *y];
            }
        } else {
            for (channel, &place) in channels.iter_mut().zip(order) {
                sound(channel, &mut waves[0]);
                for (frame, x) in out.chunks_exact_mut(count).zip(&waves[0]) {
                    frame[place] = *x;
                }
            }
        }
        if finite {
            Ok(())
        } else {
            Err(DAMAGED)
        }
    }
}

fn order(channels: usize) -> &'static [usize] {
    match channels {
        3 => &[2, 0, 1],
        4 => &[2, 0, 1, 3],
        5 => &[2, 0, 1, 3, 4],
        6 => &[2, 0, 1, 4, 5, 3],
        8 => &[2, 6, 7, 0, 1, 4, 5, 3],
        _ => &[0, 1],
    }
}

fn skip_data(b: &mut Cache) {
    b.take(4);
    let aligned = b.take(1) == 1;
    let mut count = b.take(8);
    if count == 255 {
        count += b.take(8);
    }
    if aligned {
        align(b);
    }
    b.skip(count as usize * 8);
}

fn align(b: &mut Cache) {
    b.skip(b.position().wrapping_neg() % 8);
}

fn skip_program(b: &mut Cache) {
    b.take(4 + 2 + 4);
    let pairs = b.take(4) + b.take(4) + b.take(4);
    let bass = b.take(2);
    let data = b.take(3);
    let coupled = b.take(4);
    for mixdown in [4, 4, 3] {
        if b.take(1) == 1 {
            b.take(mixdown);
        }
    }
    b.skip(((pairs + coupled) * 5 + (bass + data) * 4) as usize);
    align(b);
    let comment = b.take(8);
    b.skip(comment as usize * 8);
}

fn skip_fill(b: &mut Cache) -> bool {
    let mut count = b.take(4);
    if count == 15 {
        count = 14 + b.take(8);
    }
    if count == 0 {
        return false;
    }
    let kind = b.take(4);
    b.skip(count as usize * 8 - 4);
    kind == 13 || kind == 14
}

fn read_layout(b: &mut Cache, rate: &Rate) -> Result<Layout> {
    b.take(1);
    let sequence = match b.take(2) {
        0 => Sequence::Long,
        1 => Sequence::Start,
        2 => Sequence::Short,
        _ => Sequence::Stop,
    };
    let window = Window {
        sequence,
        kaiser: b.take(1) == 1,
    };
    let mut layout = Layout {
        window,
        bands: 0,
        groups: 1,
        lengths: [1; 8],
    };
    if sequence == Sequence::Short {
        layout.bands = b.take(4) as usize;
        let joins = b.take(7);
        for window in 0..7 {
            if joins >> (6 - window) & 1 == 1 {
                layout.lengths[layout.groups - 1] += 1;
            } else {
                layout.groups += 1;
            }
        }
    } else {
        layout.bands = b.take(6) as usize;
        if b.take(1) == 1 {
            return Err(DAMAGED);
        }
    }
    if layout.bands >= rate.places(&layout).len() {
        return Err(DAMAGED);
    }
    Ok(layout)
}

fn read_channel(
    b: &mut Cache,
    rate: &Rate,
    channel: &mut Channel,
    shared: Option<Layout>,
) -> Result<()> {
    let gain = b.take(8) as i32;
    channel.layout = match shared {
        Some(layout) => layout,
        None => read_layout(b, rate)?,
    };
    read_books(b, channel)?;
    read_scales(b, gain, channel)?;
    let mut pulses = [(0, 0); 4];
    let pulses = if b.take(1) == 1 {
        read_pulses(b, rate, channel, &mut pulses)?
    } else {
        &[]
    };
    channel.filters.clear();
    if b.take(1) == 1 {
        read_filters(b, rate, channel)?;
    }
    if b.take(1) == 1 {
        return Err(DAMAGED);
    }
    read_spectrum(b, rate, channel)?;
    for &(line, amount) in pulses {
        add_pulse(rate, channel, line, amount);
    }
    Ok(())
}

fn read_books(b: &mut Cache, channel: &mut Channel) -> Result<()> {
    let layout = &channel.layout;
    let bits = if layout.is_short() { 3 } else { 5 };
    let more = (1 << bits) - 1;
    channel.books.fill(0);
    for group in 0..layout.groups {
        let mut band = 0;
        while band < layout.bands {
            let book = b.take(4) as u8;
            if book == 12 {
                return Err(DAMAGED);
            }
            let from = band;
            loop {
                let step = b.take(bits);
                band += step as usize;
                if step != more || band > layout.bands {
                    break;
                }
            }
            if band > layout.bands || b.past_end() {
                return Err(DAMAGED);
            }
            let row = group * GROUP_BANDS;
            channel.books[row + from..row + band].fill(book);
        }
    }
    Ok(())
}

fn read_scales(b: &mut Cache, gain: i32, channel: &mut Channel) -> Result<()> {
    let tables = &*TABLES;
    let Channel {
        layout,
        books,
        scales,
        ..
    } = channel;
    let mut level = gain;
    let mut position = 0;
    let mut noise = gain - NOISE_FROM;
    let mut noise_begun = false;
    for group in 0..layout.groups {
        let row = group * GROUP_BANDS;
        for index in row..row + layout.bands {
            let mut step = || {
                b.refill();
                let code = tables.scales.find(b.bits);
                b.consume(code.length());
                code.number() - SCALE_CENTRE
            };
            let (track, within) = match books[index] {
                0 => {
                    scales[index] = 0;
                    continue;
                }
                NOISE_BOOK if !noise_begun => {
                    noise_begun = true;
                    noise += b.take(NOISE_FIRST_BITS) as i32 - (1 << (NOISE_FIRST_BITS - 1));
                    (&noise, -FARTHEST..=FARTHEST)
                }
                NOISE_BOOK => {
                    noise += step();
                    (&noise, -FARTHEST..=FARTHEST)
                }
                OUT_OF_PHASE | IN_PHASE => {
                    position += step();
                    (&position, -FARTHEST..=FARTHEST)
                }
                _ => {
                    level += step();
                    (&level, 0..=FARTHEST)
                }
            };
            if !within.contains(track) {
                return Err(DAMAGED);
            }
            scales[index] = *track;
        }
    }
    Ok(())
}

fn read_pulses<'a>(
    b: &mut Cache,
    rate: &Rate,
    channel: &Channel,
    pulses: &'a mut [(usize, u32); 4],
) -> Result<&'a [(usize, u32)]> {
    let count = b.take(2) as usize + 1;
    let band = b.take(6) as usize;
    if channel.layout.is_short() || band >= rate.long.len() {
        return Err(DAMAGED);
    }
    let mut line = rate.long[band];
    for pulse in &mut pulses[..count] {
        line += b.take(5) as usize;
        if line >= LONG {
            return Err(DAMAGED);
        }
        *pulse = (line, b.take(4));
    }
    Ok(&pulses[..count])
}

fn add_pulse(rate: &Rate, channel: &mut Channel, line: usize, amount: u32) {
    let band = rate.long.partition_point(|&at| at <= line) - 1;
    if !(1..=ESCAPE).contains(&channel.books[band]) {
        return;
    }
    let gain = TABLES.gains[channel.scales[band] as usize];
    let x = &mut channel.spectrum[line];
    let was = (x.abs() / gain).powf(0.75).round() as usize;
    let now = TABLES.powers[(was + amount as usize).min(MOST)] * gain;
    *x = if *x > 0.0 { now } else { -now };
}

fn read_filters(b: &mut Cache, rate: &Rate, channel: &mut Channel) -> Result<()> {
    let layout = &channel.layout;
    let short = layout.is_short();
    let places = rate.places(layout);
    let (windows, count_bits, length_bits, order_bits, most) = if short {
        (8, 1, 4, 3, MOST_SHORT_ORDER)
    } else {
        (1, 2, 6, 5, MOST_ORDER)
    };
    let limit = rate.shaped[usize::from(short)].min(layout.bands);
    for window in 0..windows {
        let count = b.take(count_bits);
        if count == 0 {
            continue;
        }
        let fine = b.take(1);
        let mut top = places.len() - 1;
        for _ in 0..count {
            let bottom = top.saturating_sub(b.take(length_bits) as usize);
            let order = b.take(order_bits) as usize;
            if order > most {
                return Err(DAMAGED);
            }
            if order > 0 {
                let downwards = b.take(1) == 1;
                let bits = 3 + fine - b.take(1);
                let mut weights = [0.0; MOST_ORDER];
                for n in 0..order {
                    let value = (b.take(bits) << (32 - bits)) as i32 >> (32 - bits);
                    let steps = (8 << fine) - value.signum();
                    let reflection = (PI * f64::from(value) / f64::from(steps)).sin();
                    let before = weights;
                    for i in 0..n {
                        weights[i] += reflection * before[n - 1 - i];
                    }
                    weights[n] = reflection;
                }
                let place = |band: usize| window * SHORT + places[band.min(limit)];
                channel.filters.push(Filter {
                    from: place(bottom),
                    to: place(top),
                    downwards,
                    weights,
                });
            }
            top = bottom;
        }
    }
    Ok(())
}

fn read_spectrum(b: &mut Cache, rate: &Rate, channel: &mut Channel) -> Result<()> {
    let Channel {
        layout,
        books,
        scales,
        spectrum,
        ..
    } = channel;
    let places = rate.places(layout);
    let larger = layout.larger();
    let tables = &*TABLES;
    spectrum.fill(0.0);
    let mut first = 0;
    for group in 0..layout.groups {
        let row = group * GROUP_BANDS;
        let length = usize::from(layout.lengths[group]);
        for band in 0..layout.bands {
            let book = books[row + band];
            if !(1..=ESCAPE).contains(&book) {
                continue;
            }
            let gain = tables.gains[scales[row + band] as usize] * larger;
            for window in first..first + length {
                let from = window * SHORT;
                let lines = &mut spectrum[from + places[band]..from + places[band + 1]];
                read_lines(b, tables, book, gain, lines)?;
            }
            if b.past_end() {
                return Err(DAMAGED);
            }
        }
        first += length;
    }
    Ok(())
}

fn read_lines(
    b: &mut Cache,
    tables: &Tables,
    number: u8,
    gain: f32,
    lines: &mut [f32],
) -> Result<()> {
    let book = &tables.books[usize::from(number) - 1];
    if number <= 4 {
        for lines in lines.as_chunks_mut::<4>().0 {
            read_code(b, tables, book, gain, lines);
        }
    } else if number < ESCAPE {
        for lines in lines.as_chunks_mut::<2>().0 {
            read_code(b, tables, book, gain, lines);
        }
    } else {
        for lines in lines.as_chunks_mut::<2>().0 {
            let code = read_code(b, tables, book, gain, lines);
            if !code.is_whole() {
                for (n, line) in lines.iter_mut().enumerate() {
                    if code.field(n as u32) == 0 {
                        *line = (tables.powers[escaped(b)?] * gain).copysign(*line);
                    }
                }
            }
        }
    }
    Ok(())
}

#[inline(always)]
fn read_code<const COUNT: usize>(
    b: &mut Cache,
    tables: &Tables,
    book: &Book,
    gain: f32,
    lines: &mut [f32; COUNT],
) -> Code {
    b.refill();
    let code = book.find(b.bits);
    b.consume(code.length());
    for (n, line) in lines.iter_mut().enumerate() {
        *line = tables.signed_powers[code.field(n as u32)] * gain;
    }
    if !code.is_whole() {
        for line in lines {
            if *line != 0.0 {
                *line = if b.bits >> 63 == 1 { -*line } else { *line };
                b.consume(1);
            }
        }
    }
    code
}

#[inline]
fn escaped(b: &mut Cache) -> Result<usize> {
    let ones = b.bits.leading_ones();
    if ones > 8 {
        return Err(DAMAGED);
    }
    b.consume(ones + 1);
    let bits = ones + 4;
    let rest = b.bits >> (64 - bits);
    b.consume(bits);
    Ok((1 << bits) + rest as usize)
}

fn join(
    rate: &Rate,
    left: &mut Channel,
    right: &mut Channel,
    joined: &[bool; BANDS],
    chosen: bool,
) {
    let layout = left.layout;
    let places = rate.places(&layout);
    layout.each_band(|index, band, first, length| {
        let book = right.books[index];
        let joined = joined[index];
        let beside = book == OUT_OF_PHASE || book == IN_PHASE;
        let noisy = book == NOISE_BOOK && left.books[index] == NOISE_BOOK;
        if !beside && (!joined || noisy) {
            return;
        }
        let from = first * SHORT;
        let quieter = (-0.25 * right.scales[index] as f32).exp2();
        let level = if (joined && chosen) == (book == IN_PHASE) {
            -quieter
        } else {
            quieter
        };
        for window in 0..length {
            let at = from + window * SHORT;
            let range = at + places[band]..at + places[band + 1];
            let lines = left.spectrum[range.clone()]
                .iter_mut()
                .zip(&mut right.spectrum[range]);
            if beside {
                lines.for_each(|(left, right)| *right = *left * level);
            } else {
                lines.for_each(|(left, right)| (*left, *right) = (*left + *right, *left - *right));
            }
        }
    });
}

fn noise(rate: &Rate, channel: &mut Channel, source: impl Fn(usize) -> usize, number: u32) {
    let Channel {
        layout,
        books,
        scales,
        spectrum,
        ..
    } = channel;
    let places = rate.places(layout);
    let larger = layout.larger();
    layout.each_band(|index, band, first, length| {
        if books[index] != NOISE_BOOK {
            return;
        }
        let level = (scales[index] as f32 / 4.0).exp2() * LONG_SCALE * larger;
        for window in first..first + length {
            let place = (source(index) * LONG + window * SHORT + places[band]) as u32;
            let mut state = number.wrapping_mul(0x9E37_79B1) ^ place.wrapping_mul(0x85EB_CA77);
            state = (state ^ state >> 15).wrapping_mul(0xC2B2_AE3D);
            let from = window * SHORT;
            let lines = &mut spectrum[from + places[band]..from + places[band + 1]];
            let mut energy = 0.0;
            for line in &mut *lines {
                state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                *line = state as i32 as f32 / 2_147_483_648.0;
                energy += *line * *line;
            }
            let scale = level / energy.max(f32::MIN_POSITIVE).sqrt();
            lines.iter_mut().for_each(|line| *line *= scale);
        }
    });
}

fn shape(channel: &mut Channel) {
    for filter in &channel.filters {
        let mut state = [0.0; MOST_ORDER + 1];
        let mut pass = |x: &mut f32| {
            let y = f64::from(*x) + state[0];
            *x = y as f32;
            for n in 0..MOST_ORDER {
                state[n] = state[n + 1] - filter.weights[n] * y;
            }
        };
        let lines = &mut channel.spectrum[filter.from..filter.to.max(filter.from)];
        if filter.downwards {
            lines.iter_mut().rev().for_each(&mut pass);
        } else {
            lines.iter_mut().for_each(&mut pass);
        }
    }
}
