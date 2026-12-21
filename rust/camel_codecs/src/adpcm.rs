// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! IMA and Microsoft ADPCM: 4-bit codes that decode to 16-bit samples, in WAVE files and as AIFF-C's `ima4`. Every block
//! starts afresh, so a seek decodes from its block on.

use crate::pcm::{chunk, number, pass, sound_bytes, ENDS_EARLY};
use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo};

enum Code {
    /// With its pairs of coefficients.
    Microsoft(Vec<[i32; 2]>),
    Ima,
    /// Apple's, of 34 bytes and 64 frames a channel.
    Ima4,
}

impl Code {
    /// The frames in so many bytes of a block.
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

    /// Decodes a block into `out`, which holds its frames.
    fn decode(&self, block: &[u8], channels: usize, out: &mut [i32]) {
        match self {
            Self::Microsoft(pairs) => microsoft(pairs, block, channels, out),
            Self::Ima => {
                for channel in 0..channels {
                    let [low, high, index, _] = number(block, 4 * channel);
                    let mut ima = Ima::new(i16::from_le_bytes([low, high]), index);
                    out[channel] = ima.sample;
                    let codes = block[4 * channels..]
                        .chunks_exact(if channels == 1 { 1 } else { 4 })
                        .skip(channel)
                        .step_by(channels)
                        .flatten();
                    let first = out.len().min(channels + channel); // a block may be its head alone
                    ima.decode(codes, &mut out[first..], channels);
                }
            }
            Self::Ima4 => {
                for (channel, block) in block.as_chunks::<34>().0.iter().take(channels).enumerate()
                {
                    let head = u16::from_be_bytes(number(block, 0));
                    let mut ima = Ima::new((head & 0xFF80) as i16, (head & 0x7F) as u8);
                    ima.decode(block[2..].iter(), &mut out[channel..], channels);
                }
            }
        }
    }
}

struct Ima {
    sample: i32,
    index: usize,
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
    /// What each code adds to the sample at each step, and the step that follows.
    const MOVES: [[(i32, u8); 16]; 89] = {
        let mut moves = [[(0, 0); 16]; 89];
        let mut index = 0;
        while index < 89 {
            let step = Self::STEPS[index];
            let mut code = 0;
            while code < 16 {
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
                moves[index][code] = (
                    if code & 8 != 0 { -change } else { change },
                    if next > 88 { 88 } else { next as u8 },
                );
                code += 1;
            }
            index += 1;
        }
        moves
    };

    fn new(sample: i16, index: u8) -> Self {
        Self {
            sample: sample.into(),
            index: usize::from(index.min(88)),
        }
    }

    fn decode<'a>(
        &mut self,
        codes: impl Iterator<Item = &'a u8>,
        out: &mut [i32],
        channels: usize,
    ) {
        for (&codes, pair) in codes.zip(out.chunks_mut(2 * channels)) {
            for (code, frame) in [codes & 15, codes >> 4]
                .into_iter()
                .zip(pair.chunks_mut(channels))
            {
                let (change, next) = Self::MOVES[self.index][usize::from(code)];
                self.sample = (self.sample + change).clamp(-32768, 32767);
                self.index = next.into();
                frame[0] = self.sample;
            }
        }
    }
}

fn microsoft(pairs: &[[i32; 2]], block: &[u8], channels: usize, out: &mut [i32]) {
    const ADAPTATION: [i32; 16] = [
        230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230,
    ];
    struct Channel {
        pair: [i32; 2],
        delta: i32,
        last: i32,
        before: i32,
    }
    let value = |at| i32::from(i16::from_le_bytes(number(block, at)));
    let mut state: [Channel; 2] = std::array::from_fn(|channel| {
        let channel = channel.min(channels - 1);
        let field = |nth: usize| value(channels + 2 * (nth * channels + channel));
        Channel {
            // One that the file does not define is taken for the first, so that the rest of a damaged file plays.
            pair: *pairs.get(usize::from(block[channel])).unwrap_or(&pairs[0]),
            delta: field(0),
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
        let sample = (predicted + signed * state.delta).clamp(-32768, 32767);
        // Only damaged data gets near the upper bound, which keeps the next step from overflowing.
        state.delta =
            ((ADAPTATION[usize::from(code)] * state.delta) >> 8).clamp(16, i32::MAX / 768);
        state.before = std::mem::replace(&mut state.last, sample);
        sample
    };
    // A byte's two codes are one frame's two channels, or two frames of one; no division per sample, slow on x86.
    let second = channels - 1;
    for (codes, pair) in block[7 * channels..].iter().zip(out[2 * channels..].chunks_mut(2)) {
        pair[0] = step(&mut state[0], codes >> 4);
        if let Some(out) = pair.get_mut(1) {
            *out = step(&mut state[second], codes & 15);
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
    /// The block decoded last, and its frames.
    decoded: Option<(u64, usize)>,
    samples: Vec<i32>,
}

impl Adpcm {
    pub fn wave(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        let layout = wave(&mut input)?;
        Ok(Self::new(input, layout))
    }

    /// AIFF-C's `ima4`, of so many packets.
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

    /// The frames of a block, decoded unless it is the last one that was.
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
                // The encoder fills up the last block, and the fact chunk tells where the sound ends in it. One that
                // points elsewhere is wrong, as some writers count otherwise.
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
