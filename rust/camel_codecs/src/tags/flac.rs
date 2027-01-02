// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::{bytes, id3v1_at_the_end, id3v2, vorbis, FileTags, Part};
use crate::{Input, Result};

const STREAM_INFO: u8 = 0;
const PADDING: u8 = 1;
const SEEK_TABLE: u8 = 3;
const COMMENTS: u8 = 4;
const PICTURE: u8 = 6;

pub(super) fn read(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    let first = id3v2::read(input, 0)?;
    input.skip_id3_tags()?;
    let mut at = input.position();
    if bytes(input, at, 4)?.as_deref() != Some(b"fLaC") {
        return Ok(None);
    }
    at += 4;
    let mut found = Vec::new();
    let mut picture = false;
    let mut comments = None;
    let mut first_block = true;
    loop {
        let Some(header) = bytes(input, at, 4)? else {
            return Ok(None);
        };
        let kind = header[0] & 0x7F;
        let length = u64::from(u32::from_be_bytes([0, header[1], header[2], header[3]]));
        at += 4;
        if first_block && kind != STREAM_INFO {
            return Ok(None);
        }
        first_block = false;
        if length == 0 && kind != PADDING && kind != SEEK_TABLE {
            return Ok(None);
        }
        if at + length > input.size() {
            return Ok(None);
        }
        if kind == COMMENTS && comments.is_none() {
            let Some(block) = bytes(input, at, length)? else {
                return Ok(None);
            };
            comments = Some(vorbis::read(&block));
        } else if kind == PICTURE {
            picture = true;
            if pictures {
                let Some(block) = bytes(input, at, length)? else {
                    return Ok(None);
                };
                found.extend(vorbis::picture(&block));
            }
        }
        at += length;
        if header[0] & 0x80 != 0 {
            break;
        }
    }
    let mut parts = Vec::new();
    if let Some(comments) = comments {
        picture |= !comments.pictures.is_empty();
        if pictures {
            found.extend(comments.pictures.iter().cloned());
        }
        parts.push(Part {
            empty: comments.fields.is_empty(),
            section: vorbis::section(&comments),
            properties: comments.fields,
            picture: false,
            pictures: Vec::new(),
        });
    }
    parts.extend(first.map(|tag| tag.part(false)));
    let last = id3v1_at_the_end(input)?;
    let audio_bytes = (input.size() - at).saturating_sub(if last.is_some() { 128 } else { 0 });
    parts.extend(last);
    let mut tags = FileTags::of(parts);
    tags.audio_bytes = audio_bytes;
    tags.picture |= picture;
    tags.pictures = found;
    Ok(Some(tags))
}
