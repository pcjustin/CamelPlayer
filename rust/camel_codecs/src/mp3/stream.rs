// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! An MP3 file: its frames between the tags, the length its Xing, Info or VBRI header declares, and the encoder delay
//! and padding of a LAME tag, which mpg123 trims as `Trimmed` does here.

use super::{Decoder, Header, Version, RESERVOIR};
use crate::input::id3_length;
use crate::{Encoding, Error, Input, Result, Source, Stream, StreamInfo, Trimmed};

/// The samples every decoder lags behind the encoder, which a LAME tag's delay leaves out.
const DECODER_DELAY: u64 = 529;
/// How far past a damaged spot the next frame is looked for.
const RESYNC: u64 = 64 * 1024;
const LARGEST_GAP: u64 = 16 * 1024 * 1024;

pub fn open(source: Box<dyn Source>) -> Result<Box<dyn Stream>> {
    let (stream, trim) = Mp3::open(source)?;
    Ok(match trim {
        Some((delay, frames)) => Box::new(Trimmed::new(stream, delay, frames)?),
        None => Box::new(stream),
    })
}

/// The samples to skip at the start and the length that follows, if known.
type Trim = (u64, Option<u64>);

/// How many frames apart the index keeps their offsets.
const STRIDE: usize = 16;
/// How far past the frames known a frame of a constant bitrate stream is looked for where the bitrate puts it.
const JUMP: usize = 64;
/// The most a walk through the frames reads at once.
const WALK: u64 = 1 << 20;

pub struct Mp3 {
    input: Input,
    info: StreamInfo,
    first: Header,
    /// Where the audio starts, after the tags and a Xing, Info or VBRI frame, and where it ends, before an ID3v1 tag
    /// or an APE tag.
    start: u64,
    end: u64,
    /// Where a frame begun before `end` must end: as mpg123 has it, a frame cut short by the tags, or by an APE tag
    /// that miscounts its size, runs into them.
    limit: u64,
    /// The offsets of every STRIDE-th frame found so far, in order, of how many were found, and of one of them.
    frames: Vec<u64>,
    found: usize,
    cursor: (usize, u64),
    decoder: Box<Decoder>,
    /// The next frame to decode, by its number.
    next: usize,
    pending: Vec<f32>,
    taken: usize,
    frame: Vec<u8>,
    /// For a file whose header counts its frames but not its bytes: how many frames it counts, the decoded frame
    /// its LAME padding starts at, which ends the audio, as mpg123 has it, if no frame follows the counted ones,
    /// and whether none was found to.
    padded: Option<(usize, u64, bool)>,
    /// Whether every frame has the first's bitrate, as far as where the bitrate puts frames confirms; unknown until
    /// a frame far ahead is wanted.
    constant: Option<bool>,
    damage: Vec<u64>,
    /// Where the last stretch of silence given for damage ends.
    damaged_to: Option<u64>,
    follows: Option<u64>,
    frames_lost: bool,
    /// Whether `frame` stands for one lost to its header.
    stands_in: bool,
    /// The last stretch without a frame, up to the frame behind it.
    gap: (u64, u64),
}

impl Mp3 {
    /// The stream and, from a LAME tag, the samples to skip at its start and the length that follows, if known.
    fn open(source: Box<dyn Source>) -> Result<(Self, Option<Trim>)> {
        let mut input = Input::new(source);
        let end = sound_end(&mut input)?;
        let limit = input.size();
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
            limit,
            frames: Vec::new(),
            found: 0,
            cursor: (0, 0),
            decoder: Box::default(),
            next: 0,
            pending: Vec::new(),
            taken: 0,
            frame: Vec::new(),
            padded: None,
            constant: None,
            damage: Vec::new(),
            damaged_to: None,
            follows: None,
            frames_lost: false,
            stands_in: false,
            gap: (0, 0),
        };
        let (at, first) = stream
            .find(start, None, RESYNC)?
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
                    if length.is_none() {
                        stream.padded = tag.frames.and_then(|frames| {
                            Some((
                                usize::try_from(frames).ok()?,
                                (frames * samples + DECODER_DELAY).checked_sub(padding)?,
                                false,
                            ))
                        });
                    }
                }
                stream.start = at + first.length() as u64;
            }
            None => {
                stream.frames.push(at);
                stream.found = 1;
                stream.cursor = (0, at);
            }
        }
        Ok((stream, trim))
    }

    /// The first frame at or after `at` that the next one, or the end of the audio, confirms; `like`, if given, is a
    /// header whose version, layer, rate and channels it must share.
    fn find(
        &mut self,
        at: u64,
        like: Option<&Header>,
        within: u64,
    ) -> Result<Option<(u64, Header)>> {
        let mut at = at;
        let stop = self.end.min(at.saturating_add(within));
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
        Ok((alike && at < self.end && at + h.length() as u64 <= self.limit).then_some(h))
    }

    fn past_tags(&mut self, mut at: u64) -> Result<u64> {
        loop {
            self.input.seek(at);
            let tag = self.input.peek(20)?;
            if tag.starts_with(b"TAG") {
                at += 128;
            } else if tag.len() >= 20 && tag.starts_with(b"ID3") {
                at += id3_length(tag);
            } else if tag.len() >= 20 && tag.starts_with(b"APETAGEX") {
                at += 32 + u64::from(u32::from_le_bytes([tag[12], tag[13], tag[14], tag[15]]));
            } else {
                return Ok(at);
            }
        }
    }

    fn another_stream_at(&mut self, at: u64) -> Result<bool> {
        let Some(h) = self.header(at, None)? else {
            return Ok(false);
        };
        Ok(self.header(at + h.length() as u64, Some(&h))?.is_some())
    }

    fn follow(&mut self, at: u64, length: usize) -> Result<()> {
        self.frames_lost = false;
        if std::mem::take(&mut self.stands_in) {
            self.decoder.forget_main_data();
        } else if let Some(end) = self.follows.filter(|&end| end != at) {
            self.decoder.forget_main_data();
            let behind_tags = self.past_tags(end)?;
            self.frames_lost = behind_tags != at && !self.another_stream_at(behind_tags)?;
        }
        self.follows = Some(at + length as u64);
        Ok(())
    }

    fn load(&mut self, at: u64, length: usize) -> Result<()> {
        self.frame.resize(length, 0);
        self.input.seek(at);
        self.input.read_exact(&mut self.frame)
    }

    /// The header of the frame the walk put at `at`; None where it is one lost to its header, whose bytes are there.
    fn sound(&mut self, at: u64) -> Result<Option<Header>> {
        let first = self.first;
        Ok(self.header(at, Some(&first))?.filter(|h| h.bitrate != 0))
    }

    /// Loads in place of the lost frame at `at` one that says nothing.
    fn stand_in(&mut self, at: u64) -> Result<()> {
        self.load(self.frames[0], 4)?;
        self.frame[1] |= 1; // no CRC
        self.frame[2] &= !2; // no padding
        self.frame.resize(self.plain(), 0);
        self.decoder.forget_main_data();
        self.follows = Some(at + self.plain() as u64);
        self.frames_lost = true;
        self.stands_in = true;
        Ok(())
    }

    fn plain(&self) -> usize {
        self.first.length() - usize::from(self.first.padding)
    }

    /// The frame after the one at `at`, or the first. In a stream of constant bitrate a frame lost to its header keeps
    /// its place, where the bitrate puts it.
    fn after(&mut self, at: Option<u64>) -> Result<Option<u64>> {
        let first = self.first;
        let found = match at {
            None => self.find(self.start, Some(&first), RESYNC)?,
            Some(last) => {
                let length = self.sound(last)?.map_or(self.plain(), |h| h.length());
                let next = last + length as u64;
                if self.sound(next)?.is_some() {
                    return Ok(Some(next));
                }
                if (self.gap.0..self.gap.1).contains(&last) && next > self.gap.1 {
                    return Ok(Some(self.gap.1));
                }
                if !(self.gap.0..=self.gap.1).contains(&next) {
                    let behind_tags = self.past_tags(next)?;
                    let Some((at, _)) = self.find(behind_tags, Some(&first), LARGEST_GAP)? else {
                        self.end = self.end.min(next);
                        return Ok(None);
                    };
                    self.gap = (behind_tags, at);
                }
                let (from, to) = self.gap;
                let lost = from <= next && to - next >= self.plain() as u64 / 2;
                return Ok(Some(if lost && self.constant()? { next } else { to }));
            }
        };
        Ok(found.map(|(at, _)| at))
    }

    /// The offset of the frame numbered `n`, found from the nearest one known before it; None if the audio ends
    /// before it.
    fn offset(&mut self, n: usize) -> Result<Option<u64>> {
        if self.found == 0 {
            let Some(at) = self.after(None)? else {
                return Ok(None);
            };
            self.frames.push(at);
            self.found = 1;
            self.cursor = (0, at);
        }
        let checkpoint = (n / STRIDE).min(self.frames.len() - 1);
        let (mut k, mut at) = (checkpoint * STRIDE, self.frames[checkpoint]);
        if (k + 1..=n).contains(&self.cursor.0) {
            (k, at) = self.cursor;
        }
        if n >= k + JUMP && self.constant()? {
            if let Some(at) = self.placed(n)? {
                self.cursor = (n, at);
                return Ok(Some(at));
            }
        }
        while k < n {
            // A long walk reads on in large requests, each a round trip to a NAS, sized by the frames so far.
            if n - k > JUMP {
                let per_frame = if k > 0 {
                    (at - self.frames[0]) / k as u64
                } else {
                    self.first.length() as u64
                };
                self.input
                    .read_ahead((per_frame * (n - k) as u64).min(WALK) as usize);
            }
            let Some(next) = self.after(Some(at))? else {
                return Ok(None);
            };
            (k, at) = (k + 1, next);
            if k == self.found {
                self.found += 1;
                if k % STRIDE == 0 {
                    self.frames.push(at);
                }
            }
        }
        self.cursor = (k, at);
        Ok(Some(at))
    }

    /// Frame `n` of a constant bitrate stream, where the bitrate puts it after the first frame, if a frame of that
    /// bitrate begins there and the next two, or the end of the audio, follow. Its padding may come at any frame or
    /// none, so it may be one byte further, or as far as no or every frame padded puts it.
    fn placed(&mut self, n: usize) -> Result<Option<u64>> {
        let at = self.frames[0];
        let Some(first) = self.header(at, None)? else {
            return Ok(None);
        };
        let bits = n as u128 * first.samples() as u128 * u128::from(first.bitrate) * 1000;
        let Ok(exact) = u64::try_from(bits / (8 * u128::from(first.sample_rate))) else {
            return Ok(None);
        };
        let plain = first.length() as u64 - u64::from(first.padding);
        let n = n as u64;
        'places: for place in [exact, exact + 1, n * plain, n * (plain + 1)] {
            let mut next = at + place;
            for confirmed in 0..3 {
                if confirmed > 0 && next >= self.end {
                    break;
                }
                match self.header(next, Some(&first))? {
                    Some(h) if h.bitrate == first.bitrate => next += h.length() as u64,
                    _ => continue 'places,
                }
            }
            return Ok(Some(at + place));
        }
        Ok(None)
    }

    /// Whether the last frame ends where the bitrate puts it, and the frame halfway is where it puts that: a stream
    /// of varying bitrate that holds both is not likely.
    fn constant(&mut self) -> Result<bool> {
        if let Some(constant) = self.constant {
            return Ok(constant);
        }
        let at = self.frames[0];
        let mut constant = false;
        if let Some(first) = self.header(at, None)? {
            let per_frame = first.samples() as u64 * u64::from(first.bitrate) * 1000;
            let frames = (self.end - at) * 8 * u64::from(first.sample_rate) / per_frame.max(1);
            for last in [frames.saturating_sub(1), frames] {
                let last = usize::try_from(last).unwrap_or(usize::MAX);
                if let Some(place) = self.placed(last)? {
                    let length = self.header(place, None)?.map_or(0, |h| h.length() as u64);
                    if place + length == self.end && self.placed(last / 2)?.is_some() {
                        constant = true;
                        break;
                    }
                }
            }
        }
        self.constant = Some(constant);
        Ok(constant)
    }

    /// Reads the frame numbered `n` into `self.frame`; false past the last one.
    fn frame(&mut self, n: usize) -> Result<bool> {
        let Some(at) = self.offset(n)? else {
            return Ok(false);
        };
        let Some(h) = self.sound(at)? else {
            self.stand_in(at)?;
            return Ok(true);
        };
        self.load(at, h.length())?;
        self.follow(at, h.length())?;
        Ok(true)
    }

    /// Cuts the padding off frame `n`, just decoded into `pending`, when no frame follows the counted ones.
    fn cut(&mut self, n: usize) -> Result<()> {
        let Some((count, end, exact)) = self.padded else {
            return Ok(());
        };
        let per_frame = self.samples_per_frame() as u64;
        let first = n as u64 * per_frame;
        if first + per_frame <= end {
            return Ok(());
        }
        if !exact {
            if self.offset(count)?.is_some() {
                self.padded = None;
                return Ok(());
            }
            self.padded = Some((count, end, true));
        }
        let keep = end.saturating_sub(first) as usize * self.info.channels as usize;
        self.pending.truncate(keep);
        Ok(())
    }

    fn samples_per_frame(&self) -> usize {
        self.first.samples()
    }

    /// Notes frame `n` where it was damaged.
    fn noted(&mut self, n: usize) {
        if !self.decoder.damaged && !self.frames_lost {
            return;
        }
        let per_frame = self.samples_per_frame() as u64;
        let first = n as u64 * per_frame;
        if self.damaged_to != Some(first) {
            if let Err(at) = self.damage.binary_search(&first) {
                self.damage.insert(at, first);
            }
        }
        self.damaged_to = Some(first + per_frame);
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
        let mut filled = 0;
        while filled < out.len() {
            if self.taken == self.pending.len() {
                self.pending.clear();
                self.taken = 0;
                // What is filled goes first; a frame that fails fails again, before it touches the decoder.
                match self.frame(self.next) {
                    Ok(true) => {}
                    Ok(false) => break,
                    Err(error) if filled == 0 => return Err(error),
                    Err(_) => break,
                }
                if let Err(error) = self.decoder.decode(&self.frame, &mut self.pending) {
                    self.pending.clear();
                    if filled == 0 {
                        self.next += 1;
                        return Err(error);
                    }
                    break;
                }
                self.noted(self.next);
                self.cut(self.next)?;
                self.next += 1;
            }
            let count = (self.pending.len() - self.taken).min(out.len() - filled);
            out[filled..filled + count]
                .copy_from_slice(&self.pending[self.taken..self.taken + count]);
            self.taken += count;
            filled += count;
        }
        Ok(filled / self.info.channels as usize)
    }

    fn damage(&self) -> Vec<u64> {
        self.damage.clone()
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        let per_frame = self.samples_per_frame() as u64;
        let target = usize::try_from(frame / per_frame).map_err(|_| Error::PastEnd)?;
        if self.offset(target)?.is_none() {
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
            let from = self.offset(prime_from)?.ok_or(Error::Io)?;
            let to = self.offset(prime_from + 1)?.ok_or(Error::Io)?;
            primed += ((to - from) as usize).saturating_sub(self.first.static_bytes());
        }
        self.decoder.reset();
        self.follows = None;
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
            self.noted(target);
            self.cut(target)?;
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
    // The LAME tag: a 9-byte encoder name, then 12 bits of delay and 12 of padding 21 bytes in, and 34 bytes in
    // the CRC-16 of the frame before it, which other encoders' tags carry too.
    let trim = frame
        .get(at..at + 36)
        .filter(|lame| {
            lame[..4].eq_ignore_ascii_case(b"LAME")
                || lame.starts_with(b"Lavc")
                || lame.starts_with(b"Lavf")
                || crc16(&frame[..at + 34]) == u16::from_be_bytes([lame[34], lame[35]])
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

fn crc16(bytes: &[u8]) -> u16 {
    bytes.iter().fold(0, |crc, &byte| {
        (0..8).fold(crc ^ u16::from(byte), |crc, _| {
            (crc >> 1) ^ if crc & 1 != 0 { 0xA001 } else { 0 }
        })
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

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::Arc;

    struct Counted(Vec<u8>, Arc<AtomicUsize>);

    impl Source for Counted {
        fn size(&self) -> u64 {
            self.0.len() as u64
        }

        fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
            self.1.fetch_add(1, Ordering::Relaxed);
            let rest = self.0.get(offset as usize..).unwrap_or_default();
            let count = rest.len().min(out.len());
            out[..count].copy_from_slice(&rest[..count]);
            Ok(count)
        }
    }

    #[test]
    fn the_middle_of_a_varying_bitrate_file_is_found_in_few_reads() {
        // MPEG-1 layer III at 44.1 kHz, 128 and 256 kbit/s in turn, so no bitrate places the frames.
        let mut file = Vec::new();
        for n in 0..4000 {
            let (index, bitrate) = if n % 2 == 0 { (0x9, 128) } else { (0xD, 256) };
            let start = file.len();
            file.extend_from_slice(&[0xFF, 0xFB, index << 4, 0x44]);
            file.resize(start + 144 * bitrate * 1000 / 44100, 0);
        }
        let reads = Arc::new(AtomicUsize::new(0));
        let (mut mp3, _) = Mp3::open(Box::new(Counted(file, reads.clone()))).unwrap();
        reads.store(0, Ordering::Relaxed);
        assert!(mp3.offset(2000).unwrap().is_some());
        // Five look at the end and the middle for a constant bitrate.
        assert!(
            reads.load(Ordering::Relaxed) <= 8,
            "{} reads",
            reads.load(Ordering::Relaxed)
        );
    }
}
