// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use std::collections::BTreeMap;

use super::text::{latin1, until_nul};
use super::{
    available, be32, bytes, id3v2, le32, utf8_until_nul, FileTags, Part, Properties, Section,
};
use crate::{Input, Result};

const MOST_CHUNKS: usize = 1024;
const MOST_READ: u64 = 16 << 20;

const INFO_KEYS: [(&[u8; 4], &str); 23] = [
    (b"IART", "ARTIST"),
    (b"IBPM", "BPM"),
    (b"IBSU", "ARTISTWEBPAGE"),
    (b"ICMT", "COMMENT"),
    (b"ICNT", "RELEASECOUNTRY"),
    (b"ICOP", "COPYRIGHT"),
    (b"ICRD", "DATE"),
    (b"IDIT", "ENCODINGTIME"),
    (b"IEDT", "REMIXER"),
    (b"IENG", "ARRANGER"),
    (b"IGNR", "GENRE"),
    (b"ILNG", "LANGUAGE"),
    (b"IMED", "MEDIA"),
    (b"IMUS", "COMPOSER"),
    (b"INAM", "TITLE"),
    (b"IPRD", "ALBUM"),
    (b"IPRT", "TRACKNUMBER"),
    (b"IPUB", "LABEL"),
    (b"ISFT", "ENCODING"),
    (b"ISRC", "ISRC"),
    (b"ISTR", "PERFORMER"),
    (b"ITCH", "ENCODEDBY"),
    (b"IWRI", "LYRICIST"),
];

#[derive(Clone, Copy)]
enum Sizes {
    Little,
    Big,
    BigLong,
}

struct Chunk {
    id: [u8; 4],
    start: u64,
    size: u64,
}

fn chunks(input: &mut Input, mut at: u64, sizes: Sizes) -> Result<Vec<Chunk>> {
    let header = if matches!(sizes, Sizes::BigLong) {
        12
    } else {
        8
    };
    let mut found = Vec::new();
    while found.len() < MOST_CHUNKS {
        let Some(head) = bytes(input, at, header)? else {
            break;
        };
        let size = match sizes {
            Sizes::Little => le32(&head, 4).map(u64::from),
            Sizes::Big => be32(&head, 4).map(u64::from),
            Sizes::BigLong => head[4..].try_into().ok().map(u64::from_be_bytes),
        };
        let (Some(size), Ok(id)) = (size, <[u8; 4]>::try_from(&head[..4])) else {
            break;
        };
        let start = at + header;
        found.push(Chunk {
            id,
            start,
            size: size.min(input.size() - start),
        });
        let Some(next) = start
            .checked_add(size)
            .and_then(|end| end.checked_add(size & 1))
        else {
            break;
        };
        at = next;
    }
    Ok(found)
}

fn whole(input: &mut Input, chunk: &Chunk) -> Result<Option<Vec<u8>>> {
    if chunk.size > MOST_READ {
        return Ok(None);
    }
    bytes(input, chunk.start, chunk.size)
}

fn holds_id3(chunk: &&Chunk) -> bool {
    chunk.id.eq_ignore_ascii_case(b"ID3 ")
}

fn info(list: &[u8]) -> Part {
    let mut items = BTreeMap::new();
    let mut rest = list;
    while let (Some(id), Some(size)) = (rest.get(..4), le32(rest, 4)) {
        let Some(value) = usize::try_from(size)
            .ok()
            .and_then(|size| rest.get(8..8 + size))
        else {
            break;
        };
        if id.iter().all(|byte| (0x20..0x7F).contains(byte)) {
            items.insert(latin1(id), utf8_until_nul(value));
        }
        rest = rest
            .get(8 + value.len() + value.len() % 2..)
            .unwrap_or_default();
    }
    let mut properties = Properties::new();
    let mut section = Section::named("RIFF INFO");
    for (id, value) in &items {
        let key = INFO_KEYS
            .iter()
            .find(|(known, _)| known[..] == *id.as_bytes())
            .map(|&(_, key)| key);
        section.add(
            id.clone(),
            key.unwrap_or_default().to_owned(),
            vec![value.clone()],
        );
        if let Some(key) = key {
            properties.insert(key.to_owned(), vec![value.clone()]);
        }
    }
    Part {
        empty: items.is_empty(),
        properties,
        section,
        picture: false,
        pictures: Vec::new(),
    }
}

fn counted(data: &[u8]) -> String {
    let text = be32(data, 0)
        .and_then(|count| usize::try_from(count).ok())
        .and_then(|count| data.get(4..4 + count));
    latin1(until_nul(text.unwrap_or_default()))
}

fn edited_master(input: &mut Input, within: &Chunk) -> Result<Part> {
    let (mut title, mut artist) = (String::new(), String::new());
    for chunk in chunks(input, within.start, Sizes::BigLong)? {
        if chunk.start + chunk.size > within.start + within.size {
            break;
        }
        let text = match &chunk.id {
            b"DITI" => &mut title,
            b"DIAR" => &mut artist,
            _ => continue,
        };
        *text = whole(input, &chunk)?
            .as_deref()
            .map(counted)
            .unwrap_or_default();
    }
    let mut section = Section::named("DIIN");
    section.add("DITI".to_owned(), "TITLE".to_owned(), vec![title.clone()]);
    section.add("DIAR".to_owned(), "ARTIST".to_owned(), vec![artist.clone()]);
    Ok(Part {
        empty: title.is_empty() && artist.is_empty(),
        properties: Properties::from([
            ("ARTIST".to_owned(), vec![artist]),
            ("TITLE".to_owned(), vec![title]),
        ]),
        section,
        picture: false,
        pictures: Vec::new(),
    })
}

fn with_id3(
    input: &mut Input,
    found: &[Chunk],
    sound: &[&[u8; 4]],
    id3: Option<&Chunk>,
    other: Option<Part>,
    pictures: bool,
) -> Result<Option<FileTags>> {
    let id3 = match id3 {
        Some(chunk) => id3v2::read(input, chunk.start)?,
        None => None,
    };
    let mut tags = FileTags::of(
        [id3.as_ref().map(|tag| tag.part(pictures)), other]
            .into_iter()
            .flatten(),
    );
    tags.sections.reverse();
    tags.timed_lyrics = id3.map(|tag| tag.timed_lyrics()).unwrap_or_default();
    let sounding = found.iter().find(|chunk| sound.contains(&&chunk.id));
    tags.audio_bytes = sounding.map_or(0, |chunk| chunk.size);
    Ok(Some(tags))
}

pub(super) fn wave(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    let found = chunks(input, 12, Sizes::Little)?;
    let mut list = None;
    for chunk in found.iter().filter(|chunk| &chunk.id == b"LIST") {
        if let Some(items) = whole(input, chunk)?.filter(|list| list.starts_with(b"INFO")) {
            list = Some(info(&items[4..]));
            break;
        }
    }
    let id3 = found.iter().find(holds_id3);
    with_id3(input, &found, &[b"data"], id3, list, pictures)
}

pub(super) fn aiff(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    let found = chunks(input, 12, Sizes::Big)?;
    let id3 = found.iter().find(holds_id3);
    with_id3(input, &found, &[b"SSND"], id3, None, pictures)
}

fn every_chunk_fits(input: &mut Input, mut at: u64, end: u64, inside: bool) -> Result<bool> {
    let mut seen = 0;
    while seen < MOST_CHUNKS && at + 12 <= end {
        let Some(head) = bytes(input, at, 12)? else {
            break;
        };
        let size = head[4..].try_into().map_or(u64::MAX, u64::from_be_bytes);
        let named = head[..4].iter().all(|byte| (0x20..0x7F).contains(byte));
        let start = at + 12;
        if !named || size > end - start {
            return Ok(false);
        }
        let nested = match &head[..4] {
            _ if inside => None,
            b"PROP" => Some(start + 4),
            b"DIIN" => Some(start),
            _ => None,
        };
        if let Some(nested) = nested {
            if !every_chunk_fits(input, nested, start + size, true)? {
                return Ok(false);
            }
        }
        at = start + size + (size & 1);
        seen += 1;
    }
    Ok(true)
}

pub(super) fn dsdiff(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    let size = input.size();
    if !every_chunk_fits(input, 16, size, false)? {
        return Ok(None);
    }
    let found = chunks(input, 16, Sizes::BigLong)?;
    let master = match found.iter().rfind(|chunk| &chunk.id == b"DIIN") {
        Some(chunk) => Some(edited_master(input, chunk)?),
        None => None,
    };
    let id3 = found.iter().rfind(holds_id3);
    with_id3(input, &found, &[b"DSD ", b"DST "], id3, master, pictures)
}

pub(super) fn dsf(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    let Some(header) = available(input, 0, 92)?.filter(|header| header.len() >= 40) else {
        return Ok(None);
    };
    let number = |at: usize| header[at..at + 8].try_into().map_or(0, u64::from_le_bytes);
    let (whole, at) = (number(12), number(20));
    let stated = number(4) == 28 && &header[28..32] == b"fmt " && number(32) == 52;
    if !stated || whole > input.size() || at > whole {
        return Ok(None);
    }
    let id3 = if at == 0 {
        None
    } else {
        id3v2::read(input, at)?
    };
    let mut tags = FileTags::of(id3.as_ref().map(|tag| tag.part(pictures)));
    tags.timed_lyrics = id3.map(|tag| tag.timed_lyrics()).unwrap_or_default();
    if header.get(80..84) == Some(b"data") && header.len() == 92 {
        tags.audio_bytes = number(84).saturating_sub(12).min(input.size() - 92);
    }
    Ok(Some(tags))
}
