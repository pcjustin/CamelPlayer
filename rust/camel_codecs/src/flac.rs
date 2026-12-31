// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

mod bits;
mod predict;

use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo};
use bits::Bits;
use predict::{Fixed, Linear, Predict, HISTORY};

const ENDS_EARLY: Error = Error::Corrupt(c"the file ends early");
const LONGEST_HEADER: usize = 16;
const LONGEST_FRAME: usize = 1 << 24;
const RESYNC: u64 = 16 << 20;
const LONGEST_SILENCE: u64 = 1 << 24;
const LONGEST_TABLE: usize = 64 * 1024;
const NEAR: u64 = 32 * 1024;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Stereo {
    Independent,
    LeftSide,
    SideRight,
    MidSide,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
struct Header {
    variable: bool,
    number: u64,
    block: usize,
    channels: usize,
    stereo: Stereo,
    bits: u32,
    length: usize,
}

impl Header {
    fn parse(bytes: &[u8]) -> Option<Self> {
        let fixed: &[u8; 4] = bytes.first_chunk()?;
        if fixed[0] != 0xFF || fixed[1] & 0xFE != 0xF8 || fixed[3] & 1 != 0 {
            return None;
        }
        let (number, mut at) = coded_number(&bytes[4..])?;
        at += 4;
        let mut more = |count: usize| {
            let extra = bytes.get(at..at + count)?;
            at += count;
            Some(
                extra
                    .iter()
                    .fold(0, |value, &byte| value << 8 | byte as usize),
            )
        };
        let block = match fixed[2] >> 4 {
            0 => return None,
            1 => 192,
            code @ 2..=5 => 144 << code,
            6 => more(1)? + 1,
            7 => more(2)? + 1,
            code => 1 << code,
        };
        match fixed[2] & 15 {
            12 => drop(more(1)?),
            13 | 14 => drop(more(2)?),
            15 => return None,
            _ => {}
        }
        let (channels, stereo) = match fixed[3] >> 4 {
            code @ 0..=7 => (code as usize + 1, Stereo::Independent),
            8 => (2, Stereo::LeftSide),
            9 => (2, Stereo::SideRight),
            10 => (2, Stereo::MidSide),
            _ => return None,
        };
        let bits = match (fixed[3] >> 1) & 7 {
            3 => return None,
            code => [0, 8, 12, 0, 16, 20, 24, 32][code as usize],
        };
        if block > 65535 || crc8(&bytes[..at]) != *bytes.get(at)? {
            return None;
        }
        Some(Self {
            variable: fixed[1] & 1 != 0,
            number,
            block,
            channels,
            stereo,
            bits,
            length: at + 1,
        })
    }
}

fn coded_number(bytes: &[u8]) -> Option<(u64, usize)> {
    let first = *bytes.first()?;
    let length = match first.leading_ones() {
        0 => return Some((u64::from(first), 1)),
        1 | 8 => return None,
        ones => ones as usize,
    };
    let start = u64::from(first & (0x7F >> length));
    let number = bytes
        .get(1..length)?
        .iter()
        .try_fold(start, |number, &byte| {
            (byte & 0xC0 == 0x80).then_some(number << 6 | u64::from(byte & 0x3F))
        })?;
    Some((number, length))
}

const fn crc8(bytes: &[u8]) -> u8 {
    let mut crc = 0;
    let mut at = 0;
    while at < bytes.len() {
        crc ^= bytes[at];
        let mut bit = 0;
        while bit < 8 {
            crc = crc << 1 ^ if crc & 0x80 != 0 { 0x07 } else { 0 };
            bit += 1;
        }
        at += 1;
    }
    crc
}

static CRC16: [[u16; 256]; 16] = {
    let mut table = [[0; 256]; 16];
    let mut byte = 0;
    while byte < 256 {
        let mut crc = (byte as u16) << 8;
        let mut bit = 0;
        while bit < 8 {
            crc = crc << 1 ^ if crc & 0x8000 != 0 { 0x8005 } else { 0 };
            bit += 1;
        }
        table[0][byte] = crc;
        byte += 1;
    }
    let mut zeros = 1;
    while zeros < 16 {
        let mut byte = 0;
        while byte < 256 {
            let crc = table[zeros - 1][byte];
            table[zeros][byte] = crc << 8 ^ table[0][(crc >> 8) as usize];
            byte += 1;
        }
        zeros += 1;
    }
    table
};

fn crc16(bytes: &[u8]) -> u16 {
    const KEYS: [u64; 2] = camel_simd::fold_keys(0x8005);
    match camel_simd::folded(bytes, KEYS) {
        Some((head, rest)) => crc16_by_tables(crc16_by_tables(0, &head), rest),
        None => crc16_by_tables(0, bytes),
    }
}

fn crc16_by_tables(crc: u16, bytes: &[u8]) -> u16 {
    let (words, rest) = bytes.as_chunks::<16>();
    let crc = words.iter().fold(crc, |crc, word| {
        let [high, low] = crc.to_be_bytes();
        let mut word = *word;
        word[0] ^= high;
        word[1] ^= low;
        word.iter()
            .zip(CRC16.iter().rev())
            .fold(0, |crc, (&byte, table)| crc ^ table[byte as usize])
    });
    rest.iter().fold(crc, |crc, &byte| {
        crc << 8 ^ CRC16[0][((crc >> 8) as u8 ^ byte) as usize]
    })
}

struct Block {
    samples: Vec<i32>,
    stride: usize,
    stereo: Stereo,
    length: usize,
    played: usize,
}

impl Block {
    fn decode(&mut self, bytes: &[u8], header: &Header, bits_per_sample: u32) -> Result<usize> {
        self.length = 0;
        self.played = 0;
        self.stride = HISTORY + header.block;
        let needed = self.stride * header.channels;
        if self.samples.len() < needed {
            self.samples.resize(needed, 0);
        }
        let mut bits = Bits::new(&bytes[header.length..]);
        for (channel, samples) in self
            .samples
            .chunks_exact_mut(self.stride)
            .take(header.channels)
            .enumerate()
        {
            let side = matches!(
                (header.stereo, channel),
                (Stereo::LeftSide | Stereo::MidSide, 1) | (Stereo::SideRight, 0)
            );
            let depth = bits_per_sample + u32::from(side);
            if let Err(error) = subframe(&mut bits, depth, samples) {
                return Err(if bits.ran_out() { ENDS_EARLY } else { error });
            }
        }
        let length = header.length + bits.bytes_taken() + 2;
        let frame = bytes.get(..length).ok_or(ENDS_EARLY)?;
        if crc16(frame) != 0 && !cfg!(fuzzing) {
            return Err(Error::Corrupt(c"a frame's checksum is wrong"));
        }
        self.stereo = header.stereo;
        self.length = header.block;
        Ok(length)
    }

    fn give(&mut self, out: &mut [i32], channels: usize) -> usize {
        let frames = (self.length - self.played).min(out.len() / channels);
        let from = HISTORY + self.played;
        self.played += frames;
        let out = &mut out[..frames * channels];
        let channel = |index: usize| &self.samples[index * self.stride + from..][..frames];
        if channels != 2 {
            for index in 0..channels {
                for (out, &sample) in out[index..]
                    .iter_mut()
                    .step_by(channels)
                    .zip(channel(index))
                {
                    *out = sample;
                }
            }
            return frames;
        }
        let pairs = out.as_chunks_mut::<2>().0.iter_mut();
        let both = pairs.zip(channel(0).iter().zip(channel(1)));
        match self.stereo {
            Stereo::Independent => both.for_each(|(out, (&left, &right))| *out = [left, right]),
            Stereo::LeftSide => {
                both.for_each(|(out, (&left, &side))| *out = [left, left.wrapping_sub(side)])
            }
            Stereo::SideRight => {
                both.for_each(|(out, (&side, &right))| *out = [right.wrapping_add(side), right])
            }
            Stereo::MidSide => both.for_each(|(out, (&mid, &side))| {
                let mid = mid << 1 | side & 1;
                *out = [mid.wrapping_add(side) >> 1, mid.wrapping_sub(side) >> 1];
            }),
        }
        frames
    }
}

fn subframe(bits: &mut Bits, depth: u32, samples: &mut [i32]) -> Result<()> {
    if bits.take(1)? != 0 {
        return Err(Error::Corrupt(c"a subframe's header is wrong"));
    }
    let kind = bits.take(6)?;
    let wasted = match bits.take(1)? {
        0 => 0,
        _ => bits.unary()? + 1,
    };
    let depth = match depth.checked_sub(wasted) {
        Some(depth) if depth > 0 => depth,
        _ => return Err(Error::Corrupt(c"a subframe has no bits left")),
    };
    match kind {
        0 => {
            let value = bits.take_signed(depth)?;
            samples[HISTORY..].fill(value);
        }
        1 => bits.take_all_signed(depth, &mut samples[HISTORY..])?,
        8..=12 => {
            let order = kind as usize - 8;
            warm_up(bits, depth, order, samples)?;
            residual(bits, order, samples, &Fixed(order))?;
        }
        32..=63 => {
            let order = kind as usize - 31;
            warm_up(bits, depth, order, samples)?;
            let precision = bits.take(4)? + 1;
            let shift = bits.take_signed(5)?;
            if precision == 16 || shift < 0 {
                return Err(Error::Corrupt(c"a predictor's form is invalid"));
            }
            let mut coefficients = [0; HISTORY];
            bits.take_all_signed(precision, &mut coefficients[..order])?;
            let linear = Linear::new(&coefficients[..order], shift as u32, depth);
            residual(bits, order, samples, &linear)?;
        }
        _ => return Err(Error::Corrupt(c"a subframe's type is reserved")),
    }
    if wasted > 0 {
        samples[HISTORY..]
            .iter_mut()
            .for_each(|sample| *sample <<= wasted);
    }
    Ok(())
}

fn warm_up(bits: &mut Bits, depth: u32, order: usize, samples: &mut [i32]) -> Result<()> {
    match samples[HISTORY..].get_mut(..order) {
        Some(first) => bits.take_all_signed(depth, first),
        None => Err(Error::Corrupt(c"a frame is shorter than its predictor")),
    }
}

fn residual(
    bits: &mut Bits,
    order: usize,
    samples: &mut [i32],
    predict: &impl Predict,
) -> Result<()> {
    let width = match bits.take(2)? {
        0 => 4,
        1 => 5,
        _ => return Err(Error::Corrupt(c"a residual's coding is reserved")),
    };
    let partitions = 1 << bits.take(4)?;
    let block = samples.len() - HISTORY;
    let length = block / partitions;
    if !block.is_multiple_of(partitions) || length < order {
        return Err(Error::Corrupt(c"a residual's partitions are invalid"));
    }
    let escape = (1 << width) - 1;
    for index in 0..partitions {
        let start = HISTORY + index * length;
        let from = start + if index == 0 { order } else { 0 };
        let part = &mut samples[..start + length];
        let parameter = bits.take(width)?;
        let plain = if parameter == escape {
            Some(bits.take(5)?)
        } else {
            None
        };
        match (plain, 56 / (parameter + 3)) {
            (Some(0), _) => predict.run(part, from, |group| {
                group.fill(0);
                Ok(())
            })?,
            (Some(depth), _) => {
                predict.run(part, from, |group| bits.take_all_signed(depth, group))?;
            }
            (None, 0..=3) => rice::<2>(bits, parameter, part, from, predict)?,
            (None, 4..=7) => rice::<4>(bits, parameter, part, from, predict)?,
            (None, _) => rice::<8>(bits, parameter, part, from, predict)?,
        }
    }
    Ok(())
}

#[inline(always)]
fn rice<const N: usize>(
    bits: &mut Bits,
    parameter: u32,
    part: &mut [i32],
    from: usize,
    predict: &impl Predict,
) -> Result<()> {
    let mut reader = *bits;
    let done = predict.run(
        part,
        from,
        #[inline(always)]
        |group| reader.rice_group::<N>(parameter, group),
    );
    *bits = reader;
    done
}

#[derive(Clone, Copy, Debug)]
struct Place {
    sample: u64,
    offset: u64,
}

enum Found {
    Holding(Place),
    Before(Place),
    Nothing,
}

#[derive(Clone, Copy)]
struct Shape {
    channels: usize,
    bits: u32,
    variable: Option<bool>,
}

impl Shape {
    fn fits(&self, header: &Header) -> bool {
        self.plays(header)
            && self
                .variable
                .is_none_or(|variable| header.variable == variable)
    }

    fn plays(&self, header: &Header) -> bool {
        header.channels == self.channels && (header.bits == 0 || header.bits == self.bits)
    }
}

pub struct Flac {
    input: Input,
    info: StreamInfo,
    shape: Shape,
    fixed_block: u64,
    base: u64,
    largest: usize,
    first_frame: u64,
    table: Vec<Place>,
    block: Block,
    next: u64,
    skip: usize,
    damage: Vec<u64>,
    damaged_to: Option<u64>,
}

impl Flac {
    pub fn open(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        input.skip_id3_tags()?;
        let mut mark = [0; 4];
        input.read_exact(&mut mark)?;
        if mark != *b"fLaC" {
            return Err(Error::Corrupt(c"no FLAC stream"));
        }
        let mut stream = None;
        let mut points = Vec::new();
        loop {
            let mut head = [0; 4];
            input.read_exact(&mut head)?;
            let [kind, a, b, c] = head;
            let length = u32::from_be_bytes([0, a, b, c]);
            let next = input.position() + u64::from(length);
            match kind & 0x7F {
                0 if stream.is_none() && length >= 34 => {
                    let mut body = [0; 34];
                    input.read_exact(&mut body)?;
                    stream = Some(stream_info(&body)?);
                }
                3 if length as usize <= LONGEST_TABLE => {
                    points = vec![0; length as usize];
                    input.read_exact(&mut points)?;
                }
                _ => {}
            }
            input.seek(next);
            if kind & 0x80 != 0 {
                break;
            }
        }
        let (info, blocks, largest) = stream.ok_or(Error::Corrupt(c"no STREAMINFO"))?;
        let mut flac = Self {
            shape: Shape {
                channels: info.channels as usize,
                bits: info.bits_per_sample,
                variable: None,
            },
            fixed_block: blocks[1],
            largest,
            base: 0,
            first_frame: input.position(),
            table: Vec::new(),
            block: Block {
                samples: Vec::new(),
                stride: 0,
                stereo: Stereo::Independent,
                length: 0,
                played: 0,
            },
            next: 0,
            skip: 0,
            damage: Vec::new(),
            damaged_to: None,
            input,
            info,
        };
        let sound = flac.first_frame;
        match flac.next_header(None)? {
            Some(first) => {
                flac.shape.variable = Some(first.variable);
                if blocks[0] != blocks[1] {
                    flac.fixed_block = first.block as u64;
                }
                flac.first_frame = flac.input.position();
                let start = flac.start(&first);
                if flac.first_frame == sound || flac.info.frames.is_none_or(|all| start >= all) {
                    flac.base = start;
                }
                flac.table = table(&points, flac.first_frame, flac.input.size());
            }
            None if flac.info.frames.is_some() => return Err(ENDS_EARLY),
            None => {}
        }
        Ok(flac)
    }

    fn start(&self, header: &Header) -> u64 {
        let sample = match header.variable {
            true => header.number,
            false => header.number * self.fixed_block,
        };
        sample.saturating_sub(self.base)
    }

    fn next_header(&mut self, wanted: Option<u64>) -> Result<Option<Header>> {
        let furthest = match (wanted, self.info.frames) {
            (Some(wanted), None) => wanted.saturating_add(LONGEST_SILENCE),
            _ => u64::MAX,
        };
        if let Some(header) = Header::parse(self.input.peek(LONGEST_HEADER)?)
            .filter(|header| self.start(header) <= furthest)
        {
            return match self.shape.plays(&header) {
                true => Ok(Some(header)),
                false => Err(Error::Unsupported(c"the channels or the depth change")),
            };
        }
        let from = self.input.position();
        let end = self.input.size().min(from + RESYNC);
        let mut later = None;
        let mut last: Option<(u64, u64, Header)> = None;
        while let Some(header) = self.search(end)? {
            let start = self.start(&header);
            if wanted.is_none_or(|wanted| start == wanted) {
                return Ok(Some(header));
            }
            if wanted.is_some_and(|wanted| start > wanted) && start <= furthest {
                if let Some((at, before, frame)) = last {
                    if before + frame.block as u64 == start {
                        self.input.seek(at);
                        return Ok(Some(frame));
                    }
                }
                let at = self.input.position();
                last = Some((at, start, header));
                later = later.or(Some((at, header)));
            }
            self.input.consume(1);
        }
        if let Some((at, header)) = later {
            self.input.seek(at);
            return Ok(Some(header));
        }
        self.input.seek(from);
        Ok(None)
    }

    fn search(&mut self, end: u64) -> Result<Option<Header>> {
        let shape = self.shape;
        loop {
            let position = self.input.position();
            let left = self.input.size().saturating_sub(position);
            let bytes = self.input.peek(LONGEST_HEADER)?;
            let whole = if left > bytes.len() as u64 {
                LONGEST_HEADER - 1
            } else {
                0
            };
            let reach = (bytes.len() - whole) as u64;
            let reach = reach.min(end.saturating_sub(position)) as usize;
            if reach == 0 {
                return Ok(None);
            }
            let found = (0..reach).filter(|&at| bytes[at] == 0xFF).find_map(|at| {
                let header = Header::parse(&bytes[at..])?;
                shape.fits(&header).then_some((at, header))
            });
            if let Some((at, header)) = found {
                self.input.consume(at);
                return Ok(Some(header));
            }
            self.input.consume(reach);
        }
    }

    fn decode_next(&mut self) -> Result<bool> {
        let Some(header) = self.next_header(Some(self.next))? else {
            return Ok(false);
        };
        let start = self.start(&header);
        if start > self.next {
            let missing = (start - self.next).min(self.fixed_block.max(4096));
            self.silence(missing as usize);
            return Ok(true);
        }
        let depth = self.info.bits_per_sample as usize + 1;
        let plain = LONGEST_HEADER + header.channels * (header.block * depth / 8 + 128);
        let mut wanted = plain.min(self.largest);
        loop {
            let left = self.input.size() - self.input.position();
            let bytes = self.input.peek(wanted)?;
            match self.block.decode(bytes, &header, self.info.bits_per_sample) {
                Ok(length) => {
                    self.input.consume(length);
                    self.next += header.block as u64;
                    self.block.played = self.skip.min(header.block);
                    self.skip -= self.block.played;
                    return Ok(true);
                }
                Err(error)
                    if error == ENDS_EARLY
                        && left > bytes.len() as u64
                        && bytes.len() < LONGEST_FRAME =>
                {
                    wanted = bytes.len() * 2;
                }
                Err(error @ Error::Corrupt(_))
                    if left > bytes.len() as u64 || error != ENDS_EARLY =>
                {
                    self.input.consume(1);
                    self.silence(header.block);
                    return Ok(true);
                }
                Err(error) => {
                    if error == ENDS_EARLY && self.frame_follows(&header)? {
                        self.silence(header.block);
                        return Ok(true);
                    }
                    return Err(error);
                }
            }
        }
    }

    fn frame_follows(&mut self, header: &Header) -> Result<bool> {
        let at = self.input.position();
        let next = self.next + header.block as u64;
        self.input.consume(1);
        while let Some(found) = self.search(self.input.size())? {
            if self.start(&found) == next {
                self.input.seek(at + 1);
                return Ok(true);
            }
            self.input.consume(1);
        }
        self.input.seek(at);
        Ok(false)
    }

    fn silence(&mut self, frames: usize) {
        if self.damaged_to != Some(self.next) {
            if let Err(at) = self.damage.binary_search(&self.next) {
                self.damage.insert(at, self.next);
            }
        }
        let block = &mut self.block;
        block.stride = HISTORY + frames;
        block.samples.clear();
        block.samples.resize(block.stride * self.shape.channels, 0);
        block.stereo = Stereo::Independent;
        block.length = frames;
        block.played = self.skip.min(frames);
        self.skip -= block.played;
        self.next += frames as u64;
        self.damaged_to = Some(self.next);
    }

    fn position(&self) -> u64 {
        self.next + self.skip as u64 - (self.block.length - self.block.played) as u64
    }

    fn locate(&mut self, target: u64) -> Result<Place> {
        let start = Place {
            sample: 0,
            offset: self.first_frame,
        };
        let end = Place {
            sample: self.info.frames.unwrap_or(u64::MAX),
            offset: self.input.size(),
        };
        let after = self.table.partition_point(|point| point.sample <= target);
        if !self.table.is_empty() {
            let low = after.checked_sub(1).map_or(start, |at| self.table[at]);
            let high = self.table.get(after).copied().unwrap_or(end);
            if let Found::Holding(place) = self.between(low, high, target)? {
                return Ok(place);
            }
        }
        match self.between(start, end, target)? {
            Found::Holding(place) | Found::Before(place) => Ok(place),
            Found::Nothing => Err(Error::PastEnd),
        }
    }

    fn between(&mut self, mut low: Place, mut high: Place, target: u64) -> Result<Found> {
        let mut passed = false;
        for round in 0.. {
            let halve = high.sample == u64::MAX || round > 4 && round % 2 == 1;
            let span = high.offset.saturating_sub(low.offset);
            let share = match halve {
                true => span / 2,
                false => {
                    let samples = u128::from((high.sample - low.sample).max(1));
                    (u128::from(span) * u128::from(target - low.sample) / samples) as u64
                }
            };
            let near = if span > NEAR {
                share.saturating_sub(NEAR / 2)
            } else {
                0
            };
            let from = low.offset + near;
            let reach = from
                + if near > 0 {
                    NEAR - LONGEST_HEADER as u64
                } else {
                    2 << 20
                };
            let mut end = high.offset;
            let mut moved = false;
            self.input.seek(from);
            loop {
                let before = self.input.position();
                let Some(header) = self.search(end)? else {
                    if !moved {
                        high.offset = from;
                    }
                    break;
                };
                let sample = self.start(&header);
                let offset = self.input.position();
                self.input.consume(1);
                if sample < low.sample || sample > high.sample {
                    continue;
                }
                if sample > target {
                    passed = true;
                    high = Place {
                        sample,
                        offset: before,
                    };
                    break;
                }
                if target - sample < header.block as u64 {
                    return Ok(Found::Holding(Place { sample, offset }));
                }
                moved |= offset > low.offset;
                low = Place { sample, offset };
                end = high.offset.min(reach);
            }
            if high.offset <= low.offset || near == 0 && !moved {
                break;
            }
        }
        Ok(if passed {
            Found::Before(low)
        } else {
            Found::Nothing
        })
    }
}

fn stream_info(body: &[u8; 34]) -> Result<(StreamInfo, [u64; 2], usize)> {
    let number = |from: usize, to: usize| {
        body[from..to]
            .iter()
            .fold(0, |value, &byte| value << 8 | u64::from(byte))
    };
    let packed = number(10, 18);
    let mut md5 = [0; 16];
    md5.copy_from_slice(&body[18..]);
    let frames = packed & 0xF_FFFF_FFFF;
    let info = StreamInfo {
        sample_rate: (packed >> 44) as u32,
        channels: (packed >> 41 & 7) as u32 + 1,
        bits_per_sample: (packed >> 36 & 31) as u32 + 1,
        encoding: Encoding::Integer,
        frames: (frames > 0).then_some(frames),
        channel_mask: 0,
        md5: (md5 != [0; 16]).then_some(md5),
    };
    if info.sample_rate == 0 || info.bits_per_sample < 4 {
        return Err(Error::Corrupt(c"STREAMINFO is invalid"));
    }
    if info.bits_per_sample > 24 {
        return Err(Error::Unsupported(c"FLAC of more than 24 bits"));
    }
    let largest = match number(7, 10) as usize {
        0 => usize::MAX,
        known => known,
    };
    Ok((info, [number(0, 2), number(2, 4)], largest))
}

fn table(points: &[u8], first_frame: u64, size: u64) -> Vec<Place> {
    let mut places: Vec<Place> = Vec::with_capacity(points.len() / 18);
    for point in points.as_chunks::<18>().0 {
        let number = |from: usize| {
            point[from..from + 8]
                .iter()
                .fold(0, |value, &byte| value << 8 | u64::from(byte))
        };
        let (sample, Some(offset)) = (number(0), first_frame.checked_add(number(8))) else {
            continue;
        };
        let rises = places
            .last()
            .is_none_or(|last| sample > last.sample && offset > last.offset);
        if rises && sample != u64::MAX && offset < size {
            places.push(Place { sample, offset });
        }
    }
    places
}

impl Stream for Flac {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize> {
        let channels = self.shape.channels;
        let left = self
            .info
            .frames
            .map_or(u64::MAX, |all| all - self.position());
        let wanted = (out.len() / channels).min(usize::try_from(left).unwrap_or(usize::MAX));
        if wanted == 0 {
            return Ok(0);
        }
        let mut done = 0;
        while done < wanted {
            if self.block.played == self.block.length {
                match self.decode_next() {
                    Ok(true) => continue,
                    _ if done > 0 => break,
                    Ok(false) if self.info.frames.is_none() => return Ok(0),
                    Ok(false) => return Err(ENDS_EARLY),
                    Err(error) => return Err(error),
                }
            }
            done += self
                .block
                .give(&mut out[done * channels..wanted * channels], channels);
        }
        Ok(done)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        if self.info.frames.is_some_and(|all| frame >= all) {
            return Err(Error::PastEnd);
        }
        let begins = self.next - self.block.length as u64;
        if (begins..self.next).contains(&frame) {
            self.block.played = (frame - begins) as usize;
            self.skip = 0;
            return Ok(());
        }
        let place = self.locate(frame)?;
        self.input.seek(place.offset);
        self.block.length = 0;
        self.block.played = 0;
        self.next = place.sample;
        self.skip = (frame - place.sample) as usize;
        Ok(())
    }

    fn damage(&self) -> Vec<u64> {
        self.damage.clone()
    }
}

#[cfg(test)]
mod tests;
