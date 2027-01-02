// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use crate::mp4::{self, Span};
use crate::probe::{frame_sync, mpeg_frame_length};
use crate::{Encoding, Input, Result, Source, StreamInfo};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EncoderTrim {
    pub priming: u64,
    pub frames: u64,
    pub padding: Option<u64>,
}

const FIRST_READ: usize = 512;

fn bytes(input: &mut Input, offset: u64, length: usize) -> Result<Option<Vec<u8>>> {
    const BUFFERED: usize = 256;
    let mut out = vec![0; length];
    input.seek(offset);
    let got = if length > BUFFERED {
        input.read_past_the_buffer(&mut out)?
    } else {
        input.read(&mut out)?
    };
    Ok((got == length).then_some(out))
}

fn header(bytes: &[u8], at: usize) -> Option<[u8; 4]> {
    bytes.get(at..at + 4)?.try_into().ok()
}

fn frame_length(bytes: &[u8], at: usize) -> Option<usize> {
    if *bytes.get(at)? != 0xFF {
        return None;
    }
    mpeg_frame_length(&header(bytes, at)?)
}

fn be32(bytes: &[u8], at: usize) -> u32 {
    bytes[at..at + 4]
        .iter()
        .fold(0, |value, &byte| value << 8 | u32::from(byte))
}

fn be64(bytes: &[u8], at: usize) -> u64 {
    u64::from(be32(bytes, at)) << 32 | u64::from(be32(bytes, at + 4))
}

fn le32(bytes: &[u8], at: usize) -> u32 {
    be32(bytes, at).swap_bytes()
}

fn confirmed_mpeg_frame(input: &mut Input, from: u64) -> Result<Option<u64>> {
    const SEARCH: usize = 64 * 1024;
    const LONGEST_FRAME: usize = 2881;
    let left = input.size().saturating_sub(from);
    if left == 0 {
        return Ok(None);
    }
    let length = usize::try_from(left).map_or(SEARCH + LONGEST_FRAME + 4, |left| {
        left.min(SEARCH + LONGEST_FRAME + 4)
    });
    let Some(window) = bytes(input, from, length)? else {
        return Ok(None);
    };
    Ok((0..SEARCH).find_map(|at| {
        let next = header(&window, at + frame_length(&window, at)?)?;
        let first = header(&window, at)?;
        mpeg_frame_length(&next)?;
        (next[1] & 0xFE == first[1] & 0xFE && next[2] & 0x0C == first[2] & 0x0C)
            .then_some(from + at as u64)
    }))
}

fn mpeg_start(input: &mut Input) -> Result<u64> {
    input.refill_by(FIRST_READ);
    input.skip_id3_tags()?;
    let start = input.position();
    if start == 0 || mp4::at::<4>(input, start)?.is_some_and(|found| frame_sync(&found)) {
        return Ok(start);
    }
    Ok(confirmed_mpeg_frame(input, start)?.unwrap_or(start))
}

fn first_frame(input: &mut Input, length: usize) -> Result<Option<Vec<u8>>> {
    let start = mpeg_start(input)?;
    Ok(bytes(input, start, length)?.filter(|frame| frame_sync(&[frame[0], frame[1], 0, 0])))
}

pub fn xing_frames(source: Box<dyn Source>) -> Result<u32> {
    let Some(frame) = first_frame(&mut Input::new(source), 4 + 32 + 12)? else {
        return Ok(0);
    };
    Ok((4..=36)
        .find(|&at| frame[at..at + 4] == *b"Xing")
        .filter(|&at| be32(&frame, at + 4) & 1 != 0)
        .map_or(0, |at| be32(&frame, at + 8)))
}

pub fn vbri_samples(source: Box<dyn Source>) -> Result<u64> {
    let Some(frame) = first_frame(&mut Input::new(source), 36 + 18)? else {
        return Ok(0);
    };
    if frame[36..40] != *b"VBRI" {
        return Ok(0);
    }
    let samples = if (frame[1] >> 3) & 3 == 3 { 1152 } else { 576 };
    Ok(u64::from(be32(&frame, 36 + 14).saturating_sub(1)) * samples)
}

fn sound_end(input: &mut Input) -> Result<u64> {
    let mut end = input.size();
    if end >= 128 && mp4::at(input, end - 128)? == Some(*b"TAG") {
        end -= 128;
    }
    if end >= 32 {
        if let Some(footer) = mp4::at::<32>(input, end - 32)? {
            let header = if le32(&footer, 20) & 0x8000_0000 != 0 {
                32
            } else {
                0
            };
            let size = u64::from(le32(&footer, 12)) + header;
            if footer.starts_with(b"APETAGEX") && size <= end {
                end -= size;
            }
        }
    }
    Ok(end)
}

#[derive(Default)]
struct Walk {
    frames: u64,
    bytes: u64,
    samples: u32,
    varies: bool,
}

impl Walk {
    fn samples_in(&self, bytes: u64) -> u64 {
        if self.frames == 0 || self.bytes == 0 {
            return 0;
        }
        (bytes as f64 * self.frames as f64 / self.bytes as f64 * f64::from(self.samples)) as u64
    }
}

fn walk(input: &mut Input, at: u64, length: usize, end: u64) -> Result<Walk> {
    let mut walk = Walk::default();
    let size = usize::try_from(end - at).map_or(length, |left| left.min(length));
    if size < 8 {
        return Ok(walk);
    }
    let Some(window) = bytes(input, at, size)? else {
        return Ok(walk);
    };
    let confirmed = |at: usize| {
        frame_length(&window, at).is_some_and(|length| {
            at + length + 4 <= size && frame_length(&window, at + length).is_some()
        })
    };
    let mut at = (0..size - 7).find(|&at| confirmed(at)).unwrap_or(size - 7);
    let mut first = None;
    while let Some(found) = header(&window, at) {
        let Some(length) = mpeg_frame_length(&found).filter(|length| at + length <= size) else {
            break;
        };
        let bitrate = found[2] >> 4;
        walk.varies |= bitrate != *first.get_or_insert(bitrate);
        let (version, layer) = ((found[1] >> 3) & 3, 4 - ((found[1] >> 1) & 3));
        walk.samples = match layer {
            1 => 384,
            3 if version != 3 => 576,
            _ => 1152,
        };
        walk.frames += 1;
        walk.bytes += length as u64;
        at += length;
    }
    Ok(walk)
}

pub fn headerless_samples(source: Box<dyn Source>) -> Result<u64> {
    const WINDOWS: u64 = 8;
    let input = &mut Input::new(source);
    let (start, end) = (mpeg_start(input)?, sound_end(input)?);
    if end <= start {
        return Ok(0);
    }
    let sound = end - start;
    let head = walk(input, start, 32 * 1024, end)?;
    if !head.varies {
        return Ok(head.samples_in(sound));
    }
    let mut all = Walk::default();
    for window in 0..WINDOWS {
        let at = start + sound.wrapping_mul(window) / WINDOWS;
        let part = walk(input, at, 16 * 1024, end)?;
        all.frames += part.frames;
        all.bytes += part.bytes;
        if part.samples != 0 {
            all.samples = part.samples;
        }
    }
    Ok(all.samples_in(sound))
}

fn rescaled(value: u64, to: u32, from: u32) -> Option<u64> {
    let (to, from) = (u64::from(to), u64::from(from));
    (value <= (u64::MAX - from / 2) / to).then(|| (value * to + from / 2) / from)
}

fn edit_trim(
    input: &mut Input,
    movie: Span,
    track: Span,
    media: Span,
    sample_rate: u32,
) -> Result<Option<EncoderTrim>> {
    let movie_scale = mp4::time_scale(input, movie, b"mvhd")?;
    let media_scale = mp4::time_scale(input, media, b"mdhd")?;
    let (Some(movie_scale), Some(media_scale), Some(list)) = (
        movie_scale,
        media_scale,
        mp4::find_path(input, track, &[b"edts", b"elst"])?,
    ) else {
        return Ok(None);
    };
    let Some(head) = mp4::at::<8>(input, list.start)? else {
        return Ok(None);
    };
    let wide = head[0] == 1;
    let entry_size = if wide { 20 } else { 12 };
    let room = (list.end - list.start).saturating_sub(8) / entry_size as u64;
    let count = u64::from(be32(&head, 4)).min(room);
    let mut trim = None;
    for entry in 0..count {
        let at = list.start + 8 + entry * entry_size as u64;
        let Some(edit) = bytes(input, at, entry_size)? else {
            return Ok(None);
        };
        let (duration, media_time) = if wide {
            (be64(&edit, 0), be64(&edit, 8) as i64)
        } else {
            (u64::from(be32(&edit, 0)), i64::from(be32(&edit, 4) as i32))
        };
        if media_time == -1 {
            continue;
        }
        let (None, Ok(media_time)) = (trim, u64::try_from(media_time)) else {
            return Ok(None);
        };
        let (Some(priming), Some(frames)) = (
            rescaled(media_time, sample_rate, media_scale),
            rescaled(duration, sample_rate, movie_scale),
        ) else {
            return Ok(None);
        };
        trim = Some(EncoderTrim {
            priming,
            frames,
            padding: None,
        });
    }
    Ok(trim)
}

fn hex_field(text: &mut &[u8]) -> Option<u64> {
    let blank = |byte: &u8| matches!(byte, b' ' | b'\t'..=b'\r');
    let mut rest = &text[text.iter().take_while(|byte| blank(byte)).count()..];
    let negative = rest.first() == Some(&b'-');
    if negative || rest.first() == Some(&b'+') {
        rest = &rest[1..];
    }
    let prefixed =
        rest.len() > 2 && rest[0] == b'0' && rest[1] | 0x20 == b'x' && rest[2].is_ascii_hexdigit();
    if prefixed {
        rest = &rest[2..];
    }
    let digits = rest
        .iter()
        .take_while(|byte| byte.is_ascii_hexdigit())
        .count();
    let value = rest[..digits].iter().try_fold(0u64, |value, &byte| {
        let digit = char::from(byte).to_digit(16)?;
        (value >> 60 == 0).then_some(value << 4 | u64::from(digit))
    })?;
    *text = &rest[digits..];
    (digits > 0).then_some(if negative {
        value.wrapping_neg()
    } else {
        value
    })
}

fn itunes_trim(input: &mut Input, movie: Span) -> Result<Option<EncoderTrim>> {
    let Some(meta) = mp4::find_path(input, movie, &[b"udta", b"meta"])? else {
        return Ok(None);
    };
    let items = Span {
        start: meta.start + 4,
        end: meta.end,
    };
    let Some(mut list) = mp4::find_box(input, items, b"ilst")? else {
        return Ok(None);
    };
    while let Some(item) = mp4::find_box(input, list, b"----")? {
        list.start = item.end;
        let (Some(name), Some(data)) = (
            mp4::find_box(input, item, b"name")?,
            mp4::find_box(input, item, b"data")?,
        ) else {
            continue;
        };
        let length = data.end - data.start;
        if name.end - name.start != 4 + 8
            || length > 512
            || mp4::at(input, name.start + 4)? != Some(*b"iTunSMPB")
        {
            continue;
        }
        if length <= 8 {
            return Ok(None);
        }
        let Some(text) = bytes(input, data.start, length as usize)? else {
            return Ok(None);
        };
        let mut fields = &text[8..];
        let mut field = || hex_field(&mut fields);
        return Ok(match (field(), field(), field(), field()) {
            (Some(_), Some(priming), Some(padding), Some(frames)) if frames != 0 => {
                Some(EncoderTrim {
                    priming,
                    frames,
                    padding: Some(padding),
                })
            }
            _ => None,
        });
    }
    Ok(None)
}

pub fn mp4_encoder_trim(source: Box<dyn Source>, sample_rate: u32) -> Result<Option<EncoderTrim>> {
    let input = &mut Input::new(source);
    let named = mp4::at::<8>(input, 0)?.is_some_and(|head| head.ends_with(b"ftyp"));
    if sample_rate == 0 || !named {
        return Ok(None);
    }
    let Some(movie) = mp4::movie(input)? else {
        return Ok(None);
    };
    if let Some((track, media)) = mp4::sound_track(input, movie)? {
        if let Some(trim) = edit_trim(input, movie, track, media, sample_rate)? {
            return Ok(Some(trim));
        }
    }
    itunes_trim(input, movie)
}

pub fn flac_stream_info(source: Box<dyn Source>) -> Result<Option<StreamInfo>> {
    let input = &mut Input::new(source);
    if input.size() < 10 {
        return Ok(None);
    }
    input.refill_by(FIRST_READ);
    input.skip_id3_tags()?;
    let start = input.position();
    let Some(head) = mp4::at::<42>(input, start)? else {
        return Ok(None);
    };
    if !head.starts_with(b"fLaC") || head[4] & 0x7F != 0 || head[5..8] != [0, 0, 34] {
        return Ok(None);
    }
    let packed = be64(&head, 8 + 10);
    let md5: [u8; 16] = std::array::from_fn(|byte| head[8 + 18 + byte]);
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
    Ok((info.sample_rate != 0 && info.bits_per_sample >= 4).then_some(info))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hex_fields_are_read_as_a_stream_reads_them() {
        let mut text: &[u8] = b" 00000000 00000840 0x1C0\t-1 +ff zz";
        let mut field = || hex_field(&mut text);
        assert_eq!(field(), Some(0));
        assert_eq!(field(), Some(0x840));
        assert_eq!(field(), Some(0x1C0));
        assert_eq!(field(), Some(u64::MAX));
        assert_eq!(field(), Some(0xFF));
        assert_eq!(field(), None);
        assert_eq!(hex_field(&mut &b" 10000000000000000"[..]), None);
        assert_eq!(hex_field(&mut &b"FFFFFFFFFFFFFFFF"[..]), Some(u64::MAX));
        assert_eq!(hex_field(&mut &b""[..]), None);
    }
}
