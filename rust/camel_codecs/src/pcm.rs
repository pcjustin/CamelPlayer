// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! Uncompressed audio: WAVE, RF64, AIFF and AIFF-C, whose `ima4` goes on to `Adpcm`.

use crate::adpcm::Adpcm;
use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo};

pub(crate) const ENDS_EARLY: Error = Error::Corrupt(c"the file ends early");
const MOST_CHANNELS: u32 = 1024;

/// How a sample is stored.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Sample {
    /// Integers of so many bytes.
    Little(usize),
    Big(usize),
    Float32,
    Float64,
    /// A packet of IMA ADPCM, which `Adpcm` decodes: a frame is then one packet a channel.
    Ima4,
}

impl Sample {
    fn bytes(self) -> usize {
        match self {
            Self::Little(bytes) | Self::Big(bytes) => bytes,
            Self::Float32 => 4,
            Self::Float64 => 8,
            Self::Ima4 => 34,
        }
    }
}

/// What a header tells.
#[derive(Debug, Clone, Copy)]
struct Sound {
    rate: u32,
    channels: u32,
    /// The bits used of each integer sample, from its top bit down.
    depth: u32,
    sample: Sample,
    mask: u32,
    start: u64,
    frames: u64,
}

impl Sound {
    fn frame_bytes(&self) -> usize {
        self.channels as usize * self.sample.bytes()
    }

    fn quarter_second(&self) -> usize {
        self.rate.div_ceil(4) as usize * self.frame_bytes()
    }

    fn info(&self, encoding: Encoding) -> StreamInfo {
        StreamInfo {
            sample_rate: self.rate,
            channels: self.channels,
            bits_per_sample: self.depth,
            encoding,
            frames: Some(self.frames),
            channel_mask: self.mask,
            md5: None,
        }
    }
}

pub struct Pcm {
    input: Input,
    sound: Sound,
    info: StreamInfo,
    position: u64,
    /// What the first read after an opening or a seek takes, in bytes.
    ahead: usize,
}

impl Pcm {
    pub fn wave(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        let sound = wave(&mut input)?;
        Self::new(input, sound)
    }

    /// The words of a DTS-CD file for the engine's DTS stage, which reads from 8,192 frames before where it plays, 4,096
    /// at a time.
    pub fn dts_words(source: Box<dyn Source>) -> Result<Self> {
        let mut pcm = Self::wave(source)?;
        pcm.ahead += 3 * 4096 * pcm.sound.frame_bytes();
        pcm.input.read_ahead(pcm.ahead);
        Ok(pcm)
    }

    fn new(mut input: Input, sound: Sound) -> Result<Self> {
        if matches!(sound.sample, Sample::Float32 | Sample::Float64) {
            return Err(Error::Unsupported(c"float samples"));
        }
        if sound.depth != 16 && sound.depth != 24 {
            return Err(Error::Unsupported(
                c"PCM of other than 16 or 24 bits a sample",
            ));
        }
        input.seek(sound.start);
        input.read_ahead(sound.quarter_second());
        Ok(Self {
            input,
            info: sound.info(Encoding::Integer),
            sound,
            position: 0,
            ahead: sound.quarter_second(),
        })
    }
}

/// An AIFF or AIFF-C file.
pub fn open_aiff(source: Box<dyn Source>) -> Result<Box<dyn Stream>> {
    let mut input = Input::new(source);
    let sound = aiff(&mut input)?;
    Ok(match sound.sample {
        Sample::Ima4 => Box::new(Adpcm::ima4(
            input,
            sound.rate,
            sound.channels,
            sound.start,
            sound.frames,
        )?),
        _ => Box::new(Pcm::new(input, sound)?),
    })
}

/// Fills `out` as far as `left` frames go, each run of bytes turned into samples by `convert`, and returns the frames.
fn read_frames<T>(
    input: &mut Input,
    sound: &Sound,
    left: u64,
    out: &mut [T],
    convert: impl Fn(&[u8], &mut [T]),
) -> Result<usize> {
    let channels = sound.channels as usize;
    let frame = sound.frame_bytes();
    let wanted = (out.len() / channels).min(usize::try_from(left).unwrap_or(usize::MAX));
    let mut done = 0;
    while done < wanted {
        let bytes = input.peek(frame)?;
        let frames = (bytes.len() / frame).min(wanted - done);
        if frames == 0 {
            if done == 0 {
                return Err(ENDS_EARLY);
            }
            break;
        }
        convert(
            &bytes[..frames * frame],
            &mut out[done * channels..][..frames * channels],
        );
        input.consume(frames * frame);
        done += frames;
    }
    Ok(done)
}

fn each<const N: usize, T>(bytes: &[u8], out: &mut [T], value: impl Fn([u8; N]) -> T) {
    for (out, &bytes) in out.iter_mut().zip(bytes.as_chunks::<N>().0) {
        *out = value(bytes);
    }
}

impl Stream for Pcm {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize> {
        let left = self.sound.frames - self.position;
        let unused = 32 - self.sound.depth;
        let sample = self.sound.sample;
        let convert = |bytes: &[u8], out: &mut [i32]| match sample {
            Sample::Little(2) => each(bytes, out, |b| i16::from_le_bytes(b).into()),
            Sample::Big(2) => each(bytes, out, |b| i16::from_be_bytes(b).into()),
            Sample::Little(3) => camel_simd::widen::<false>(bytes, out),
            Sample::Big(3) => camel_simd::widen::<true>(bytes, out),
            _ => each(bytes, out, |b| i32::from_le_bytes(b) >> unused),
        };
        let frames = read_frames(&mut self.input, &self.sound, left, out, convert)?;
        self.position += frames as u64;
        Ok(frames)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        if frame >= self.sound.frames {
            return Err(Error::PastEnd);
        }
        self.position = frame;
        self.input
            .seek(self.sound.start + frame * self.sound.frame_bytes() as u64);
        self.input.read_ahead(self.ahead);
        Ok(())
    }
}

/// A WAVE file holding an impulse response, 16-, 24- or 32-bit integer or 32- or 64-bit float, full scale ±1.
pub struct Impulse {
    input: Input,
    sound: Sound,
}

impl Impulse {
    pub fn open(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        let mut sound = wave(&mut input)?;
        let held = input.size().saturating_sub(sound.start) / sound.frame_bytes() as u64;
        sound.frames = sound.frames.min(held);
        input.seek(sound.start);
        Ok(Self { input, sound })
    }

    /// With the frames not read yet.
    pub fn info(&self) -> StreamInfo {
        self.sound.info(Encoding::Float)
    }

    /// Fills `out`, which holds whole frames, as far as the file goes and returns the frames written.
    pub fn read(&mut self, out: &mut [f64]) -> Result<usize> {
        let sample = self.sound.sample;
        let convert = |bytes: &[u8], out: &mut [f64]| match sample {
            Sample::Little(2) => each(bytes, out, |b| f64::from(i16::from_le_bytes(b)) / 32768.0),
            Sample::Little(3) => each(bytes, out, |[a, b, c]| scaled([0, a, b, c])),
            Sample::Float32 => each(bytes, out, |b| f32::from_le_bytes(b).into()),
            Sample::Float64 => each(bytes, out, f64::from_le_bytes),
            _ => each(bytes, out, scaled),
        };
        let frames = read_frames(
            &mut self.input,
            &self.sound,
            self.sound.frames,
            out,
            convert,
        )?;
        self.sound.frames -= frames as u64;
        Ok(frames)
    }
}

fn scaled(bytes: [u8; 4]) -> f64 {
    f64::from(i32::from_le_bytes(bytes)) / 2_147_483_648.0
}

/// The chunk at the input's position: its name and what `size` makes of its length. The input moves to its contents.
pub(crate) fn chunk(input: &mut Input, size: fn([u8; 4]) -> u32) -> Result<Option<([u8; 4], u64)>> {
    let mut head = [0; 8];
    if input.read(&mut head)? < head.len() {
        return Ok(None);
    }
    let [a, b, c, d, length @ ..] = head;
    Ok(Some(([a, b, c, d], size(length).into())))
}

/// Moves from the start of a chunk's contents to the next chunk: false when the chunk reaches past the file.
pub(crate) fn pass(input: &mut Input, start: u64, length: u64) -> bool {
    let next = start.saturating_add(length).saturating_add(length & 1);
    input.seek(next);
    next < input.size()
}

/// The bytes a sound chunk holds. Writers that cannot go back leave the largest number there instead, and some count
/// the header in; any other length past the end of the file means that its end is missing.
pub(crate) fn sound_bytes(input: &Input, start: u64, declared: u64) -> u64 {
    let held = input.size().saturating_sub(start);
    let unknown = (0x7FFF_0000..=0xFFFF_FFFF).contains(&declared) || declared >> 62 != 0;
    if declared > held && (unknown || declared - held <= start) {
        return held;
    }
    declared
}

pub(crate) fn number<const N: usize>(bytes: &[u8], at: usize) -> [u8; N] {
    std::array::from_fn(|byte| bytes[at + byte])
}

fn wave(input: &mut Input) -> Result<Sound> {
    let mut head = [0; 12];
    input.seek(0);
    input.read_exact(&mut head)?;
    let rf64 = head.starts_with(b"RF64");
    if !(rf64 || head.starts_with(b"RIFF")) || !head.ends_with(b"WAVE") {
        return Err(Error::Corrupt(c"not a WAVE file"));
    }
    let mut format = None;
    let mut long_size = None; // RF64's, for a data chunk whose own field is too short
    while let Some((name, length)) = chunk(input, u32::from_le_bytes)? {
        let start = input.position();
        match &name {
            b"ds64" if rf64 && length >= 16 => {
                let mut sizes = [0; 16];
                input.read_exact(&mut sizes)?;
                long_size = Some(u64::from_le_bytes(number(&sizes, 8)));
            }
            b"fmt " if format.is_none() => format = Some(wave_format(input, length)?),
            b"data" => {
                let Some(mut sound) = format else {
                    return Err(Error::Corrupt(c"the samples come before their format"));
                };
                let length = long_size
                    .filter(|_| length == 0xFFFF_FFFF)
                    .unwrap_or(length);
                sound.start = start;
                sound.frames = sound_bytes(input, start, length) / sound.frame_bytes() as u64;
                return Ok(sound);
            }
            _ => {}
        }
        if !pass(input, start, length) {
            break;
        }
    }
    Err(Error::Corrupt(c"no data chunk"))
}

/// A fmt chunk. Its block size is not looked at, as no other reader does, so that a file with a wrong one plays.
fn wave_format(input: &mut Input, length: u64) -> Result<Sound> {
    const PCM: u16 = 1;
    const FLOAT: u16 = 3;
    const EXTENSIBLE: u16 = 0xFFFE;
    // What follows the format tag in the GUID of a subformat that has one.
    const SUBFORMAT: [u8; 14] = [0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71];
    if length < 16 {
        return Err(Error::Corrupt(c"the fmt chunk is too short"));
    }
    let mut fields = [0; 40];
    input.read_exact(&mut fields[..length.min(40) as usize])?;
    let short = |at| u16::from_le_bytes(number(&fields, at));
    let bits = u32::from(short(14));
    let (tag, used, mask) = match short(0) {
        EXTENSIBLE if length < 40 => return Err(Error::Corrupt(c"the fmt chunk is too short")),
        EXTENSIBLE if fields[26..] != SUBFORMAT => {
            return Err(Error::Unsupported(c"a WAVE subformat of no known codec"))
        }
        EXTENSIBLE => {
            let used = u32::from(short(18));
            let used = if used == 0 || used > bits { bits } else { used };
            (short(24), used, u32::from_le_bytes(number(&fields, 20)))
        }
        tag => (tag, bits, 0),
    };
    let sample = match (tag, bits.div_ceil(8)) {
        (PCM, bytes @ 2..=4) => Sample::Little(bytes as usize),
        (FLOAT, 4) => Sample::Float32,
        (FLOAT, 8) => Sample::Float64,
        (PCM, _) => {
            return Err(Error::Unsupported(
                c"PCM of other than 16 or 24 bits a sample",
            ))
        }
        _ => return Err(Error::Unsupported(c"a WAVE codec other than PCM")),
    };
    let channels = u32::from(short(2));
    sound(
        u32::from_le_bytes(number(&fields, 4)),
        channels,
        used,
        sample,
        if mask.count_ones() == channels {
            mask
        } else {
            0
        },
    )
}

/// The format with its depth in whole bytes, its place still to be found.
fn sound(rate: u32, channels: u32, used: u32, sample: Sample, mask: u32) -> Result<Sound> {
    if rate == 0 || channels == 0 {
        return Err(Error::Corrupt(c"no sample rate or no channels"));
    }
    if channels > MOST_CHANNELS {
        return Err(Error::Unsupported(c"too many channels"));
    }
    Ok(Sound {
        rate,
        channels,
        depth: match sample {
            Sample::Little(4) => used.next_multiple_of(8).max(16),
            _ => sample.bytes() as u32 * 8,
        },
        sample,
        mask,
        start: 0,
        frames: 0,
    })
}

fn aiff(input: &mut Input) -> Result<Sound> {
    let mut head = [0; 12];
    input.seek(0);
    input.read_exact(&mut head)?;
    let compressed = head.ends_with(b"AIFC");
    if !head.starts_with(b"FORM") || !(compressed || head.ends_with(b"AIFF")) {
        return Err(Error::Corrupt(c"not an AIFF file"));
    }
    let mut common = None;
    let mut place = None;
    while let Some((name, length)) = chunk(input, u32::from_be_bytes)? {
        let start = input.position();
        match &name {
            b"COMM" if common.is_none() => {
                common = Some(aiff_format(input, length, compressed)?);
            }
            b"SSND" if place.is_none() => {
                let mut fields = [0; 8];
                input.read_exact(&mut fields)?;
                let offset = 8 + u64::from(u32::from_be_bytes(number(&fields, 0)));
                let bytes = sound_bytes(input, start, length);
                let Some(bytes) = bytes.checked_sub(offset) else {
                    return Err(Error::Corrupt(c"the sound chunk is too short"));
                };
                place = Some((start + offset, bytes));
            }
            _ => {}
        }
        if let (Some(mut sound), Some((start, bytes))) = (common, place) {
            let held = bytes / sound.frame_bytes() as u64;
            sound.start = start;
            // The chunk may hold more than the sound, but it is right when the count is 0 or too large.
            sound.frames = match sound.frames {
                0 => held,
                _ if sound.sample == Sample::Ima4 => held, // writers count its packets in more than one way
                counted => counted.min(held),
            };
            return Ok(sound);
        }
        if !pass(input, start, length) {
            break;
        }
    }
    Err(Error::Corrupt(c"no COMM or no SSND chunk"))
}

/// A COMM chunk, with its count of frames.
fn aiff_format(input: &mut Input, length: u64, compressed: bool) -> Result<Sound> {
    let mut fields = [0; 22];
    let size = if compressed { 22 } else { 18 };
    if length < size as u64 {
        return Err(Error::Corrupt(c"the COMM chunk is too short"));
    }
    input.read_exact(&mut fields[..size])?;
    let bits = u32::from(u16::from_be_bytes(number(&fields, 6)));
    let codec: [u8; 4] = number(&fields, 18);
    let bytes = match bits.div_ceil(8) {
        _ if codec == *b"ima4" => 0, // a size of its own, whatever the header says
        bytes @ 2..=3 => bytes as usize,
        _ => {
            return Err(Error::Unsupported(
                c"PCM of other than 16 or 24 bits a sample",
            ))
        }
    };
    let sample = match &codec {
        _ if !compressed => Sample::Big(bytes),
        b"NONE" | b"twos" => Sample::Big(bytes),
        b"sowt" => Sample::Little(bytes),
        b"ima4" => Sample::Ima4,
        b"in24" => Sample::Big(3), // as macOS writes it
        _ => return Err(Error::Unsupported(c"an AIFF-C codec other than PCM")),
    };
    // An 80-bit float: its sign and exponent, then its mantissa with the bit before the point.
    let exponent = u32::from(u16::from_be_bytes(number(&fields, 8)));
    let mantissa = u64::from_be_bytes(number(&fields, 10));
    let rate = match exponent.checked_sub(16383) {
        Some(power @ 0..=31) => (mantissa >> (63 - power)) as u32,
        _ => 0,
    };
    let channels = u32::from(u16::from_be_bytes(number(&fields, 0)));
    let mut sound = sound(rate, channels, bits, sample, 0)?;
    sound.frames = u32::from_be_bytes(number(&fields, 2)).into();
    Ok(sound)
}

#[cfg(test)]
mod tests;
