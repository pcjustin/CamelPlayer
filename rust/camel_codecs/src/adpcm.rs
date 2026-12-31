// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use crate::pcm::{chunk, number, pass, sound_bytes, ENDS_EARLY};
use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo};

enum Code {
    Microsoft(Vec<[i32; 2]>),
    Ima,
    Ima4,
}

impl Code {
    fn frames(&self, bytes: usize, channels: usize) -> usize {
        match self {
            Self::Microsoft(_) if bytes < 7 * channels => 0,
            Self::Microsoft(_) => 2 + (bytes - 7 * channels) * 2 / channels,
            Self::Ima if bytes < 4 * channels => 0,
            Self::Ima if channels == 1 => 1 + (bytes - 4) * 2,
            Self::Ima => 1 + (bytes - 4 * channels) / (4 * channels) * 8,
            Self::Ima4 => bytes / (34 * channels) * 64,
        }
    }

    fn decode(&self, block: &[u8], channels: usize, out: &mut [i32]) {
        match self {
            Self::Microsoft(pairs) => microsoft(pairs, block, channels, out),
            Self::Ima => {
                let heads = block.as_chunks::<4>().0.iter().take(channels);
                let mut heads = heads.zip(out.iter_mut());
                let mut head = || {
                    let (&[low, high, index, _], first) = heads.next()?;
                    let ima = Ima::new(i16::from_le_bytes([low, high]), index);
                    *first = ima.sample;
                    Some(ima)
                };
                let (Some(mut left), right) = (head(), head()) else {
                    return;
                };
                let (codes, out) = (&block[4 * channels..], &mut out[channels..]);
                match right {
                    Some(mut right) => {
                        for (codes, out) in codes.as_chunks::<8>().0.iter().zip(out.chunks_mut(16))
                        {
                            Ima::decode_two(
                                [&mut left, &mut right],
                                [&codes[..4], &codes[4..]],
                                out,
                            );
                        }
                    }
                    None => left.decode(codes, out),
                }
            }
            Self::Ima4 => {
                let packets = block.as_chunks::<34>().0.iter().take(channels);
                let mut packets = packets.map(|packet| {
                    let head = u16::from_be_bytes(number(packet, 0));
                    let ima = Ima::new((head & 0xFF80) as i16, (head & 0x7F) as u8);
                    (ima, &packet[2..])
                });
                let Some((mut left, lefts)) = packets.next() else {
                    return;
                };
                match packets.next() {
                    Some((mut right, rights)) => {
                        Ima::decode_two([&mut left, &mut right], [lefts, rights], out);
                    }
                    None => left.decode(lefts, out),
                }
            }
        }
    }
}

#[derive(Clone, Copy)]
struct Ima {
    sample: i32,
    row: usize,
}

impl Ima {
    const STEPS: [i32; 89] = [
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60,
        66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371,
        408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
        2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
        8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086,
        29794, 32767,
    ];
    const CODES: usize = 16;
    const MOVES: usize = Self::STEPS.len() * Self::CODES;
    const TABLES: ([i32; Self::MOVES], [u16; Self::MOVES]) = {
        let (mut changes, mut rows) = ([0; Self::MOVES], [0; Self::MOVES]);
        let mut index = 0;
        while index < Self::STEPS.len() {
            let step = Self::STEPS[index];
            let mut code = 0;
            while code < Self::CODES {
                let mut change = step >> 3;
                if code & 4 != 0 {
                    change += step;
                }
                if code & 2 != 0 {
                    change += step >> 1;
                }
                if code & 1 != 0 {
                    change += step >> 2;
                }
                let next = match code & 7 {
                    0..=3 => index.saturating_sub(1),
                    size => index + 2 * (size - 3),
                };
                let last = Self::STEPS.len() - 1;
                let next = if next > last { last } else { next };
                let at = index * Self::CODES + code;
                changes[at] = if code & 8 != 0 { -change } else { change };
                rows[at] = (next * Self::CODES) as u16;
                code += 1;
            }
            index += 1;
        }
        (changes, rows)
    };
    const CHANGES: [i32; Self::MOVES] = Self::TABLES.0;
    const ROWS: [u16; Self::MOVES] = Self::TABLES.1;

    fn new(sample: i16, index: u8) -> Self {
        Self {
            sample: sample.into(),
            row: usize::from(index.min(88)) * Self::CODES,
        }
    }

    fn step(&mut self, code: u8) -> i32 {
        let at = self.row + usize::from(code);
        self.sample = (self.sample + Self::CHANGES[at]).clamp(-32768, 32767);
        self.row = Self::ROWS[at].into();
        self.sample
    }

    fn decode(&mut self, codes: &[u8], out: &mut [i32]) {
        let mut ima = *self;
        for (&codes, out) in codes.iter().zip(out.as_chunks_mut::<2>().0) {
            *out = [ima.step(codes & 15), ima.step(codes >> 4)];
        }
        *self = ima;
    }

    fn decode_two(both: [&mut Self; 2], codes: [&[u8]; 2], out: &mut [i32]) {
        let [left, right] = both;
        let (mut first, mut second) = (*left, *right);
        let codes = codes[0].iter().zip(codes[1]);
        for ((&lefts, &rights), out) in codes.zip(out.as_chunks_mut::<4>().0) {
            *out = [
                first.step(lefts & 15),
                second.step(rights & 15),
                first.step(lefts >> 4),
                second.step(rights >> 4),
            ];
        }
        (*left, *right) = (first, second);
    }
}

#[cfg(target_arch = "aarch64")]
type Step = i64;
#[cfg(not(target_arch = "aarch64"))]
type Step = i32;

#[cfg(target_arch = "aarch64")]
fn narrowed(step: Step) -> i32 {
    step as i32
}
#[cfg(not(target_arch = "aarch64"))]
fn narrowed(step: Step) -> i32 {
    step
}

fn microsoft(pairs: &[[i32; 2]], block: &[u8], channels: usize, out: &mut [i32]) {
    const ADAPTATION: [Step; 16] = [
        230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230,
    ];
    const WIDEST: Step = (i32::MAX / 768) as Step;
    struct Channel {
        pair: [i32; 2],
        delta: Step,
        last: i32,
        before: i32,
    }
    let value = |at| i32::from(i16::from_le_bytes(number(block, at)));
    let state: [Channel; 2] = std::array::from_fn(|channel| {
        let channel = channel.min(channels - 1);
        let field = |nth: usize| value(channels + 2 * (nth * channels + channel));
        Channel {
            pair: *pairs.get(usize::from(block[channel])).unwrap_or(&pairs[0]),
            delta: field(0) as Step,
            last: field(1),
            before: field(2),
        }
    });
    for (channel, state) in state.iter().take(channels).enumerate() {
        out[channel] = state.before;
        out[channels + channel] = state.last;
    }
    let step = |state: &mut Channel, code: u8| {
        let [first, second] = state.pair;
        let predicted = (state.last * first).wrapping_add(state.before * second) >> 8;
        let signed = i32::from((code << 4) as i8 >> 4);
        let sample = (predicted + signed * narrowed(state.delta)).clamp(-32768, 32767);
        state.delta = ((ADAPTATION[usize::from(code)] * state.delta) >> 8).clamp(16, WIDEST);
        state.before = std::mem::replace(&mut state.last, sample);
        sample
    };
    let [mut first, mut second] = state;
    let codes = block[7 * channels..].iter();
    let pairs = codes.zip(out[2 * channels..].as_chunks_mut::<2>().0);
    if channels == 1 {
        for (codes, pair) in pairs {
            *pair = [step(&mut first, codes >> 4), step(&mut first, codes & 15)];
        }
    } else {
        for (codes, pair) in pairs {
            *pair = [step(&mut first, codes >> 4), step(&mut second, codes & 15)];
        }
    }
}

struct Layout {
    code: Code,
    rate: u32,
    channels: usize,
    block_bytes: usize,
    block_frames: usize,
    start: u64,
    frames: u64,
}

pub struct Adpcm {
    input: Input,
    layout: Layout,
    info: StreamInfo,
    position: u64,
    decoded: Option<(u64, usize)>,
    samples: Vec<i32>,
}

impl Adpcm {
    pub fn wave(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        let layout = wave(&mut input)?;
        Ok(Self::new(input, layout))
    }

    pub fn ima4(input: Input, rate: u32, channels: u32, start: u64, packets: u64) -> Result<Self> {
        let channels = most_two(channels)?;
        let layout = Layout {
            code: Code::Ima4,
            rate,
            channels,
            block_bytes: 34 * channels,
            block_frames: 64,
            start,
            frames: packets * 64,
        };
        Ok(Self::new(input, layout))
    }

    fn new(input: Input, layout: Layout) -> Self {
        let held = layout.code.frames(layout.block_bytes, layout.channels);
        Self {
            input,
            info: StreamInfo {
                sample_rate: layout.rate,
                channels: layout.channels as u32,
                bits_per_sample: 16,
                encoding: Encoding::Integer,
                frames: Some(layout.frames),
                channel_mask: 0,
                md5: None,
            },
            position: 0,
            decoded: None,
            samples: vec![0; held * layout.channels],
            layout,
        }
    }

    fn block(&mut self, index: u64) -> Result<usize> {
        if let Some((held, frames)) = self.decoded {
            if held == index {
                return Ok(frames);
            }
        }
        self.decoded = None;
        let layout = &self.layout;
        self.input
            .seek(layout.start + index * layout.block_bytes as u64);
        let bytes = self.input.peek(layout.block_bytes)?;
        let bytes = &bytes[..bytes.len().min(layout.block_bytes)];
        let frames = layout.code.frames(bytes.len(), layout.channels);
        if frames > 0 {
            let out = &mut self.samples[..frames * layout.channels];
            layout.code.decode(bytes, layout.channels, out);
        }
        let frames = frames.min(layout.block_frames);
        self.decoded = Some((index, frames));
        Ok(frames)
    }
}

impl Stream for Adpcm {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize> {
        let channels = self.layout.channels;
        let per_block = self.layout.block_frames as u64;
        let left = self.layout.frames - self.position;
        let wanted = (out.len() / channels).min(usize::try_from(left).unwrap_or(usize::MAX));
        let mut done = 0;
        while done < wanted {
            let from = (self.position % per_block) as usize;
            let held = self.block(self.position / per_block)?;
            let frames = held.saturating_sub(from).min(wanted - done);
            if frames == 0 {
                if done == 0 {
                    return Err(ENDS_EARLY);
                }
                break;
            }
            out[done * channels..][..frames * channels]
                .copy_from_slice(&self.samples[from * channels..][..frames * channels]);
            self.position += frames as u64;
            done += frames;
        }
        Ok(done)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        if frame >= self.layout.frames {
            return Err(Error::PastEnd);
        }
        self.position = frame;
        Ok(())
    }
}

fn most_two(channels: u32) -> Result<usize> {
    match channels {
        1 | 2 => Ok(channels as usize),
        _ => Err(Error::Unsupported(
            c"ADPCM of other than one or two channels",
        )),
    }
}

fn wave(input: &mut Input) -> Result<Layout> {
    let mut head = [0; 12];
    input.seek(0);
    input.read_exact(&mut head)?;
    if !head.starts_with(b"RIFF") || !head.ends_with(b"WAVE") {
        return Err(Error::Corrupt(c"not a WAVE file"));
    }
    let mut format = None;
    let mut told = None;
    while let Some((name, length)) = chunk(input, u32::from_le_bytes)? {
        let start = input.position();
        match &name {
            b"fmt " if format.is_none() => format = Some(wave_format(input, length)?),
            b"fact" if length >= 4 => {
                let mut frames = [0; 4];
                input.read_exact(&mut frames)?;
                told = Some(u64::from(u32::from_le_bytes(frames)));
            }
            b"data" => {
                let Some(mut layout) = format else {
                    return Err(Error::Corrupt(c"the samples come before their format"));
                };
                let bytes = sound_bytes(input, start, length);
                let block = layout.block_bytes as u64;
                let frames = |bytes: u64| {
                    let frames = layout.code.frames(bytes as usize, layout.channels);
                    frames.min(layout.block_frames) as u64
                };
                let whole = bytes / block * frames(block);
                let held = whole + frames(bytes % block);
                layout.start = start;
                layout.frames = told
                    .filter(|&told| told < held && held - told < frames(block))
                    .unwrap_or(held);
                return Ok(layout);
            }
            _ => {}
        }
        if !pass(input, start, length) {
            break;
        }
    }
    Err(Error::Corrupt(c"no data chunk"))
}

fn wave_format(input: &mut Input, length: u64) -> Result<Layout> {
    const BUILT_IN: [[i32; 2]; 7] = [
        [256, 0],
        [512, -256],
        [0, 0],
        [192, 64],
        [240, 0],
        [460, -208],
        [392, -232],
    ];
    if length < 16 {
        return Err(Error::Corrupt(c"the fmt chunk is too short"));
    }
    let mut fields = vec![0; length.min(22 + 4 * 256) as usize];
    input.read_exact(&mut fields)?;
    let short = |at: usize| {
        fields
            .get(at..at + 2)
            .map(|field| u16::from_le_bytes(number(field, 0)))
    };
    let field = |at| short(at).unwrap_or(0);
    let code = match field(0) {
        0x0002 => {
            let signed = |at| short(at).map(|value| i32::from(value as i16));
            let pairs: Vec<_> = (0..usize::from(field(20)))
                .map_while(|nth| Some([signed(22 + 4 * nth)?, signed(24 + 4 * nth)?]))
                .collect();
            Code::Microsoft(if pairs.is_empty() {
                BUILT_IN.to_vec()
            } else {
                pairs
            })
        }
        0x0011 => Code::Ima,
        _ => {
            return Err(Error::Unsupported(
                c"a WAVE codec other than IMA and Microsoft ADPCM",
            ))
        }
    };
    if field(14) != 4 {
        return Err(Error::Unsupported(c"ADPCM of other than 4 bits a sample"));
    }
    let channels = most_two(field(2).into())?;
    let rate = u32::from_le_bytes(number(&fields, 4));
    let block_bytes = usize::from(field(12));
    let held = code.frames(block_bytes, channels);
    if rate == 0 || held == 0 {
        return Err(Error::Corrupt(c"no sample rate or no block size"));
    }
    let told = usize::from(field(18));
    Ok(Layout {
        code,
        rate,
        channels,
        block_bytes,
        block_frames: if told == 0 { held } else { told.min(held) },
        start: 0,
        frames: 0,
    })
}

#[cfg(test)]
mod tests;
