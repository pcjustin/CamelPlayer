// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Copyright (c) 2011 Apple Inc. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// Changed by CamelPlayer: written anew in Rust after Apple's reference decoder.

use crate::mp4::{self, Packets, Track};
use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo, Trimmed};

const ENDS_EARLY: Error = Error::Corrupt(c"the file ends early");
const DAMAGED: Error = Error::Corrupt(c"a damaged ALAC packet");
const MOST_FRAMES: u32 = 65_536;

#[derive(Debug, Clone, Copy)]
struct Config {
    packet_frames: u32,
    bits: u32,
    history: u32,
    first_mean: u32,
    most_low_bits: u32,
    channels: u32,
    rate: u32,
}

impl Config {
    fn read(bytes: &[u8; 28]) -> Result<Self> {
        let long = |at: usize| u32::from_be_bytes(std::array::from_fn(|byte| bytes[at + byte]));
        let config = Self {
            packet_frames: long(4),
            bits: bytes[9].into(),
            history: bytes[10].into(),
            first_mean: bytes[11].into(),
            most_low_bits: bytes[12].into(),
            channels: bytes[13].into(),
            rate: long(24),
        };
        if bytes[8] != 0 {
            return Err(Error::Unsupported(c"a newer version of ALAC"));
        }
        if !matches!(config.bits, 16 | 24) {
            return Err(Error::Unsupported(c"ALAC of other than 16 or 24 bits"));
        }
        if !(1..=8).contains(&config.channels) {
            return Err(Error::Unsupported(c"no channels or too many"));
        }
        if !(1..=MOST_FRAMES).contains(&config.packet_frames)
            || !(1..=31).contains(&config.most_low_bits)
            || config.rate == 0
        {
            return Err(Error::Corrupt(c"a damaged ALAC configuration"));
        }
        Ok(config)
    }

    fn order(&self) -> (&'static [usize], u32) {
        match self.channels {
            1 => (&[0], 0),
            2 => (&[0, 1], 0),
            3 => (&[2, 0, 1], 0x7),
            4 => (&[2, 0, 1, 3], 0x107),
            5 => (&[2, 0, 1, 3, 4], 0x37),
            6 => (&[2, 0, 1, 4, 5, 3], 0x3F),
            7 => (&[2, 0, 1, 5, 6, 4, 3], 0x70F),
            _ => (&[2, 4, 5, 0, 1, 6, 7, 3], 0x6CF),
        }
    }
}

pub struct Alac {
    input: Input,
    packets: Packets,
    decoder: Decoder,
    info: StreamInfo,
    packet: u32,
    block: Vec<i32>,
    from: usize,
    damage: Vec<u64>,
    damaged_to: Option<u64>,
}

pub fn open(source: Box<dyn Source>) -> Result<Box<dyn Stream>> {
    let mut input = Input::new(source);
    let mut track = Track::open(&mut input, b"alac")?;
    let mut cookie = mp4::find_box(&mut input, track.description, b"alac")?;
    if cookie.is_none() {
        cookie = mp4::find_path(&mut input, track.description, &[b"wave", b"alac"])?;
    }
    let cookie = match cookie {
        Some(cookie) if cookie.end - cookie.start >= 28 => mp4::at(&mut input, cookie.start)?,
        _ => None,
    };
    let config = Config::read(&cookie.ok_or(Error::Corrupt(c"no ALAC configuration"))?)?;
    track.count_at(config.rate)?;
    if track.packets.longest() > config.packet_frames {
        return Err(Error::Corrupt(c"a packet longer than ALAC's"));
    }
    let frames = track.packets.frames();
    let alac = Alac {
        input,
        packets: track.packets,
        decoder: Decoder::new(config),
        info: StreamInfo {
            sample_rate: config.rate,
            channels: config.channels,
            bits_per_sample: config.bits,
            encoding: Encoding::Integer,
            frames: Some(frames),
            channel_mask: config.order().1,
            md5: None,
        },
        packet: 0,
        block: Vec::new(),
        from: 0,
        damage: Vec::new(),
        damaged_to: None,
    };
    match track.edit {
        Some(edit)
            if edit.start < frames
                && (edit.start > 0
                    || edit.frames > 0 && edit.frames.saturating_add(edit.step) < frames) =>
        {
            Ok(Box::new(Trimmed::new(
                alac,
                edit.start,
                (edit.frames > 0).then_some(edit.frames),
            )?))
        }
        _ => Ok(Box::new(alac)),
    }
}

impl Alac {
    fn decode(&mut self, packet: u32, out: &mut [i32]) -> Result<usize> {
        match self.decode_packet(packet, out) {
            Err(error @ Error::Corrupt(_)) if error != ENDS_EARLY => {
                let frames = self.packets.frames_of(packet) as usize;
                out.get_mut(..frames * self.info.channels as usize)
                    .ok_or(error)?
                    .fill(0);
                let first = self.packets.first_of(packet);
                if self.damaged_to != Some(first) {
                    if let Err(at) = self.damage.binary_search(&first) {
                        self.damage.insert(at, first);
                    }
                }
                self.damaged_to = Some(first + frames as u64);
                Ok(frames)
            }
            read => read,
        }
    }

    fn decode_packet(&mut self, packet: u32, out: &mut [i32]) -> Result<usize> {
        let config = &self.decoder.config;
        let (offset, size) = self.packets.find(packet);
        let most = config.packet_frames * config.channels * 4 + 1024;
        if size > most {
            return Err(DAMAGED);
        }
        let size = size as usize;
        self.input.seek(offset);
        let bytes = self.input.peek(size)?;
        let bytes = bytes.get(..size).ok_or(ENDS_EARLY)?;
        let frames = self.decoder.packet(bytes, out)?;
        let wanted = self.packets.frames_of(packet) as usize;
        if frames < wanted {
            return Err(Error::Corrupt(c"a packet shorter than told"));
        }
        Ok(wanted)
    }
}

impl Stream for Alac {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize> {
        let channels = self.info.channels as usize;
        let whole = self.decoder.config.packet_frames as usize * channels;
        let room = out.len() / channels * channels;
        let mut done = 0;
        while done < room {
            if self.from < self.block.len() {
                let count = (self.block.len() - self.from).min(room - done);
                out[done..done + count].copy_from_slice(&self.block[self.from..self.from + count]);
                self.from += count;
                done += count;
                continue;
            }
            if self.packet == self.packets.count() {
                break;
            }
            let direct = room - done >= whole;
            let read = if direct {
                self.decode(self.packet, &mut out[done..])
            } else {
                let mut block = std::mem::take(&mut self.block);
                block.resize(whole, 0);
                let read = self.decode(self.packet, &mut block);
                block.truncate(*read.as_ref().unwrap_or(&0) * channels);
                self.block = block;
                self.from = 0;
                read
            };
            match read {
                Ok(frames) => {
                    self.packet += 1;
                    done += if direct { frames * channels } else { 0 };
                }
                Err(_) if done > 0 => break,
                Err(error) => return Err(error),
            }
        }
        Ok(done / channels)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        if frame >= self.info.frames.unwrap_or(0) {
            return Err(Error::PastEnd);
        }
        let channels = self.info.channels as usize;
        let (packet, first) = self.packets.packet_of(frame);
        let mut block = std::mem::take(&mut self.block);
        block.resize(self.decoder.config.packet_frames as usize * channels, 0);
        self.from = 0;
        self.packet = packet;
        let frames = self.decode(packet, &mut block)?;
        block.truncate(frames * channels);
        self.block = block;
        self.packet = packet + 1;
        self.from = (frame - first) as usize * channels;
        Ok(())
    }

    fn damage(&self) -> Vec<u64> {
        self.damage.clone()
    }
}

#[cold]
fn last_word(bytes: &[u8], from: usize) -> u64 {
    let rest = bytes.get(from..).unwrap_or(&[]);
    let mut word = [0; 8];
    word[..rest.len()].copy_from_slice(rest);
    u64::from_be_bytes(word)
}

#[derive(Clone)]
struct Bits<'a> {
    bytes: &'a [u8],
    at: usize,
}

impl Bits<'_> {
    #[inline(always)]
    fn word(&self) -> u64 {
        let word = match self.bytes.get(self.at / 8..).and_then(<[u8]>::first_chunk) {
            Some(word) => u64::from_be_bytes(*word),
            None => last_word(self.bytes, self.at / 8),
        };
        word << (self.at % 8)
    }

    #[inline(always)]
    fn take(&mut self, bits: u32) -> u32 {
        let value = (self.word() >> (64 - bits)) as u32;
        self.at += bits as usize;
        value
    }

    #[inline(always)]
    fn take_signed(&mut self, bits: u32) -> i32 {
        let value = (self.word() as i64 >> (64 - bits)) as i32;
        self.at += bits as usize;
        value
    }

    fn ran_out(&self) -> bool {
        self.at > self.bytes.len() * 8
    }
}

struct Element {
    frames: usize,
    low: u32,
    plain: bool,
}

struct Predictor {
    mode: u32,
    shift: u32,
    history: u32,
    order: usize,
    coefficients: [i16; 32],
}

struct Decoder {
    config: Config,
    first: Vec<i32>,
    second: Vec<i32>,
}

impl Decoder {
    fn new(config: Config) -> Self {
        let frames = config.packet_frames as usize;
        Self {
            config,
            first: vec![0; frames],
            second: vec![0; if config.channels > 1 { frames } else { 0 }],
        }
    }

    fn packet(&mut self, bytes: &[u8], out: &mut [i32]) -> Result<usize> {
        let mut bits = Bits { bytes, at: 0 };
        let channels = self.config.channels as usize;
        let order = self.config.order().0;
        let mut channel = 0;
        let mut frames = None;
        loop {
            if bits.ran_out() {
                return Err(DAMAGED);
            }
            let element = bits.take(3);
            match element {
                0 | 1 | 3 => {
                    let pair = element == 1;
                    let count = 1 + usize::from(pair);
                    let Some(places) = order.get(channel..channel + count) else {
                        return Err(DAMAGED);
                    };
                    let element = self.element(&mut bits)?;
                    if frames.is_some_and(|frames| frames != element.frames) {
                        return Err(DAMAGED);
                    }
                    if pair {
                        let places = (places[0], places[1]);
                        self.pair(&mut bits, &element, places, channels, out)?;
                    } else {
                        self.single(&mut bits, &element, places[0], channels, out)?;
                    }
                    frames = Some(element.frames);
                    channel += count;
                }
                4 => {
                    bits.take(4);
                    let aligned = bits.take(1) == 1;
                    let mut count = bits.take(8);
                    if count == 255 {
                        count += bits.take(8);
                    }
                    if aligned {
                        bits.at = bits.at.next_multiple_of(8);
                    }
                    bits.at += count as usize * 8;
                }
                6 => {
                    let mut count = bits.take(4);
                    if count == 15 {
                        count = 14 + bits.take(8);
                    }
                    bits.at += count as usize * 8;
                }
                7 => break,
                _ => return Err(DAMAGED),
            }
        }
        match frames {
            Some(frames) if channel == channels => Ok(frames),
            _ => Err(DAMAGED),
        }
    }

    fn element(&self, bits: &mut Bits) -> Result<Element> {
        bits.take(4);
        if bits.take(12) != 0 {
            return Err(DAMAGED);
        }
        let partial = bits.take(1) == 1;
        let low = bits.take(2) * 8;
        let plain = bits.take(1) == 1;
        let frames = if partial {
            bits.take(32)
        } else {
            self.config.packet_frames
        };
        if low >= self.config.bits || low == 24 || frames > self.config.packet_frames {
            return Err(DAMAGED);
        }
        Ok(Element {
            frames: frames as usize,
            low: if plain { 0 } else { low },
            plain,
        })
    }

    fn single(
        &mut self,
        bits: &mut Bits,
        element: &Element,
        place: usize,
        channels: usize,
        out: &mut [i32],
    ) -> Result<()> {
        let depth = self.config.bits;
        let samples = &mut self.first[..element.frames];
        let mut low = None;
        if element.plain {
            samples.fill_with(|| bits.take_signed(depth));
        } else {
            bits.take(16);
            let mut predictor = Predictor::read(bits);
            low = Some(bits.clone());
            bits.at += element.low as usize * element.frames;
            predictor.decode(bits, &self.config, depth - element.low, samples)?;
        }
        if bits.ran_out() {
            return Err(DAMAGED);
        }
        let out = out[place..].iter_mut().step_by(channels).zip(samples);
        match low {
            Some(mut low) if element.low > 0 => {
                for (out, &mut sample) in out {
                    let sample = sample << element.low | low.take(element.low) as i32;
                    *out = signed(sample, depth);
                }
            }
            _ => out.for_each(|(out, &mut sample)| *out = signed(sample, depth)),
        }
        Ok(())
    }

    fn pair(
        &mut self,
        bits: &mut Bits,
        element: &Element,
        places: (usize, usize),
        channels: usize,
        out: &mut [i32],
    ) -> Result<()> {
        let depth = self.config.bits;
        let first = &mut self.first[..element.frames];
        let second = &mut self.second[..element.frames];
        let (mut shift, mut weight) = (0, 0);
        let mut low = None;
        if element.plain {
            for (first, second) in first.iter_mut().zip(second.iter_mut()) {
                *first = bits.take_signed(depth);
                *second = bits.take_signed(depth);
            }
        } else {
            shift = bits.take(8);
            weight = bits.take_signed(8);
            let mut predictors = [Predictor::read(bits), Predictor::read(bits)];
            low = Some(bits.clone());
            bits.at += 2 * element.low as usize * element.frames;
            let width = depth - element.low + 1;
            predictors[0].decode(bits, &self.config, width, first)?;
            predictors[1].decode(bits, &self.config, width, second)?;
        }
        if bits.ran_out() || shift > 31 {
            return Err(DAMAGED);
        }
        let mixed = first.iter().zip(&*second).map(|(&first, &second)| {
            if weight == 0 {
                return (first, second);
            }
            let left = first
                .wrapping_add(second)
                .wrapping_sub(weight.wrapping_mul(second) >> shift);
            (left, left.wrapping_sub(second))
        });
        let low = low.filter(|_| element.low > 0);
        let mut low = low.map(|low| (low, element.low));
        let pairs = mixed.map(|(mut left, mut right)| {
            if let Some((bits, low)) = &mut low {
                left = left << *low | bits.take(*low) as i32;
                right = right << *low | bits.take(*low) as i32;
            }
            (signed(left, depth), signed(right, depth))
        });
        if channels == 2 {
            for (out, (left, right)) in out.as_chunks_mut().0.iter_mut().zip(pairs) {
                *out = [left, right];
            }
        } else {
            for (frame, (left, right)) in out.chunks_exact_mut(channels).zip(pairs) {
                frame[places.0] = left;
                frame[places.1] = right;
            }
        }
        Ok(())
    }
}

#[inline(always)]
fn signed(value: i32, bits: u32) -> i32 {
    value << (32 - bits) >> (32 - bits)
}

impl Predictor {
    fn read(bits: &mut Bits) -> Self {
        let mode = bits.take(4);
        let shift = bits.take(4);
        let history = bits.take(3);
        let order = bits.take(5) as usize;
        let mut coefficients = [0; 32];
        coefficients[..order].fill_with(|| bits.take_signed(16) as i16);
        coefficients[..order].reverse();
        Self {
            mode,
            shift,
            history,
            order,
            coefficients,
        }
    }

    fn decode(
        &mut self,
        bits: &mut Bits,
        config: &Config,
        width: u32,
        samples: &mut [i32],
    ) -> Result<()> {
        let history = config.history * self.history / 4;
        let count = samples.len();
        let slots = samples.iter_mut();
        match (self.mode, self.order) {
            (0, 4) => {
                let steps = Steps::<4>::new(&self.coefficients, self.shift, width);
                return residual(bits, config, history, width, count, (steps, slots));
            }
            (0, 8) => {
                let steps = Steps::<8>::new(&self.coefficients, self.shift, width);
                return residual(bits, config, history, width, count, (steps, slots));
            }
            _ => residual(bits, config, history, width, count, ((), slots))?,
        }
        if self.mode != 0 {
            sum_up(width, samples);
        }
        match self.order {
            0 => {}
            31 => sum_up(width, samples),
            order => predict(&mut self.coefficients[..order], self.shift, width, samples),
        }
        Ok(())
    }
}

struct Window<'a> {
    bytes: &'a [u8],
    next: usize,
    word: u64,
    valid: u32,
}

impl<'a> Window<'a> {
    fn new(bits: &Bits<'a>) -> Self {
        let mut window = Self {
            bytes: bits.bytes,
            next: bits.at / 8,
            word: 0,
            valid: 0,
        };
        window.fill();
        window.pass((bits.at % 8) as u32);
        window
    }

    fn at(&self) -> usize {
        self.next * 8 - self.valid as usize
    }

    #[inline(always)]
    fn fill(&mut self) {
        let word = match self.bytes.get(self.next..).and_then(<[u8]>::first_chunk) {
            Some(word) => u64::from_be_bytes(*word),
            None => last_word(self.bytes, self.next),
        };
        self.word |= word >> self.valid;
        self.next += ((63 - self.valid) / 8) as usize;
        self.valid |= 56;
    }

    #[inline(always)]
    fn pass(&mut self, bits: u32) {
        self.word <<= bits;
        self.valid -= bits;
        self.fill();
    }

    #[inline(always)]
    fn golomb(&mut self, low: u32, one: u32, plain: u32) -> u32 {
        const LONGEST: u32 = 9;
        let word = self.word;
        let ones = (!word).leading_zeros();
        if ones >= LONGEST {
            self.pass(LONGEST + plain);
            return (word << LONGEST >> (64 - plain)) as u32;
        }
        let rest = (word << (ones + 1) >> (64 - low)) as u32;
        let more = rest >= 2;
        self.pass(ones + low + u32::from(more));
        ones * one + if more { rest - 1 } else { 0 }
    }
}

fn residual(
    bits: &mut Bits,
    config: &Config,
    history: u32,
    width: u32,
    count: usize,
    mut to: (impl Step, std::slice::IterMut<i32>),
) -> Result<()> {
    let mut put = |missed: i32| {
        if let Some(slot) = to.1.next() {
            *slot = to.0.next(missed);
        }
    };
    const ONE: u32 = 9;
    let mut window = Window::new(bits);
    let mut mean = config.first_mean;
    let mut after_zeros = 0;
    let mut at = 0;
    while at < count {
        let low = (31 - ((mean >> ONE) + 3).leading_zeros()).min(config.most_low_bits);
        let code = window.golomb(low, (1 << low) - 1, width);
        let value = code + after_zeros;
        put((value >> 1) as i32 ^ -((value & 1) as i32));
        at += 1;
        after_zeros = 0;
        mean = if code > 0xFFFF {
            0xFFFF
        } else {
            (history * value)
                .wrapping_add(mean)
                .wrapping_sub(history.wrapping_mul(mean) >> ONE)
        };
        if mean < 128 && at < count {
            let low = mean.leading_zeros() - 24 + ((mean + 16) >> 6);
            let zeros = window.golomb(
                low,
                ((1 << low) - 1) & ((1 << config.most_low_bits) - 1),
                16,
            );
            if zeros as usize > count - at {
                return Err(DAMAGED);
            }
            (0..zeros).for_each(|_| put(0));
            at += zeros as usize;
            after_zeros = u32::from(zeros < 0xFFFF);
            mean = 0;
        }
    }
    bits.at = window.at();
    Ok(())
}

trait Step {
    fn next(&mut self, missed: i32) -> i32;
}

impl Step for () {
    #[inline(always)]
    fn next(&mut self, missed: i32) -> i32 {
        missed
    }
}

struct Steps<const ORDER: usize> {
    coefficients: [i32; ORDER],
    base: i32,
    before: [i32; ORDER],
    plain: usize,
    shift: u32,
    width: u32,
}

impl<const ORDER: usize> Steps<ORDER> {
    fn new(coefficients: &[i16], shift: u32, width: u32) -> Self {
        Self {
            coefficients: std::array::from_fn(|at| coefficients[at].into()),
            base: 0,
            before: [0; ORDER],
            plain: ORDER + 1,
            shift,
            width,
        }
    }
}

impl<const ORDER: usize> Step for Steps<ORDER> {
    #[inline(always)]
    fn next(&mut self, missed: i32) -> i32 {
        let (base, before, shift) = (self.base, self.before, self.shift);
        let value = if self.plain > 0 {
            self.plain -= 1;
            before[ORDER - 1].wrapping_add(missed)
        } else {
            let away: [i32; ORDER] = std::array::from_fn(|at| base.wrapping_sub(before[at]));
            let sum = (0..ORDER).fold(0i32, |sum, at| {
                sum.wrapping_sub(self.coefficients[at].wrapping_mul(away[at]))
            });
            let below = missed >> 31;
            let negated = |value: i32| (value ^ below).wrapping_sub(below);
            let mut left = negated(missed);
            let mut going = -i32::from(left > 0);
            for at in 0..ORDER {
                let step = negated(away[at].signum());
                self.coefficients[at] = i32::from((self.coefficients[at] - (step & going)) as i16);
                let part = negated(step.wrapping_mul(away[at]) >> shift);
                left = left.wrapping_sub(part.wrapping_mul(at as i32 + 1));
                going &= -i32::from(left > 0);
            }
            let half = 1 << shift >> 1;
            let predicted = base.wrapping_add(sum.wrapping_add(half) >> shift);
            missed.wrapping_add(predicted)
        };
        let value = signed(value, self.width);
        self.base = before[0];
        self.before = std::array::from_fn(|at| {
            if at + 1 < ORDER {
                before[at + 1]
            } else {
                value
            }
        });
        value
    }
}

fn sum_up(width: u32, samples: &mut [i32]) {
    let mut last = 0;
    for sample in samples {
        last = signed(last + *sample, width);
        *sample = last;
    }
}

fn predict(coefficients: &mut [i16], shift: u32, width: u32, samples: &mut [i32]) {
    let order = coefficients.len();
    let start = samples.len().min(order + 1);
    sum_up(width, &mut samples[..start]);
    let half = 1 << shift >> 1;
    for end in start..samples.len() {
        let (before, rest) = samples[end - order - 1..].split_at_mut(order + 1);
        let (base, before) = (before[0], &before[1..]);
        let missed = rest[0];
        let mut sum = 0i32;
        for (&coefficient, &sample) in coefficients.iter().zip(before) {
            let part = i32::from(coefficient).wrapping_mul(sample.wrapping_sub(base));
            sum = sum.wrapping_add(part);
        }
        let predicted = base.wrapping_add(sum.wrapping_add(half) >> shift);
        rest[0] = signed(missed.wrapping_add(predicted), width);

        let sign = missed.signum();
        let mut left = missed.wrapping_abs();
        for (index, (coefficient, &sample)) in coefficients.iter_mut().zip(before).enumerate() {
            if left <= 0 {
                break;
            }
            let away = base.wrapping_sub(sample);
            let step = sign * away.signum();
            *coefficient = coefficient.wrapping_sub(step as i16);
            let part = (sign * away.signum()).wrapping_mul(away) >> shift;
            left = left.wrapping_sub(sign.wrapping_mul(part).wrapping_mul(index as i32 + 1));
        }
    }
}

#[cfg(test)]
mod tests;
