// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

mod ape;
mod chunks;
mod flac;
mod id3v1;
mod id3v2;
mod inflate;
mod mp4;
mod text;
mod vorbis;

use std::collections::BTreeMap;

use crate::{Format, Input, Result, Source};

pub type Properties = BTreeMap<String, Vec<String>>;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Tag {
    pub key: String,
    pub field: String,
    pub values: Vec<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Section {
    pub name: String,
    pub tags: Vec<Tag>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Picture {
    pub kind: Option<u8>,
    pub bytes: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TimedLyrics {
    pub in_milliseconds: bool,
    pub lines: Vec<(u32, String)>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct FileTags {
    pub properties: Properties,
    pub sections: Vec<Section>,
    pub picture: bool,
    pub pictures: Vec<Picture>,
    pub timed_lyrics: Vec<TimedLyrics>,
    pub audio_bytes: u64,
}

fn left_out(name: &str) -> bool {
    const LEFT_OUT: [&str; 6] = [
        "LYRICS",
        "UNSYNCEDLYRICS",
        "METADATA_BLOCK_PICTURE",
        "COVERART",
        "COVERARTMIME",
        "PICTURE",
    ];
    let key = name.to_ascii_uppercase();
    key.starts_with("COVER ART") || LEFT_OUT.contains(&key.as_str())
}

impl Section {
    fn named(name: impl Into<String>) -> Self {
        Self {
            name: name.into(),
            tags: Vec::new(),
        }
    }

    fn add(&mut self, key: String, field: String, values: Vec<String>) {
        if values.iter().all(String::is_empty) || left_out(&key) || left_out(&field) {
            return;
        }
        self.tags.push(Tag { key, field, values });
    }
}

struct Part {
    empty: bool,
    properties: Properties,
    section: Section,
    picture: bool,
    pictures: Vec<Picture>,
}

impl FileTags {
    fn keep(&mut self, section: Section) {
        if !section.tags.is_empty() {
            self.sections.push(section);
        }
    }

    fn of(parts: impl IntoIterator<Item = Part>) -> Self {
        let mut tags = Self::default();
        let mut chosen = false;
        for part in parts {
            tags.picture |= part.picture;
            if !chosen && !part.empty {
                tags.properties = part.properties;
                chosen = true;
            }
            if tags.pictures.is_empty() {
                tags.pictures = part.pictures;
            }
            tags.keep(part.section);
        }
        tags
    }

    pub fn to_bytes(&self) -> Vec<u8> {
        fn count(out: &mut Vec<u8>, count: usize) {
            out.extend_from_slice(&u32::try_from(count).unwrap_or(u32::MAX).to_le_bytes());
        }
        fn bytes(out: &mut Vec<u8>, bytes: &[u8]) {
            count(out, bytes.len());
            out.extend_from_slice(bytes);
        }
        fn texts(out: &mut Vec<u8>, texts: &[String]) {
            count(out, texts.len());
            for text in texts {
                bytes(out, text.as_bytes());
            }
        }
        let mut out = Vec::new();
        count(&mut out, self.properties.len());
        for (key, values) in &self.properties {
            bytes(&mut out, key.as_bytes());
            texts(&mut out, values);
        }
        count(&mut out, self.sections.len());
        for section in &self.sections {
            bytes(&mut out, section.name.as_bytes());
            count(&mut out, section.tags.len());
            for tag in &section.tags {
                bytes(&mut out, tag.key.as_bytes());
                bytes(&mut out, tag.field.as_bytes());
                texts(&mut out, &tag.values);
            }
        }
        count(&mut out, usize::from(self.picture));
        count(&mut out, self.pictures.len());
        for picture in &self.pictures {
            count(&mut out, picture.kind.map_or(usize::MAX, usize::from));
            bytes(&mut out, &picture.bytes);
        }
        count(&mut out, self.timed_lyrics.len());
        for lyrics in &self.timed_lyrics {
            count(&mut out, usize::from(lyrics.in_milliseconds));
            count(&mut out, lyrics.lines.len());
            for (time, line) in &lyrics.lines {
                out.extend_from_slice(&time.to_le_bytes());
                bytes(&mut out, line.as_bytes());
            }
        }
        out.extend_from_slice(&self.audio_bytes.to_le_bytes());
        out
    }
}

fn bytes(input: &mut Input, offset: u64, length: u64) -> Result<Option<Vec<u8>>> {
    const BUFFERED: usize = 256;
    if offset
        .checked_add(length)
        .is_none_or(|end| end > input.size())
    {
        return Ok(None);
    }
    let Ok(length) = usize::try_from(length) else {
        return Ok(None);
    };
    let mut out = vec![0; length];
    input.seek(offset);
    let got = if length > BUFFERED {
        input.read_past_the_buffer(&mut out)?
    } else {
        input.read(&mut out)?
    };
    Ok((got == length).then_some(out))
}

fn available(input: &mut Input, offset: u64, length: u64) -> Result<Option<Vec<u8>>> {
    let left = input.size().saturating_sub(offset);
    bytes(input, offset, length.min(left))
}

fn id3v1_at_the_end(input: &mut Input) -> Result<Option<Part>> {
    let Some(start) = input.size().checked_sub(id3v1::LENGTH) else {
        return Ok(None);
    };
    Ok(bytes(input, start, id3v1::LENGTH)?.and_then(|block| id3v1::read(&block)))
}

fn ending(input: &mut Input, first: Option<id3v2::Tag>, pictures: bool) -> Result<FileTags> {
    let last = id3v1_at_the_end(input)?;
    let mut end = input.size() - if last.is_some() { id3v1::LENGTH } else { 0 };
    let middle = ape::ending_at(input, end)?;
    if let Some((_, start)) = &middle {
        end = *start;
    }
    let mut tags = FileTags::of(
        [
            first.as_ref().map(|tag| tag.part(pictures)),
            middle.map(|(tag, _)| tag.part(pictures)),
            last,
        ]
        .into_iter()
        .flatten(),
    );
    tags.timed_lyrics = first.map(|tag| tag.timed_lyrics()).unwrap_or_default();
    tags.audio_bytes = end.saturating_sub(id3v2::length(input, 0)?.unwrap_or(0));
    Ok(tags)
}

fn mpeg(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    let first = id3v2::read(input, 0)?;
    ending(input, first, pictures).map(Some)
}

fn be32(bytes: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_be_bytes(bytes.get(at..at + 4)?.try_into().ok()?))
}

fn le32(bytes: &[u8], at: usize) -> Option<u32> {
    be32(bytes, at).map(u32::swap_bytes)
}

fn utf8(bytes: &[u8]) -> String {
    std::str::from_utf8(bytes)
        .map(str::to_owned)
        .unwrap_or_default()
}

fn utf8_until_nul(bytes: &[u8]) -> String {
    let mut text = utf8(bytes);
    text.truncate(text.find('\0').unwrap_or(text.len()));
    text
}

pub fn read(source: Box<dyn Source>, format: Format, pictures: bool) -> Result<Option<FileTags>> {
    let mut input = Input::new(source);
    match format {
        Format::Flac => flac::read(&mut input, pictures),
        Format::Mp3 => mpeg(&mut input, pictures),
        Format::Ape => ending(&mut input, None, pictures).map(Some),
        Format::Wav | Format::Dts | Format::Adpcm => chunks::wave(&mut input, pictures),
        Format::Aiff => chunks::aiff(&mut input, pictures),
        Format::Alac => mp4::read(&mut input, pictures),
        Format::Aac | Format::Dsd => match bytes(&mut input, 0, 8)?.as_deref() {
            Some([_, _, _, _, b'f', b't', b'y', b'p']) => mp4::read(&mut input, pictures),
            Some([b'D', b'S', b'D', b' ', ..]) => chunks::dsf(&mut input, pictures),
            _ if format == Format::Dsd => chunks::dsdiff(&mut input, pictures),
            _ => Ok(Some(FileTags::default())),
        },
    }
}
