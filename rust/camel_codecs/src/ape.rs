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

mod predict;
mod range;
#[cfg(test)]
mod tests;

use crate::pcm::number;
use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo};
use predict::{ExtraHigh, Filters, High, Insane, Normal, Predictor};
use range::{Model, Range, State};

const DAMAGED: Error = Error::Corrupt(c"a damaged APE frame");
const ENDS_EARLY: Error = Error::Corrupt(c"the file ends early");
const OLDEST: u16 = 3930;
const MOST_CHANNELS: u32 = 32;
const MOST_SAMPLES: u32 = 40_000_000;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Level {
    Fast,
    Normal,
    High,
    ExtraHigh,
    Insane,
}

#[derive(Debug, Clone)]
struct Header {
    version: u16,
    level: Level,
    bits: u32,
    channels: u32,
    rate: u32,
    frame_length: u32,
    last_length: u32,
    starts: Vec<u64>,
    end: u64,
}

impl Header {
    fn read(input: &mut Input) -> Result<Self> {
        input.skip_id3_tags()?;
        let start = input.position();
        let mut fields = [0; 32];
        input.read_exact(&mut fields)?;
        if fields.starts_with(b"MACF") {
            return Err(Error::Unsupported(c"APE with float samples"));
        }
        if !fields.starts_with(b"MAC ") {
            return Err(Error::Corrupt(c"not an APE file"));
        }
        let version = u16::from_le_bytes(number(&fields, 4));
        if version < OLDEST {
            return Err(Error::Unsupported(c"APE made before Monkey's Audio 3.93"));
        }
        let header = if version >= 3980 {
            Self::current(input, start, version)?
        } else {
            Self::old(input, start, &fields)?
        };
        header.checked()
    }

    fn current(input: &mut Input, start: u64, version: u16) -> Result<Self> {
        const FLOAT: u16 = 1 << 12;
        const DESCRIPTOR: u32 = 52;
        const HEADER: u32 = 24;
        let mut fields = [0; DESCRIPTOR as usize];
        input.seek(start);
        input.read_exact(&mut fields)?;
        let long = |at| u32::from_le_bytes(number(&fields, at));
        let header = start + u64::from(long(8).max(DESCRIPTOR));
        let table = header + u64::from(long(12).max(HEADER));
        let entries = long(16) / 4;
        let sound = u64::from(long(28)) << 32 | u64::from(long(24));

        let mut fields = [0; HEADER as usize];
        input.seek(header);
        input.read_exact(&mut fields)?;
        let short = |at| u16::from_le_bytes(number(&fields, at));
        let long = |at| u32::from_le_bytes(number(&fields, at));
        if short(2) & FLOAT != 0 {
            return Err(Error::Unsupported(c"APE with float samples"));
        }
        let starts = seek_table(input, start, table, entries, long(12))?;
        let end = starts[0].saturating_add(sound);
        Ok(Self {
            version,
            level: level(short(0))?,
            bits: short(16).into(),
            channels: short(18).into(),
            rate: long(20),
            frame_length: long(4),
            last_length: long(8),
            starts,
            end: if sound > 0 { end } else { u64::MAX },
        })
    }

    fn old(input: &mut Input, start: u64, fields: &[u8; 32]) -> Result<Self> {
        const BITS_8: u16 = 1;
        const PEAK: u16 = 1 << 2;
        const BITS_24: u16 = 1 << 3;
        const ENTRIES: u16 = 1 << 4;
        const NO_WAVE_HEADER: u16 = 1 << 5;
        let short = |at| u16::from_le_bytes(number(fields, at));
        let long = |at| u32::from_le_bytes(number(fields, at));
        let (version, flags, frames) = (short(4), short(8), long(24));
        let mut table = start + fields.len() as u64;
        if flags & PEAK != 0 {
            table += 4;
        }
        let mut entries = frames;
        if flags & ENTRIES != 0 {
            let mut count = [0; 4];
            input.seek(table);
            input.read_exact(&mut count)?;
            entries = u32::from_le_bytes(count);
            table += 4;
        }
        if flags & NO_WAVE_HEADER == 0 {
            table += u64::from(long(16));
        }
        Ok(Self {
            version,
            level: level(short(6))?,
            bits: match flags {
                _ if flags & BITS_8 != 0 => 8,
                _ if flags & BITS_24 != 0 => 24,
                _ => 16,
            },
            channels: short(10).into(),
            rate: long(12),
            frame_length: if version >= 3950 { 294_912 } else { 73_728 },
            last_length: long(28),
            starts: seek_table(input, start, table, entries, frames)?,
            end: input.size().saturating_sub(long(20).into()),
        })
    }

    fn checked(self) -> Result<Self> {
        if self.rate == 0 || self.channels == 0 {
            return Err(Error::Corrupt(c"no sample rate or no channels"));
        }
        if self.bits != 16 && self.bits != 24 {
            return Err(Error::Unsupported(
                c"APE of other than 16 or 24 bits a sample",
            ));
        }
        if self.channels > MOST_CHANNELS {
            return Err(Error::Unsupported(c"too many channels"));
        }
        let samples = self.frame_length.checked_mul(self.channels);
        if self.frame_length == 0
            || self.last_length > self.frame_length
            || samples.is_none_or(|samples| samples > MOST_SAMPLES)
        {
            return Err(Error::Corrupt(c"an impossible APE frame length"));
        }
        if self.version < 3950 && self.level == Level::Insane {
            return Err(Error::Corrupt(c"an unknown APE compression level"));
        }
        Ok(self)
    }

    fn total(&self) -> u64 {
        (self.starts.len() as u64 - 1) * u64::from(self.frame_length) + u64::from(self.last_length)
    }

    fn length(&self, frame: usize) -> usize {
        if frame + 1 == self.starts.len() {
            self.last_length as usize
        } else {
            self.frame_length as usize
        }
    }
}

fn level(number: u16) -> Result<Level> {
    Ok(match number {
        1000 => Level::Fast,
        2000 => Level::Normal,
        3000 => Level::High,
        4000 => Level::ExtraHigh,
        5000 => Level::Insane,
        _ => return Err(Error::Corrupt(c"an unknown APE compression level")),
    })
}

fn seek_table(
    input: &mut Input,
    start: u64,
    table: u64,
    entries: u32,
    frames: u32,
) -> Result<Vec<u64>> {
    if frames == 0 {
        return Err(Error::Corrupt(c"an APE file without frames"));
    }
    if entries < frames || u64::from(frames) > input.size() / 4 {
        return Err(Error::Corrupt(c"a damaged APE seek table"));
    }
    let mut bytes = vec![0; frames as usize * 4];
    input.seek(table);
    input.read_exact(&mut bytes)?;
    let wraps = input.size() > u64::from(u32::MAX);
    let mut above = start;
    let mut last = 0;
    Ok(bytes
        .as_chunks()
        .0
        .iter()
        .map(|&entry| {
            let entry = u32::from_le_bytes(entry);
            if wraps && entry < last {
                above += 1 << 32;
            }
            last = entry;
            above + u64::from(entry)
        })
        .collect())
}

enum Predictors {
    Fast(Vec<Predictor<()>>),
    Normal(Vec<Predictor<Normal>>),
    High(Vec<Predictor<High>>),
    ExtraHigh(Vec<Predictor<ExtraHigh>>),
    Insane(Vec<Predictor<Insane>>),
}

struct Decoder {
    old: bool,
    bits: u32,
    model: Model,
    states: Vec<State>,
    predictors: Predictors,
    wide: bool,
}

impl Decoder {
    fn new(header: &Header) -> Self {
        let channels = header.channels as usize;
        let version = header.version;
        Self {
            old: version < 3990,
            bits: header.bits,
            model: Model::new(version),
            states: vec![State::default(); channels],
            predictors: match header.level {
                Level::Fast => Predictors::Fast(vec![Predictor::new(version); channels]),
                Level::Normal => Predictors::Normal(vec![Predictor::new(version); channels]),
                Level::High => Predictors::High(vec![Predictor::new(version); channels]),
                Level::ExtraHigh => Predictors::ExtraHigh(vec![Predictor::new(version); channels]),
                Level::Insane => Predictors::Insane(vec![Predictor::new(version); channels]),
            },
            wide: false,
        }
    }

    fn frame(&mut self, bytes: &[u8], frames: usize, out: &mut Vec<i32>) -> Result<()> {
        let decoded = self.try_frame(bytes, frames, out);
        if self.bits != 24 || self.old || decoded.is_ok() {
            return decoded;
        }
        self.wide = !self.wide;
        let again = self.try_frame(bytes, frames, out);
        if again.is_err() {
            self.wide = !self.wide;
        }
        again
    }

    fn try_frame(&mut self, bytes: &[u8], frames: usize, out: &mut Vec<i32>) -> Result<()> {
        const SPECIAL: u32 = 1 << 31;
        out.clear();
        let (&crc, mut rest) = bytes.split_first_chunk().ok_or(DAMAGED)?;
        let crc = u32::from_be_bytes(crc);
        let mut special = 0;
        if crc & SPECIAL != 0 {
            let (&codes, after) = rest.split_first_chunk().ok_or(DAMAGED)?;
            special = u32::from_be_bytes(codes);
            rest = after;
        }
        self.states.fill(State::default());
        out.resize(frames * self.states.len(), 0);
        let coded = Coded {
            model: &self.model,
            bytes: rest,
            old: self.old,
            wide: self.wide,
            special,
        };
        let states = self.states.as_mut_slice();
        match &mut self.predictors {
            Predictors::Fast(all) => unpack(all, states, &coded, out),
            Predictors::Normal(all) => unpack(all, states, &coded, out),
            Predictors::High(all) => unpack(all, states, &coded, out),
            Predictors::ExtraHigh(all) => unpack(all, states, &coded, out),
            Predictors::Insane(all) => unpack(all, states, &coded, out),
        }?;
        let unused = 32 - self.bits;
        for sample in out.iter_mut() {
            *sample = *sample << unused >> unused;
        }
        if checksum(out, self.bits) != crc & !SPECIAL {
            return Err(DAMAGED);
        }
        Ok(())
    }
}

struct Coded<'a> {
    model: &'a Model,
    bytes: &'a [u8],
    old: bool,
    wide: bool,
    special: u32,
}

#[inline(never)]
fn unpack<F: Filters>(
    predictors: &mut [Predictor<F>],
    states: &mut [State],
    coded: &Coded,
    out: &mut [i32],
) -> Result<()> {
    const SILENCE: u32 = 1;
    const STEREO_SILENCE: u32 = 3;
    const PSEUDO_STEREO: u32 = 4;
    let (old, special) = (coded.old, coded.special);
    for predictor in predictors.iter_mut() {
        predictor.start(coded.wide);
    }
    let mut range = Range::new(coded.model, coded.bytes)?;
    let mut next = |state: &mut State| {
        if old {
            range.old_value(state)
        } else {
            range.value(state)
        }
    };
    match (states, predictors) {
        ([_], [_]) if special & SILENCE != 0 => {}
        ([state], [predictor]) => {
            for sample in out {
                *sample = predictor.next(next(state)?, 0);
            }
        }
        ([_, _], [_, _]) if special & STEREO_SILENCE == STEREO_SILENCE => {}
        ([state, _], [predictor, _]) if special & PSEUDO_STEREO != 0 => {
            for pair in out.as_chunks_mut().0 {
                let sample = predictor.next(next(state)?, 0);
                *pair = [sample, sample];
            }
        }
        ([of_x, of_y], [x, y]) if x.uses_other() => {
            let mut middle = 0;
            for pair in out.as_chunks_mut().0 {
                let coded = next(of_y)?;
                let side = y.next(coded, middle);
                middle = x.next(next(of_x)?, side);
                *pair = unpaired(middle, side);
            }
        }
        (states, predictors) => {
            let channels = states.len();
            for frame in out.chunks_exact_mut(channels) {
                for ((state, predictor), sample) in states
                    .iter_mut()
                    .zip(predictors.iter_mut())
                    .zip(&mut *frame)
                {
                    *sample = predictor.next(next(state)?, 0);
                }
                for &at in pairs(channels) {
                    let pair = &mut frame[at..][..2];
                    pair.copy_from_slice(&unpaired(pair[0], pair[1]));
                }
            }
        }
    }
    Ok(())
}

fn pairs(channels: usize) -> &'static [usize] {
    match channels {
        2 => &[0],
        4 => &[0, 2],
        6 | 7 => &[0, 4],
        8.. => &[0, 4, 6],
        _ => &[],
    }
}

fn unpaired(middle: i32, side: i32) -> [i32; 2] {
    let left = middle.wrapping_sub(side / 2);
    [left, left.wrapping_add(side)]
}

const CRC: [[u32; 256]; 4] = {
    let mut tables = [[0; 256]; 4];
    let mut byte = 0;
    while byte < 256 {
        let mut crc = byte as u32;
        let mut bit = 0;
        while bit < 8 {
            crc = crc >> 1 ^ if crc & 1 != 0 { 0xEDB8_8320 } else { 0 };
            bit += 1;
        }
        tables[0][byte] = crc;
        byte += 1;
    }
    let mut byte = 0;
    while byte < 256 {
        let mut table = 1;
        while table < 4 {
            let before = tables[table - 1][byte];
            tables[table][byte] = before >> 8 ^ tables[0][(before & 0xFF) as usize];
            table += 1;
        }
        byte += 1;
    }
    tables
};

fn checksum(samples: &[i32], bits: u32) -> u32 {
    let step = |crc: u32, word: u32, bytes: usize| {
        let mixed = (crc ^ word).to_le_bytes();
        let rest = if bytes < 4 { crc >> (8 * bytes) } else { 0 };
        (0..bytes).fold(rest, |crc, at| {
            crc ^ CRC[bytes - 1 - at][usize::from(mixed[at])]
        })
    };
    let crc = if bits == 24 {
        samples
            .iter()
            .fold(!0, |crc, &sample| step(crc, sample as u32 & 0xFF_FFFF, 3))
    } else {
        let (pairs, last) = samples.as_chunks::<2>();
        let crc = pairs.iter().fold(!0, |crc, &[a, b]| {
            step(crc, a as u32 & 0xFFFF | (b as u32) << 16, 4)
        });
        last.iter()
            .fold(crc, |crc, &sample| step(crc, sample as u32 & 0xFFFF, 2))
    };
    !crc >> 1
}

pub struct Ape {
    input: Input,
    header: Header,
    info: StreamInfo,
    decoder: Decoder,
    bytes: Vec<u8>,
    block: Vec<i32>,
    from: usize,
    frame: usize,
    damage: Vec<u64>,
    damaged_to: Option<u64>,
}

impl Ape {
    pub fn open(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        let header = Header::read(&mut input)?;
        Ok(Self {
            input,
            info: StreamInfo {
                sample_rate: header.rate,
                channels: header.channels,
                bits_per_sample: header.bits,
                encoding: Encoding::Integer,
                frames: Some(header.total()),
                channel_mask: 0,
                md5: None,
            },
            decoder: Decoder::new(&header),
            header,
            bytes: Vec::new(),
            block: Vec::new(),
            from: 0,
            frame: 0,
            damage: Vec::new(),
            damaged_to: None,
        })
    }

    fn read_frame(&mut self, frame: usize) -> Result<()> {
        let starts = &self.header.starts;
        let size = self.input.size();
        if starts[frame..].iter().all(|&start| start >= size) {
            return Err(ENDS_EARLY);
        }
        let start = starts[frame];
        let skip = (start.wrapping_sub(starts[0]) % 4) as usize;
        let end = starts.get(frame + 1).copied().unwrap_or(self.header.end);
        let samples = self.header.length(frame) * self.info.channels as usize;
        let most = samples as u64 * 8 + 64;
        let length = end
            .min(size)
            .checked_sub(start)
            .filter(|&length| length > 0)
            .ok_or(DAMAGED)?
            .min(most) as usize;
        let from = start.checked_sub(skip as u64).ok_or(DAMAGED)?;
        let length = (skip + length).next_multiple_of(4);
        self.bytes.clear();
        self.bytes.resize(length, 0);
        self.input.seek(from);
        self.input.read_ahead(length);
        self.input.read(&mut self.bytes)?;
        for word in self.bytes.as_chunks_mut::<4>().0 {
            word.reverse();
        }
        self.decoder.frame(
            &self.bytes[skip..],
            self.header.length(frame),
            &mut self.block,
        )
    }

    fn decode(&mut self, frame: usize) -> Result<()> {
        self.from = 0;
        self.block.clear();
        let length = self.header.length(frame);
        if length == 0 {
            return Ok(());
        }
        match self.read_frame(frame) {
            Err(error @ Error::Corrupt(_)) if error != ENDS_EARLY => {
                self.block.clear();
                self.block.resize(length * self.info.channels as usize, 0);
                let first = frame as u64 * u64::from(self.header.frame_length);
                if self.damaged_to != Some(first) {
                    if let Err(at) = self.damage.binary_search(&first) {
                        self.damage.insert(at, first);
                    }
                }
                self.damaged_to = Some(first + length as u64);
                Ok(())
            }
            Err(error) => {
                self.block.clear();
                Err(error)
            }
            Ok(()) => Ok(()),
        }
    }
}

impl Stream for Ape {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize> {
        let channels = self.info.channels as usize;
        let room = out.len() / channels * channels;
        let mut done = 0;
        while done < room {
            if self.from < self.block.len() {
                let count = (self.block.len() - self.from).min(room - done);
                out[done..done + count].copy_from_slice(&self.block[self.from..][..count]);
                self.from += count;
                done += count;
                continue;
            }
            if self.frame == self.header.starts.len() {
                break;
            }
            match self.decode(self.frame) {
                Ok(()) => self.frame += 1,
                Err(_) if done > 0 => break,
                Err(error) => return Err(error),
            }
        }
        Ok(done / channels)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        if frame >= self.header.total() {
            return Err(Error::PastEnd);
        }
        let length = u64::from(self.header.frame_length);
        let number = (frame / length) as usize;
        if number + 1 != self.frame || self.block.is_empty() {
            self.frame = number;
            self.decode(number)?;
            self.frame = number + 1;
        }
        self.from = (frame % length) as usize * self.info.channels as usize;
        Ok(())
    }

    fn damage(&self) -> Vec<u64> {
        self.damage.clone()
    }
}
