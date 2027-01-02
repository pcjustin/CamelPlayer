// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::{be32, le32, utf8, Picture, Properties, Section};

#[derive(Default)]
pub(super) struct Comments {
    pub fields: Properties,
    pub pictures: Vec<Picture>,
}

pub(super) fn base64(text: &[u8]) -> Option<Vec<u8>> {
    fn value(letter: u8) -> Option<u32> {
        Some(u32::from(match letter {
            b'A'..=b'Z' => letter - b'A',
            b'a'..=b'z' => letter - b'a' + 26,
            b'0'..=b'9' => letter - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            _ => return None,
        }))
    }
    if text.is_empty() || text.len() % 4 != 0 {
        return None;
    }
    let padding = text
        .iter()
        .rev()
        .take(2)
        .filter(|&&letter| letter == b'=')
        .count();
    let mut out = Vec::with_capacity(text.len() / 4 * 3);
    for (index, group) in text.as_chunks::<4>().0.iter().enumerate() {
        let last = index + 1 == text.len() / 4;
        let letters = if last { 4 - padding } else { 4 };
        if group[letters..].iter().any(|&letter| letter != b'=') {
            return None;
        }
        let mut bits = 0;
        for &letter in &group[..letters] {
            bits = bits << 6 | value(letter)?;
        }
        bits <<= 6 * (4 - letters);
        out.extend_from_slice(&bits.to_be_bytes()[1..letters]);
    }
    Some(out)
}

pub(super) fn picture(block: &[u8]) -> Option<Picture> {
    if block.len() < 32 {
        return None;
    }
    let kind = be32(block, 0)?;
    let mime = usize::try_from(be32(block, 4)?).ok()?;
    let described = 8usize.checked_add(mime)?;
    let description = usize::try_from(be32(block, described)?).ok()?;
    let sizes = described.checked_add(4)?.checked_add(description)?;
    let length = usize::try_from(be32(block, sizes.checked_add(16)?)?).ok()?;
    let data = sizes.checked_add(20)?;
    let bytes = block.get(data..data.checked_add(length)?)?;
    Some(Picture {
        kind: u8::try_from(kind).ok().filter(|&kind| kind <= 20),
        bytes: bytes.to_vec(),
    })
}

pub(super) fn read(block: &[u8]) -> Comments {
    let mut comments = Comments::default();
    let Some(vendor) = le32(block, 0) else {
        return comments;
    };
    let Some(mut at) = usize::try_from(vendor)
        .ok()
        .and_then(|vendor| vendor.checked_add(4))
    else {
        return comments;
    };
    let Some(count) = le32(block, at) else {
        return comments;
    };
    at += 4;
    for _ in 0..count {
        let Some(length) = le32(block, at).and_then(|length| usize::try_from(length).ok()) else {
            break;
        };
        at += 4;
        let Some(entry) = at.checked_add(length).and_then(|end| block.get(at..end)) else {
            break;
        };
        at += length;
        let Some(separator) = entry.iter().position(|&byte| byte == b'=') else {
            continue;
        };
        if separator == 0
            || !entry[..separator]
                .iter()
                .all(|byte| (0x20..0x7E).contains(byte))
        {
            continue;
        }
        let key = utf8(&entry[..separator]).to_ascii_uppercase();
        let value = &entry[separator + 1..];
        match key.as_str() {
            _ if value.is_empty() => {}
            "METADATA_BLOCK_PICTURE" => {
                comments
                    .pictures
                    .extend(base64(value).as_deref().and_then(picture));
            }
            "COVERART" => {
                let bytes = base64(value).filter(|bytes| !bytes.is_empty());
                comments.pictures.extend(bytes.map(|bytes| Picture {
                    kind: Some(0),
                    bytes,
                }));
            }
            _ => comments.fields.entry(key).or_default().push(utf8(value)),
        }
    }
    comments
}

pub(super) fn section(comments: &Comments) -> Section {
    let mut section = Section::named("Vorbis comment");
    for (key, values) in &comments.fields {
        section.add(key.clone(), key.clone(), values.clone());
    }
    section
}
