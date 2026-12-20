// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! An MP3 file: its frames between the tags, the length its Xing, Info or VBRI header declares, and the encoder delay
//! and padding of a LAME tag, which mpg123 trims as `Trimmed` does here.

use super::{Decoder, Header, Version, RESERVOIR};
use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo, Trimmed};

/// The samples every decoder lags behind the encoder, which a LAME tag's delay leaves out.
const DECODER_DELAY: u64 = 529;
/// How far past a damaged spot the next frame is looked for.
const RESYNC: u64 = 64 * 1024;

pub fn open(source: Box<dyn Source>) -> Result<Box<dyn Stream>> {
    let (stream, trim) = Mp3::open(source)?;
    Ok(match trim {
        Some((delay, frames)) => Box::new(Trimmed::new(stream, delay, frames)?),
        None => Box::new(stream),
    })
}

/// The samples to skip at the start and the length that follows, if known.
type Trim = (u64, Option<u64>);

pub struct Mp3 {
    input: Input,
    info: StreamInfo,
    first: Header,
    /// Where the audio starts, after the tags and a Xing, Info or VBRI frame, and where it ends, before an ID3v1 tag
    /// or an APE tag.
    start: u64,
    end: u64,
    /// The offsets of the frames found so far, in order.
    frames: Vec<u64>,
    decoder: Decoder,
    /// The next frame to decode, by its number.
    next: usize,
    pending: Vec<f32>,
    taken: usize,
    frame: Vec<u8>,
}

impl Mp3 {
    /// The stream and, from a LAME tag, the samples to skip at its start and the length that follows, if known.
    fn open(source: Box<dyn Source>) -> Result<(Self, Option<Trim>)> {
        let mut input = Input::new(source);
        let end = sound_end(&mut input)?;
        input.skip_id3_tags()?;
        let start = input.position();
        let mut stream = Self {
            input,
            info: StreamInfo {
                sample_rate: 0,
                channels: 0,
                bits_per_sample: 0,
                encoding: Encoding::Float,
                frames: None,
                channel_mask: 0,
                md5: None,
            },
            first: Header::parse([0xFF, 0xFB, 0x90, 0x00]).ok_or(Error::Io)?,
            start,
            end,
            frames: Vec::new(),
            decoder: Decoder::new(),
            next: 0,
            pending: Vec::new(),
            taken: 0,
            frame: Vec::new(),
        };
        let (at, first) = stream
            .find(start, None)?
            .ok_or(Error::Unsupported(c"no MPEG audio frame in the file"))?;
        if first.bitrate == 0 {
            return Err(Error::Unsupported(c"free-format MP3 is not supported"));
        }
        stream.first = first;
        stream.info.sample_rate = first.sample_rate;
        stream.info.channels = first.channels() as u32;
        let samples = first.samples() as u64;
        let mut trim = None;
        stream.load(at, first.length())?;
        match lengths(&stream.frame, &first) {
            Some(tag) => {
                // Only a file that holds the bytes its header counts, no more and no fewer, holds the frames it
                // counts; any other plays to its end.
                if tag.bytes == Some(stream.end - at) {
                    stream.info.frames = tag.frames.map(|frames| frames * samples);
                }
                if let Some((delay, padding)) = tag.trim {
                    let length = stream
                        .info
                        .frames
                        .map(|all| all.saturating_sub(delay + padding));
                    trim = Some((delay + DECODER_DELAY, length));
                }
                stream.start = at + first.length() as u64;
            }
            None => stream.frames.push(at),
        }
        Ok((stream, trim))
    }

    /// The first frame at or after `at` that the next one, or the end of the audio, confirms; `like`, if given, is a
    /// header whose version, layer, rate and channels it must share.
    fn find(&mut self, at: u64, like: Option<&Header>) -> Result<Option<(u64, Header)>> {
        let mut at = at;
        let stop = self.end.min(at.saturating_add(RESYNC));
        while at + 4 <= stop {
            if let Some(h) = self.header(at, like)? {
                let next = at + h.length() as u64;
                if h.bitrate != 0 && (next + 4 > self.end || self.header(next, Some(&h))?.is_some())
                {
                    return Ok(Some((at, h)));
                }
            }
            at += 1;
        }
        Ok(None)
    }

    /// The header at `at` if it is one like `like` and its frame ends before the audio does.
    fn header(&mut self, at: u64, like: Option<&Header>) -> Result<Option<Header>> {
        self.input.seek(at);
        let bytes = self.input.peek(4)?;
        let Some(h) = bytes.first_chunk().and_then(|&b| Header::parse(b)) else {
            return Ok(None);
        };
        let alike = like.is_none_or(|l| {
            l.version == h.version && l.sample_rate == h.sample_rate && l.channels() == h.channels()
        });
        Ok((alike && at + h.length() as u64 <= self.end).then_some(h))
    }

    fn load(&mut self, at: u64, length: usize) -> Result<()> {
        self.frame.resize(length, 0);
        self.input.seek(at);
        self.input.read_exact(&mut self.frame)
    }

    /// Indexes frames up to the one numbered `n`; false if the audio ends before it.
    fn locate(&mut self, n: usize) -> Result<bool> {
        let first = self.first;
        while self.frames.len() <= n {
            let found = match self.frames.last() {
                None => self.find(self.start, Some(&first))?,
                Some(&last) => {
                    let h = self.header(last, None)?.ok_or(Error::Io)?;
                    let next = last + h.length() as u64;
                    match self.header(next, Some(&first))? {
                        Some(h) => Some((next, h)),
                        None => self.find(next, Some(&first))?,
                    }
                }
            };
            match found {
                Some((at, _)) => self.frames.push(at),
                None => return Ok(false),
            }
        }
        Ok(true)
    }

    /// Reads the frame numbered `n` into `self.frame`; false past the last one.
    fn frame(&mut self, n: usize) -> Result<bool> {
        if !self.locate(n)? {
            return Ok(false);
        }
        let at = self.frames[n];
        let h = self.header(at, None)?.ok_or(Error::Io)?;
        self.load(at, h.length())?;
        Ok(true)
    }

    fn samples_per_frame(&self) -> usize {
        self.first.samples()
    }
}

impl Stream for Mp3 {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, _out: &mut [i32]) -> Result<usize> {
        Err(Error::Unsupported(c"MP3 decodes to float samples"))
    }

    fn read_float(&mut self, out: &mut [f32]) -> Result<usize> {
        if self.taken == self.pending.len() {
            self.pending.clear();
            self.taken = 0;
            if !self.frame(self.next)? {
                return Ok(0);
            }
            self.next += 1;
            let result = self.decoder.decode(&self.frame, &mut self.pending);
            if result.is_err() {
                self.pending.clear();
            }
            result?;
        }
        let count = (self.pending.len() - self.taken).min(out.len());
        out[..count].copy_from_slice(&self.pending[self.taken..self.taken + count]);
        self.taken += count;
        Ok(count / self.info.channels as usize)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        let per_frame = self.samples_per_frame() as u64;
        let target = usize::try_from(frame / per_frame).map_err(|_| Error::PastEnd)?;
        if !self.locate(target)? {
            return Err(Error::PastEnd);
        }
        // The overlap and the synthesis filter hold two granules; the reservoir reaches back up to 511 bytes.
        let preroll = if self.first.version == Version::Mpeg1 {
            1
        } else {
            2
        };
        let decode_from = target.saturating_sub(preroll);
        let mut prime_from = decode_from;
        let mut primed = 0;
        while prime_from > 0 && primed < RESERVOIR {
            prime_from -= 1;
            primed += (self.frames[prime_from + 1] - self.frames[prime_from]) as usize
                - self.first.static_bytes();
        }
        self.decoder.reset();
        for n in prime_from..decode_from {
            self.frame(n)?;
            self.decoder.prime(&self.frame);
        }
        let mut scratch = Vec::new();
        for n in decode_from..target {
            self.frame(n)?;
            scratch.clear();
            // A damaged frame before the target only leaves the filters as a decode from the start would.
            let _ = self.decoder.decode(&self.frame, &mut scratch);
        }
        self.next = target;
        self.pending.clear();
        self.taken = 0;
        let skip = (frame % per_frame) as usize * self.info.channels as usize;
        if skip > 0 {
            self.frame(target)?;
            self.next += 1;
            self.decoder.decode(&self.frame, &mut self.pending)?;
            self.taken = skip.min(self.pending.len());
        }
        Ok(())
    }
}

/// What a Xing, Info or VBRI header declares.
struct Lengths {
    /// Audio frames, the header's own not counted, and the bytes of all frames, the header's counted.
    frames: Option<u64>,
    bytes: Option<u64>,
    /// A LAME tag's encoder delay and padding.
    trim: Option<(u64, u64)>,
}

/// The header in the frame `frame`, which then holds no audio.
fn lengths(frame: &[u8], h: &Header) -> Option<Lengths> {
    let side = h.static_bytes();
    let be32 = |at: usize| {
        frame
            .get(at..at + 4)
            .map(|b| u64::from(u32::from_be_bytes([b[0], b[1], b[2], b[3]])))
    };
    // What a VBRI header counts varies: the file is measured as it plays.
    if frame.get(36..40) == Some(b"VBRI") {
        return Some(Lengths {
            frames: None,
            bytes: None,
            trim: None,
        });
    }
    // LAME leaves the CRC out of where it puts the tag.
    let side = [side - if h.crc { 2 } else { 0 }, side]
        .into_iter()
        .find(|&at| matches!(frame.get(at..at + 4), Some(b"Xing" | b"Info")))?;
    let flags = be32(side + 4)?;
    let mut at = side + 8;
    let mut frames = None;
    let mut bytes = None;
    if flags & 1 != 0 {
        frames = be32(at);
        at += 4;
    }
    if flags & 2 != 0 {
        bytes = be32(at);
        at += 4;
    }
    for (flag, size) in [(4, 100), (8, 4)] {
        if flags & flag != 0 {
            at += size;
        }
    }
    // The LAME tag: a 9-byte encoder name, then 12 bits of delay and 12 of padding 21 bytes in.
    let trim = frame
        .get(at..at + 24)
        .filter(|lame| {
            lame.starts_with(b"LAME") || lame.starts_with(b"Lavc") || lame.starts_with(b"Lavf")
        })
        .map(|lame| {
            let bits = u32::from_be_bytes([0, lame[21], lame[22], lame[23]]);
            (u64::from(bits >> 12), u64::from(bits & 0xFFF))
        });
    Some(Lengths {
        frames,
        bytes,
        trim,
    })
}

/// The end of the audio: before an ID3v1 tag and an APEv2 tag after it.
fn sound_end(input: &mut Input) -> Result<u64> {
    let mut end = input.size();
    let mut tail = [0u8; 32];
    if end >= 128 {
        input.seek(end - 128);
        input.read_exact(&mut tail[..3])?;
        if &tail[..3] == b"TAG" {
            end -= 128;
        }
    }
    if end >= 32 {
        input.seek(end - 32);
        input.read_exact(&mut tail)?;
        if &tail[..8] == b"APETAGEX" {
            let le32 = |at: usize| {
                u64::from(u32::from_le_bytes([
                    tail[at],
                    tail[at + 1],
                    tail[at + 2],
                    tail[at + 3],
                ]))
            };
            let size = le32(12) + if le32(20) & 0x8000_0000 != 0 { 32 } else { 0 };
            end = end.saturating_sub(size);
        }
    }
    Ok(end)
}
