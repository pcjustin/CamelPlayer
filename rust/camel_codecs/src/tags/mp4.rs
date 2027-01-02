// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use std::collections::BTreeMap;

use super::id3v1::genre;
use super::text::latin1;
use super::{be32, bytes, utf8_until_nul, FileTags, Part, Picture, Properties, Section};
use crate::{Input, Result};

const MOST_READ: u64 = 16 << 20;
const MOST_BOXES: usize = 1 << 16;
const CONTAINERS: [&[u8; 4]; 7] = [
    b"trak", b"mdia", b"minf", b"stbl", b"udta", b"meta", b"ilst",
];
const FREE_FORM: &str = "----:com.apple.iTunes:";

const KEYS: [(&str, &str); 72] = [
    ("----:com.apple.iTunes:ARTISTS", "ARTISTS"),
    ("----:com.apple.iTunes:ASIN", "ASIN"),
    ("----:com.apple.iTunes:BARCODE", "BARCODE"),
    ("----:com.apple.iTunes:CATALOGNUMBER", "CATALOGNUMBER"),
    ("----:com.apple.iTunes:CONDUCTOR", "CONDUCTOR"),
    ("----:com.apple.iTunes:DISCSUBTITLE", "DISCSUBTITLE"),
    ("----:com.apple.iTunes:DJMIXER", "DJMIXER"),
    ("----:com.apple.iTunes:ENGINEER", "ENGINEER"),
    ("----:com.apple.iTunes:ISRC", "ISRC"),
    ("----:com.apple.iTunes:LABEL", "LABEL"),
    ("----:com.apple.iTunes:LANGUAGE", "LANGUAGE"),
    ("----:com.apple.iTunes:LICENSE", "LICENSE"),
    ("----:com.apple.iTunes:LYRICIST", "LYRICIST"),
    ("----:com.apple.iTunes:MEDIA", "MEDIA"),
    ("----:com.apple.iTunes:MIXER", "MIXER"),
    ("----:com.apple.iTunes:MOOD", "MOOD"),
    (
        "----:com.apple.iTunes:MusicBrainz Album Artist Id",
        "MUSICBRAINZ_ALBUMARTISTID",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Album Id",
        "MUSICBRAINZ_ALBUMID",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Album Release Country",
        "RELEASECOUNTRY",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Album Status",
        "RELEASESTATUS",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Album Type",
        "RELEASETYPE",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Artist Id",
        "MUSICBRAINZ_ARTISTID",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Release Group Id",
        "MUSICBRAINZ_RELEASEGROUPID",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Release Track Id",
        "MUSICBRAINZ_RELEASETRACKID",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Track Id",
        "MUSICBRAINZ_TRACKID",
    ),
    (
        "----:com.apple.iTunes:MusicBrainz Work Id",
        "MUSICBRAINZ_WORKID",
    ),
    ("----:com.apple.iTunes:ORIGINALDATE", "ORIGINALDATE"),
    ("----:com.apple.iTunes:PRODUCER", "PRODUCER"),
    ("----:com.apple.iTunes:RELEASEDATE", "RELEASEDATE"),
    ("----:com.apple.iTunes:REMIXER", "REMIXER"),
    ("----:com.apple.iTunes:SCRIPT", "SCRIPT"),
    ("----:com.apple.iTunes:SUBTITLE", "SUBTITLE"),
    ("aART", "ALBUMARTIST"),
    ("catg", "PODCASTCATEGORY"),
    ("cpil", "COMPILATION"),
    ("cprt", "COPYRIGHT"),
    ("desc", "PODCASTDESC"),
    ("disk", "DISCNUMBER"),
    ("egid", "PODCASTID"),
    ("ownr", "OWNER"),
    ("pcst", "PODCAST"),
    ("pgap", "GAPLESSPLAYBACK"),
    ("purl", "PODCASTURL"),
    ("shwm", "SHOWWORKMOVEMENT"),
    ("soaa", "ALBUMARTISTSORT"),
    ("soal", "ALBUMSORT"),
    ("soar", "ARTISTSORT"),
    ("soco", "COMPOSERSORT"),
    ("sonm", "TITLESORT"),
    ("sosn", "SHOWSORT"),
    ("tmpo", "BPM"),
    ("trkn", "TRACKNUMBER"),
    ("tven", "TVEPISODEID"),
    ("tves", "TVEPISODE"),
    ("tvnn", "TVNETWORK"),
    ("tvsh", "TVSHOW"),
    ("tvsn", "TVSEASON"),
    ("\u{a9}ART", "ARTIST"),
    ("\u{a9}alb", "ALBUM"),
    ("\u{a9}cmt", "COMMENT"),
    ("\u{a9}day", "DATE"),
    ("\u{a9}enc", "ENCODEDBY"),
    ("\u{a9}gen", "GENRE"),
    ("\u{a9}grp", "GROUPING"),
    ("\u{a9}lyr", "LYRICS"),
    ("\u{a9}mvc", "MOVEMENTCOUNT"),
    ("\u{a9}mvi", "MOVEMENTNUMBER"),
    ("\u{a9}mvn", "MOVEMENTNAME"),
    ("\u{a9}nam", "TITLE"),
    ("\u{a9}too", "ENCODING"),
    ("\u{a9}wrk", "WORK"),
    ("\u{a9}wrt", "COMPOSER"),
];

const TEXT: u32 = 1;

struct Data<'a> {
    kind: u32,
    payload: &'a [u8],
}

fn boxes(mut bytes: &[u8]) -> Vec<(&[u8], &[u8])> {
    let mut found = Vec::new();
    while let Some(size) = be32(bytes, 0).and_then(|size| usize::try_from(size).ok()) {
        let Some(body) = bytes.get(8..size.min(bytes.len())) else {
            break;
        };
        found.push((&bytes[4..8], body));
        bytes = &bytes[8 + body.len()..];
    }
    found
}

fn number(payload: &[u8]) -> u64 {
    payload
        .iter()
        .take(8)
        .fold(0, |number, &byte| number << 8 | u64::from(byte))
}

fn pair(payload: &[u8]) -> String {
    let part = |at| payload.get(at..at + 2).map_or(0, number);
    match (part(2), part(4)) {
        (first, 0) => first.to_string(),
        (first, second) => format!("{first}/{second}"),
    }
}

fn signed(payload: &[u8]) -> String {
    match *payload {
        [first, second] => i16::from_be_bytes([first, second]).to_string(),
        [first, second, third, fourth] => {
            i32::from_be_bytes([first, second, third, fourth]).to_string()
        }
        _ => number(payload).to_string(),
    }
}

fn texts(data: &[Data], any_kind: bool) -> Option<Vec<String>> {
    let texts: Vec<String> = data
        .iter()
        .filter(|data| any_kind || data.kind == TEXT)
        .map(|data| utf8_until_nul(data.payload))
        .collect();
    (!texts.is_empty()).then_some(texts)
}

enum Value {
    Texts(Vec<String>),
    Bytes,
}

fn value(name: &str, data: &[Data]) -> Option<(String, Value)> {
    let first = data.first()?.payload;
    let one = |text: String| Some(Value::Texts(vec![text]));
    let mut name = name.to_owned();
    let value = match name.as_str() {
        "trkn" | "disk" => one(pair(first)),
        "cpil" | "pgap" | "pcst" | "shwm" => {
            one(u8::from(first.first().is_some_and(|&byte| byte != 0)).to_string())
        }
        "tmpo" | "hdvd" | "\u{a9}mvc" | "\u{a9}mvi" => one(signed(first)),
        "tvsn" | "tves" | "cnID" | "sfID" | "atID" | "geID" | "cmID" | "plID" | "stik" | "rtng"
        | "akID" => one(number(first).to_string()),
        "rate" => texts(data, false)
            .map(Value::Texts)
            .or_else(|| one(signed(first))),
        "gnre" => {
            let named = genre(i64::try_from(number(first.get(..2).unwrap_or(first))).ok()? - 1);
            name = "\u{a9}gen".to_owned();
            (!named.is_empty()).then(|| one(named.to_owned())).flatten()
        }
        "stem" | "purl" | "egid" => texts(data, true).map(Value::Texts),
        _ if name.starts_with("----") => Some(match data.first()?.kind {
            TEXT => texts(data, true).map_or(Value::Bytes, Value::Texts),
            _ => Value::Bytes,
        }),
        _ => texts(data, false).map(Value::Texts),
    };
    Some((name, value?))
}

fn named(body: &[u8]) -> Option<String> {
    Some(utf8_until_nul(body.get(4..)?))
}

fn item<'a>(kind: &[u8], body: &'a [u8]) -> Option<(String, Vec<Data<'a>>)> {
    let mut boxes = boxes(body);
    let mut name = latin1(kind);
    if kind == b"----" {
        let [(b"mean", mean), (b"name", called), ..] = boxes[..] else {
            return None;
        };
        name = format!("----:{}:{}", named(mean)?, named(called)?);
        boxes.drain(..2);
        let stated = boxes.iter().take_while(|(kind, _)| kind == b"data").count();
        boxes.truncate(stated);
    }
    let data: Vec<Data> = boxes
        .into_iter()
        .filter(|(kind, _)| kind == b"data")
        .filter_map(|(_, body)| {
            Some(Data {
                kind: be32(body, 0)? & 0x00FF_FFFF,
                payload: body.get(8..).unwrap_or_default(),
            })
        })
        .collect();
    (kind != b"----" || !data.is_empty()).then_some((name, data))
}

fn key(name: &str) -> &str {
    KEYS.iter()
        .find(|(known, _)| *known == name)
        .map(|&(_, key)| key)
        .or(name.strip_prefix(FREE_FORM))
        .unwrap_or_default()
}

struct Found {
    kind: [u8; 4],
    start: u64,
    end: u64,
}

fn children(input: &mut Input, mut at: u64, end: u64) -> Result<(Vec<Found>, bool)> {
    let mut found = Vec::new();
    while found.len() < MOST_BOXES && at + 8 <= end {
        let Some(head) = bytes(input, at, 8)? else {
            break;
        };
        let (size, header) = match be32(&head, 0) {
            Some(0) => (input.size() - at, 8),
            Some(1) => match bytes(input, at + 8, 8)?.map(|size| size.try_into()) {
                Some(Ok(size)) => (u64::from_be_bytes(size), 16),
                _ => return Ok((found, false)),
            },
            size => (size.map_or(0, u64::from), 8),
        };
        if size < header || size > input.size() - at {
            return Ok((found, false));
        }
        found.push(Found {
            kind: [head[4], head[5], head[6], head[7]],
            start: at + header,
            end: at + size,
        });
        at += size;
    }
    Ok((found, true))
}

fn list(input: &mut Input, top: Vec<Found>) -> Result<Option<Option<Found>>> {
    let Some(movie) = top.into_iter().find(|found| &found.kind == b"moov") else {
        return Ok(Some(None));
    };
    let mut list = None;
    let mut open = vec![(movie, &[b"udta", b"meta", b"ilst"][..])];
    let mut seen = 0;
    while let Some((parent, path)) = open.pop() {
        seen += 1;
        let start = parent.start + if &parent.kind == b"meta" { 4 } else { 0 };
        let (inside, whole) = children(input, start, parent.end)?;
        if !whole {
            return Ok(None);
        }
        let wanted = path.first().copied();
        let first = inside
            .iter()
            .position(|found| wanted.is_some_and(|wanted| *wanted == found.kind));
        for (index, found) in inside.into_iter().enumerate().rev() {
            match (Some(index) == first, path) {
                (true, [_]) => list = Some(found),
                (true, [_, rest @ ..]) => open.push((found, rest)),
                _ if CONTAINERS.contains(&&found.kind) && seen < MOST_BOXES => {
                    open.push((found, &[]));
                }
                _ => {}
            }
        }
    }
    Ok(Some(list))
}

pub(super) fn read(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    let size = input.size();
    let (top, _) = children(input, 0, size)?;
    let sounding = top.iter().filter(|found| &found.kind == b"mdat");
    let audio_bytes = sounding.map(|found| found.end - found.start).sum();
    let list = match list(input, top)? {
        None => return Ok(None),
        Some(None) => {
            return Ok(Some(FileTags {
                audio_bytes,
                ..FileTags::default()
            }))
        }
        Some(Some(list)) => list,
    };
    let (entries, whole) = children(input, list.start, list.end)?;
    if !whole {
        return Ok(None);
    }
    let mut items = BTreeMap::new();
    let mut found = Vec::new();
    let mut picture = false;
    for entry in entries {
        let covers = &entry.kind == b"covr";
        picture |= covers;
        let size = entry.end - entry.start;
        if size <= MOST_READ && (pictures || !covers) {
            let Some(body) = bytes(input, entry.start, size)? else {
                break;
            };
            let Some((name, data)) = item(&entry.kind, &body) else {
                continue;
            };
            if covers {
                found.extend(data.iter().map(|data| Picture {
                    kind: None,
                    bytes: data.payload.to_vec(),
                }));
            } else if let Some((name, value)) = value(&name, &data) {
                items.entry(name).or_insert(value);
            }
        }
    }
    let mut properties = Properties::new();
    let mut section = Section::named("MP4");
    for (name, value) in &items {
        let key = key(name);
        let values = match value {
            Value::Texts(texts) => {
                section.add(name.clone(), key.to_owned(), texts.clone());
                texts.clone()
            }
            Value::Bytes => Vec::new(),
        };
        if !key.is_empty() {
            properties.insert(key.to_ascii_uppercase(), values);
        }
    }
    let mut tags = FileTags::of([Part {
        empty: false,
        properties,
        section,
        picture,
        pictures: found,
    }]);
    tags.audio_bytes = audio_bytes;
    Ok(Some(tags))
}
