// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! Raw DSD: Sony's DSF (1.01) and Philips' DSDIFF (1.5), whose DST compression is refused.

use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo};

const ENDS_EARLY: Error = Error::Corrupt(c"the file ends early");
const MOST_CHANNELS: u32 = 64;
/// DSF's block of one channel.
const BLOCK: usize = 4096;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Layout {
    /// DSF: a block of each channel in turn, the oldest bit at the bottom of a byte.
    Blocks,
    /// The same with the oldest bit on top.
    TopFirstBlocks,
    /// DSDIFF: a byte of each channel in turn, the oldest bit on top.
    Bytes,
}

/// What a header tells; a frame is a byte of each channel.
#[derive(Debug, Clone, Copy)]
struct Sound {
    bit_rate: u32,
    channels: u32,
    layout: Layout,
    start: u64,
    frames: u64,
    channel_mask: u32,
}

impl Sound {
    fn quarter_second(&self) -> usize {
        (self.bit_rate / 32).next_multiple_of(BLOCK as u32) as usize * self.channels as usize
    }
}

pub struct Dsd {
    input: Input,
    sound: Sound,
    info: StreamInfo,
    position: u64,
}

impl Dsd {
    pub fn open(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        let mut mark = [0; 4];
        input.read_exact(&mut mark)?;
        let sound = match &mark {
            b"DSD " => dsf(&mut input)?,
            b"FRM8" => dsdiff(&mut input)?,
            _ => return Err(Error::Corrupt(c"neither DSF nor DSDIFF")),
        };
        if sound.bit_rate == 0 || sound.bit_rate % (64 * 44_100) != 0 {
            return Err(Error::Unsupported(
                c"a DSD rate that is no multiple of DSD64",
            ));
        }
        if !(1..=MOST_CHANNELS).contains(&sound.channels) {
            return Err(Error::Unsupported(c"no channels or too many"));
        }
        input.seek(sound.start);
        if sound.layout == Layout::Bytes {
            input.refill_by(BLOCK * sound.channels as usize);
            input.read_ahead(sound.quarter_second());
        }
        Ok(Self {
            input,
            sound,
            info: StreamInfo {
                sample_rate: sound.bit_rate / 8,
                channels: sound.channels,
                bits_per_sample: 1,
                encoding: Encoding::Dsd,
                frames: Some(sound.frames),
                channel_mask: sound.channel_mask,
                md5: None,
            },
            position: 0,
        })
    }

    /// Frames of one block of each channel, which the input stays at until its last is given.
    fn read_blocks(&mut self, out: &mut [i32], wanted: usize) -> Result<usize> {
        let channels = self.sound.channels as usize;
        let from = (self.position % BLOCK as u64) as usize;
        let frames = wanted.min(BLOCK - from);
        let group = channels * BLOCK;
        let bytes = self.input.peek(group)?;
        if bytes.len() < group {
            return Err(ENDS_EARLY);
        }
        let blocks = bytes
            .as_chunks::<BLOCK>()
            .0
            .iter()
            .map(|block| &block[from..][..frames]);
        let out = &mut out[..frames * channels];
        match self.sound.layout {
            Layout::Blocks => interleave(blocks, channels, out, |byte| byte.reverse_bits().into()),
            _ => interleave(blocks, channels, out, i32::from),
        }
        if from + frames == BLOCK {
            self.input.consume(group);
        }
        Ok(frames)
    }

    fn read_bytes(&mut self, out: &mut [i32], wanted: usize) -> Result<usize> {
        let channels = self.sound.channels as usize;
        let bytes = self.input.peek(channels)?;
        let frames = wanted.min(bytes.len() / channels);
        if frames == 0 {
            return Err(ENDS_EARLY);
        }
        for (out, &byte) in out.iter_mut().zip(&bytes[..frames * channels]) {
            *out = byte.into();
        }
        self.input.consume(frames * channels);
        Ok(frames)
    }
}

#[inline(always)]
fn interleave<'a>(
    mut blocks: impl Iterator<Item = &'a [u8]>,
    channels: usize,
    out: &mut [i32],
    value: impl Fn(u8) -> i32,
) {
    if channels == 2 {
        if let (Some(left), Some(right)) = (blocks.next(), blocks.next()) {
            let pairs = left.iter().zip(right);
            for (out, (&left, &right)) in out.as_chunks_mut().0.iter_mut().zip(pairs) {
                *out = [value(left), value(right)];
            }
        }
        return;
    }
    for (channel, block) in blocks.take(channels).enumerate() {
        for (out, &byte) in out[channel..].iter_mut().step_by(channels).zip(block) {
            *out = value(byte);
        }
    }
}

impl Stream for Dsd {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize> {
        let channels = self.sound.channels as usize;
        let left = usize::try_from(self.sound.frames - self.position).unwrap_or(usize::MAX);
        let wanted = left.min(out.len() / channels);
        let mut done = 0;
        while done < wanted {
            let out = &mut out[done * channels..];
            let read = match self.sound.layout {
                Layout::Bytes => self.read_bytes(out, wanted - done),
                _ => self.read_blocks(out, wanted - done),
            };
            match read {
                Ok(frames) => {
                    done += frames;
                    self.position += frames as u64;
                }
                Err(error) if done > 0 && error == ENDS_EARLY => break, // told by the next read
                Err(error) => return Err(error),
            }
        }
        Ok(done)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        if frame >= self.sound.frames {
            return Err(Error::PastEnd);
        }
        self.position = frame;
        let first = match self.sound.layout {
            Layout::Bytes => frame,
            _ => frame - frame % BLOCK as u64,
        };
        self.input
            .seek(self.sound.start + first * u64::from(self.sound.channels));
        if self.sound.layout == Layout::Bytes {
            self.input.read_ahead(self.sound.quarter_second());
        }
        Ok(())
    }
}

fn number<const N: usize>(bytes: &[u8], at: usize) -> [u8; N] {
    std::array::from_fn(|byte| bytes[at + byte])
}

/// The DSD, fmt and data chunks, which stand in this order. Their sizes count their own 12-byte heads.
fn dsf(input: &mut Input) -> Result<Sound> {
    const DSD_CHUNK: u64 = 28;
    let mut format = [0; 52];
    input.seek(DSD_CHUNK);
    input.read_exact(&mut format)?;
    let size = u64::from_le_bytes(number(&format, 4));
    if !format.starts_with(b"fmt ") || size < format.len() as u64 {
        return Err(Error::Corrupt(c"no fmt chunk"));
    }
    let field = |at| u32::from_le_bytes(number(&format, at));
    let (codec, channels, bit_rate, order, block) =
        (field(16), field(24), field(28), field(32), field(44));
    let layout = match order {
        1 => Layout::Blocks,
        8 => Layout::TopFirstBlocks,
        _ => return Err(Error::Unsupported(c"a DSF bit order not known")),
    };
    if codec != 0 || block != BLOCK as u32 {
        return Err(Error::Unsupported(c"a DSF codec or block size not known"));
    }
    let mut head = [0; 12];
    let start = DSD_CHUNK.saturating_add(size);
    input.seek(start);
    input.read_exact(&mut head)?;
    let bytes = u64::from_le_bytes(number(&head, 4)).checked_sub(12);
    let (true, Some(bytes)) = (head.starts_with(b"data"), bytes) else {
        return Err(Error::Corrupt(c"no data chunk"));
    };
    // Past the count of bits the last blocks hold padding.
    let groups = bytes / (u64::from(channels.max(1)) * BLOCK as u64);
    let counted = u64::from_le_bytes(number(&format, 36)) / 8;
    Ok(Sound {
        bit_rate,
        channels,
        layout,
        start: start + 12,
        frames: counted.min(groups * BLOCK as u64),
        // Type 5 is left, right, centre and LFE; four channels are otherwise taken for quadraphonic.
        channel_mask: if (field(20), channels) == (5, 4) {
            0xF
        } else {
            0
        },
    })
}

/// The chunk at the input's position: its name and the length of its contents, which the input moves to.
fn chunk(input: &mut Input) -> Result<Option<([u8; 4], u64)>> {
    let mut head = [0; 12];
    let found = input.read(&mut head)? == head.len();
    Ok(found.then(|| (number(&head, 0), u64::from_be_bytes(number(&head, 4)))))
}

/// Moves from the start of a chunk's contents to the next chunk.
fn pass(input: &mut Input, start: u64, length: u64) {
    input.seek(start.saturating_add(length).saturating_add(length & 1));
}

fn dsdiff(input: &mut Input) -> Result<Sound> {
    let mut form = [0; 4];
    input.seek(12);
    input.read_exact(&mut form)?;
    if form != *b"DSD " {
        return Err(Error::Corrupt(c"not a DSD form"));
    }
    let mut properties = None;
    while let Some((name, length)) = chunk(input)? {
        let start = input.position();
        match &name {
            b"PROP" if properties.is_none() => {
                properties = Some(dsdiff_properties(input, start.saturating_add(length))?);
            }
            b"DSD " => {
                let Some((bit_rate, channels)) = properties else {
                    return Err(Error::Corrupt(c"the sound comes before its properties"));
                };
                return Ok(Sound {
                    bit_rate,
                    channels,
                    layout: Layout::Bytes,
                    start,
                    // No file is longer, and a seek in one cannot overflow.
                    frames: length.min(i64::MAX as u64) / u64::from(channels.max(1)),
                    channel_mask: 0,
                });
            }
            b"DST " => return Err(Error::Unsupported(c"DST compression")),
            _ => {}
        }
        pass(input, start, length);
    }
    Err(Error::Corrupt(c"no sound chunk"))
}

/// The bit rate and the channels of a PROP chunk that ends at `end`.
fn dsdiff_properties(input: &mut Input, end: u64) -> Result<(u32, u32)> {
    let mut kind = [0; 4];
    input.read_exact(&mut kind)?;
    if kind != *b"SND " {
        return Err(Error::Unsupported(
            c"properties of something other than sound",
        ));
    }
    let (mut bit_rate, mut channels) = (None, None);
    while input.position() < end {
        let Some((name, length)) = chunk(input)? else {
            break;
        };
        let start = input.position();
        let mut field = [0; 4];
        match &name {
            b"FS  " if length >= 4 => {
                input.read_exact(&mut field)?;
                bit_rate = Some(u32::from_be_bytes(field));
            }
            b"CHNL" if length >= 2 => {
                input.read_exact(&mut field[2..])?;
                channels = Some(u32::from_be_bytes(field));
            }
            b"CMPR" if length >= 4 => {
                input.read_exact(&mut field)?;
                if field != *b"DSD " {
                    return Err(Error::Unsupported(c"DST or another compression"));
                }
            }
            _ => {}
        }
        pass(input, start, length);
    }
    bit_rate
        .zip(channels)
        .ok_or(Error::Corrupt(c"no rate or no channels"))
}

#[cfg(test)]
mod tests;
