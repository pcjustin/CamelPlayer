// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! Which format a file holds, by its contents alone.

use crate::{Error, Format, Input, Source};

/// Why a file has no format to play.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Refused {
    /// The file could not be read to the point of knowing.
    Read(Error),
    /// A file known not to play, with the reason for the log.
    Unsupported(String),
}

impl From<Error> for Refused {
    fn from(error: Error) -> Self {
        Self::Read(error)
    }
}

type Result<T> = std::result::Result<T, Refused>;

fn unsupported<T>(why: impl Into<String>) -> Result<T> {
    Err(Refused::Unsupported(why.into()))
}

/// `None` for a file no rule here knows.
pub fn probe(source: Box<dyn Source>) -> Result<Option<Format>> {
    let mut file = File(Input::new(source));
    let Some(head) = file.at::<12>(0)? else {
        return unsupported("file is too short to identify");
    };
    let kind: [u8; 4] = part(&head, 8);
    match &part(&head, 0) {
        _ if part(&head, 4) == *b"ftyp" => return mp4_format(&mut file).map(Some),
        b"RIFF" | b"RF64" if kind == *b"WAVE" => return wave_format(&mut file).map(Some),
        b"RIFF" | b"RF64" => return unsupported("RIFF file is not WAVE"),
        b"FORM" if kind == *b"AIFF" || kind == *b"AIFC" => return Ok(Some(Format::Aiff)),
        b"FORM" => return unsupported("IFF file is not AIFF"),
        b"DSD " | b"FRM8" => return Ok(Some(Format::Dsd)),
        _ => {}
    }

    let start = file.after_id3_tags()?;
    let Some(mut header) = file.at::<4>(start)? else {
        return unsupported("file has an ID3 tag but no audio");
    };
    if header == *b"fLaC" {
        return Ok(Some(Format::Flac));
    }
    if start > 0 && !frame_sync(&header) {
        match file.confirmed_mpeg_frame(start)? {
            Some(frame) => header = frame,
            None => return Ok(None),
        }
    }
    if !frame_sync(&header) {
        return Ok(None);
    }
    match (header[1] >> 1) & 3 {
        // ADTS: the profile is the audio object type minus one.
        0 if header[1] & 0x10 != 0 => match header[2] >> 6 {
            1 => Ok(Some(Format::Aac)),
            profile => unsupported(format!(
                "ADTS AAC profile {profile} is not supported (AAC-LC only)"
            )),
        },
        1 if (header[1] >> 3) & 3 != 1 => Ok(Some(Format::Mp3)),
        _ => unsupported("MPEG audio layer I/II is not supported"),
    }
}

fn part<const N: usize>(bytes: &[u8], at: usize) -> [u8; N] {
    let mut out = [0; N];
    out.copy_from_slice(&bytes[at..at + N]);
    out
}

struct File(Input);

impl File {
    /// The bytes at `offset`, `None` when the file ends before them.
    fn at<const N: usize>(&mut self, offset: u64) -> Result<Option<[u8; N]>> {
        let mut out = [0; N];
        Ok(self.fill(offset, &mut out)?.then_some(out))
    }

    fn fill(&mut self, offset: u64, out: &mut [u8]) -> Result<bool> {
        self.0.seek(offset);
        Ok(self.0.read(out)? == out.len())
    }

    /// At most `length` bytes from `offset`, fewer where the file ends.
    fn window(&mut self, offset: u64, length: usize) -> Result<Vec<u8>> {
        let left = self.0.size().saturating_sub(offset);
        let mut out = vec![0; length.min(usize::try_from(left).unwrap_or(length))];
        self.fill(offset, &mut out)?;
        Ok(out)
    }

    /// Where the data after the ID3v2 tags at the start begins: some taggers leave two in a row, and a tag may end in a
    /// 10-byte footer.
    fn after_id3_tags(&mut self) -> Result<u64> {
        let mut at = 0;
        while let Some(tag) = self.at::<10>(at)? {
            if !tag.starts_with(b"ID3") {
                break;
            }
            let size = tag[6..]
                .iter()
                .fold(0, |size, byte| size << 7 | u64::from(byte & 0x7F));
            at += 10 + size + if tag[5] & 0x10 != 0 { 10 } else { 0 };
        }
        Ok(at)
    }

    /// The first MPEG frame header within 64 KiB of `start` that the next frame's header confirms (same version, layer
    /// and sampling rate), for audio that padding or other data separates from the tags before it.
    fn confirmed_mpeg_frame(&mut self, start: u64) -> Result<Option<[u8; 4]>> {
        const SEARCH: usize = 64 * 1024;
        const LONGEST_FRAME: usize = 2881;
        let window = self.window(start, SEARCH + LONGEST_FRAME + 4)?;
        Ok(
            (0..SEARCH.min(window.len().saturating_sub(3))).find_map(|at| {
                let header: [u8; 4] = part(&window, at);
                let next = at + mpeg_frame_length(&header)?;
                let next: [u8; 4] = part(window.get(next..next + 4)?, 0);
                mpeg_frame_length(&next)?;
                (next[1] & 0xFE == header[1] & 0xFE && next[2] & 0x0C == header[2] & 0x0C)
                    .then_some(header)
            }),
        )
    }
}

fn wave_format(file: &mut File) -> Result<Format> {
    if let Some(fmt) = wave_chunk(file, b"fmt ")? {
        // Microsoft's and IMA's ADPCM, whose 4-bit codes decode to 16-bit samples.
        if let Some(0x0002 | 0x0011) = file.at(fmt)?.map(u16::from_le_bytes) {
            return Ok(Format::Adpcm);
        }
    }
    Ok(if dts_in_wave(file)? {
        Format::Dts
    } else {
        Format::Wav
    })
}

/// Where the payload of the first `id` chunk starts; `None` when it is missing or a chunk before it is damaged.
fn wave_chunk(file: &mut File, id: &[u8; 4]) -> Result<Option<u64>> {
    let mut at = 12;
    while let Some(chunk) = file.at::<8>(at)? {
        at += 8;
        if chunk.starts_with(id) {
            return Ok(Some(at));
        }
        let size = u64::from(u32::from_le_bytes(part(&chunk, 4)));
        if size > file.0.size() - at {
            break;
        }
        at += size + (size & 1);
    }
    Ok(None)
}

/// DTS-CD stores a DTS bitstream as 16-bit PCM, usually packed 14 bits to a word, which a PCM decoder plays as loud
/// noise. The data chunk then starts with a DTS sync word (14- or 16-bit, either byte order) repeating every frame;
/// three at one spacing rule out PCM that happens to contain the pattern.
fn dts_in_wave(file: &mut File) -> Result<bool> {
    const SYNCS: [[u8; 4]; 4] = [
        [0xFF, 0x1F, 0x00, 0xE8],
        [0x1F, 0xFF, 0xE8, 0x00],
        [0xFE, 0x7F, 0x01, 0x80],
        [0x7F, 0xFE, 0x80, 0x01],
    ];
    // A rip's digital silence before the first frame is passed over, up to a minute at the CD rate.
    const LEADING_SILENCE: u64 = 44_100 * 4 * 60;
    let Some(data) = wave_chunk(file, b"data")? else {
        return Ok(false);
    };
    let end = file.0.size().min(data + LEADING_SILENCE);
    let mut start = data;
    let mut at = data;
    while at < end {
        let bytes = file.window(at, (end - at).min(64 * 1024) as usize)?;
        if let Some(sound) = bytes.iter().position(|&byte| byte != 0) {
            start = at + sound as u64;
            break;
        }
        at += bytes.len() as u64;
    }
    start -= (start - data) % 2; // a word's start
    let window = file.window(start, 32 * 1024)?;
    Ok(SYNCS.iter().any(|sync| {
        let word = |at: usize| window.get(at..at + 4) == Some(sync);
        let mut words = (0..window.len()).step_by(2).filter(|&at| word(at));
        match (words.next(), words.next()) {
            (Some(first), Some(second)) => word(2 * second - first),
            _ => false,
        }
    }))
}

fn frame_sync(header: &[u8; 4]) -> bool {
    header[0] == 0xFF && header[1] & 0xE0 == 0xE0
}

/// The length of the MPEG audio frame (layer I, II or III) with this header.
fn mpeg_frame_length(header: &[u8; 4]) -> Option<usize> {
    // kbit/s: MPEG-1, then MPEG-2 and 2.5; layers I to III
    const BITRATES: [[[usize; 15]; 3]; 2] = [
        [
            [
                0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448,
            ],
            [
                0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384,
            ],
            [
                0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320,
            ],
        ],
        [
            [
                0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256,
            ],
            [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160],
            [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160],
        ],
    ];
    const RATES: [usize; 3] = [44_100, 48_000, 32_000];
    let version = (header[1] >> 3) & 3;
    let layer = 4 - usize::from((header[1] >> 1) & 3);
    if !frame_sync(header) || version == 1 || layer == 4 {
        return None;
    }
    let mpeg1 = version == 3;
    let bitrate = *BITRATES[usize::from(!mpeg1)][layer - 1].get(usize::from(header[2] >> 4))?;
    if bitrate == 0 {
        return None;
    }
    let rate = RATES.get(usize::from((header[2] >> 2) & 3))?
        >> match version {
            3 => 0,
            2 => 1,
            _ => 2,
        };
    let padding = usize::from((header[2] >> 1) & 1);
    Some(match layer {
        1 => (12_000 * bitrate / rate + padding) * 4,
        3 if !mpeg1 => 72_000 * bitrate / rate + padding,
        _ => 144_000 * bitrate / rate + padding,
    })
}

/// An MP4 box's payload.
#[derive(Clone, Copy)]
struct Span {
    start: u64,
    end: u64,
}

/// The first box of `kind` in `within`.
fn find_box(file: &mut File, within: Span, kind: &[u8; 4]) -> Result<Option<Span>> {
    let mut at = within.start;
    while within.end.saturating_sub(at) >= 8 {
        let Some(header) = file.at::<8>(at)? else {
            break;
        };
        let (size, header_size) = match u32::from_be_bytes(part(&header, 0)) {
            0 => (within.end - at, 8),
            1 => match file.at(at + 8)? {
                Some(size) => (u64::from_be_bytes(size), 16),
                None => break,
            },
            size => (u64::from(size), 8),
        };
        if size < header_size || size > within.end - at {
            break;
        }
        if header.ends_with(kind) {
            return Ok(Some(Span {
                start: at + header_size,
                end: at + size,
            }));
        }
        at += size;
    }
    Ok(None)
}

/// The box that `path` leads to, the first of each kind on the way.
fn find_path(file: &mut File, mut within: Span, path: &[&[u8; 4]]) -> Result<Option<Span>> {
    for kind in path {
        match find_box(file, within, kind)? {
            Some(found) => within = found,
            None => return Ok(None),
        }
    }
    Ok(Some(within))
}

fn mp4_format(file: &mut File) -> Result<Format> {
    let whole = Span {
        start: 0,
        end: file.0.size(),
    };
    let Some(mut movie) = find_box(file, whole, b"moov")? else {
        return unsupported("MP4 file has no movie box");
    };
    while let Some(track) = find_box(file, movie, b"trak")? {
        movie.start = track.end;
        let Some(media) = find_box(file, track, b"mdia")? else {
            continue;
        };
        let handler = match find_box(file, media, b"hdlr")? {
            Some(hdlr) => file.at::<12>(hdlr.start)?,
            None => None,
        };
        if handler.is_some_and(|handler| handler.ends_with(b"soun")) {
            return sound_track_format(file, media);
        }
    }
    unsupported("MP4 file has no audio track")
}

fn sound_track_format(file: &mut File, media: Span) -> Result<Format> {
    let Some(descriptions) = find_path(file, media, &[b"minf", b"stbl", b"stsd"])? else {
        return unsupported("MP4 audio track has no sample description");
    };
    let start = descriptions.start + 8;
    let Some(entry) = file.at::<18>(start)? else {
        return unsupported("MP4 audio track has no sample description");
    };
    let size = u64::from(u32::from_be_bytes(part(&entry, 0)));
    let end = start + size;
    if size < 36 || end > descriptions.end {
        return unsupported("MP4 audio track has an invalid sample description");
    }
    match &part(&entry, 4) {
        b"alac" => return Ok(Format::Alac),
        b"mp4a" => {}
        codec => {
            return unsupported(format!(
                "MP4 codec '{}' is not supported",
                codec.escape_ascii()
            ))
        }
    }
    // QuickTime's sound description versions 1 and 2 have more fixed fields before the child boxes.
    let fields = match u16::from_be_bytes(part(&entry, 16)) {
        1 => 52,
        2 => 72,
        _ => 36,
    };
    if fields > size {
        return unsupported("MP4 audio track has an invalid sample description");
    }
    let children = Span {
        start: start + fields,
        end,
    };
    let esds = match find_box(file, children, b"esds")? {
        None => find_path(file, children, &[b"wave", b"esds"])?,
        found => found,
    };
    match esds {
        Some(esds) => esds_format(file, esds),
        None => unsupported("MP4 audio track has no codec configuration"),
    }
}

/// The esds box names the codec inside an mp4a sample entry: only AAC-LC is played. MPEG audio is refused, as the MP3
/// decoder reads MPEG audio streams only.
fn esds_format(file: &mut File, esds: Span) -> Result<Format> {
    const NO_STREAM: &str = "MP4 audio has no valid ES descriptor";
    const NO_DECODER: &str = "MP4 audio has no decoder configuration";
    const NO_CONFIG: &str = "AAC has no audio specific config";
    let Some((mut at, _)) = descriptor(file, esds.start + 4, esds.end, 0x03)? else {
        return unsupported(NO_STREAM);
    };
    let Some([_, _, flags]) = file.at(at)? else {
        return unsupported(NO_STREAM);
    };
    at += 3;
    if flags & 0x80 != 0 {
        at += 2;
    }
    if flags & 0x40 != 0 {
        let Some([length]) = file.at(at)? else {
            return unsupported(NO_STREAM);
        };
        at += 1 + u64::from(length);
    }
    if flags & 0x20 != 0 {
        at += 2;
    }
    let Some((at, 13..)) = descriptor(file, at, esds.end, 0x04)? else {
        return unsupported(NO_DECODER);
    };
    match file.at(at)? {
        Some([0x40 | 0x66..=0x68]) => {}
        Some([0x69 | 0x6B]) => return unsupported("MP3 in MP4 is not supported"),
        Some([kind]) => {
            return unsupported(format!("MP4 audio object type {kind} is not supported"))
        }
        None => return unsupported(NO_DECODER),
    }
    let Some((at, length @ 1..)) = descriptor(file, at + 13, esds.end, 0x05)? else {
        return unsupported(NO_CONFIG);
    };
    let mut config = [0; 2];
    if !file.fill(at, &mut config[..length.min(2) as usize])? {
        return unsupported(NO_CONFIG);
    }
    let kind = match config[0] >> 3 {
        31 => 32 + ((config[0] & 7) << 3 | config[1] >> 5),
        kind => kind,
    };
    if kind != 2 {
        return unsupported(format!(
            "AAC audio object type {kind} is not supported (AAC-LC only)"
        ));
    }
    Ok(Format::Aac)
}

/// An MPEG-4 descriptor of kind `tag` at `at`: where its payload starts, and its length, up to four bytes of 7 bits.
fn descriptor(file: &mut File, mut at: u64, end: u64, tag: u8) -> Result<Option<(u64, u64)>> {
    if at >= end || file.at(at)? != Some([tag]) {
        return Ok(None);
    }
    let mut length = 0;
    for _ in 0..4 {
        at += 1;
        let Some([byte]) = (if at < end { file.at(at)? } else { None }) else {
            return Ok(None);
        };
        length = length << 7 | u64::from(byte & 0x7F);
        if byte & 0x80 == 0 {
            at += 1;
            return Ok((length <= end - at).then_some((at, length)));
        }
    }
    Ok(None)
}
