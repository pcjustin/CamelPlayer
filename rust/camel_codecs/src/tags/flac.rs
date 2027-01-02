// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::{bytes, vorbis, FileTags};
use crate::{Input, Result};

const STREAM_INFO: u8 = 0;
const PADDING: u8 = 1;
const SEEK_TABLE: u8 = 3;
const COMMENTS: u8 = 4;
const PICTURE: u8 = 6;

pub(super) fn read(input: &mut Input, pictures: bool) -> Result<Option<FileTags>> {
    input.skip_id3_tags()?;
    let mut at = input.position();
    if bytes(input, at, 4)?.as_deref() != Some(b"fLaC") {
        return Ok(None);
    }
    at += 4;
    let mut tags = FileTags::default();
    let mut comments = None;
    let mut first = true;
    loop {
        let Some(header) = bytes(input, at, 4)? else {
            return Ok(None);
        };
        let kind = header[0] & 0x7F;
        let length = u64::from(u32::from_be_bytes([0, header[1], header[2], header[3]]));
        at += 4;
        if first && kind != STREAM_INFO {
            return Ok(None);
        }
        first = false;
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
            let Some(block) = bytes(input, at, length)? else {
                return Ok(None);
            };
            if let Some(picture) = vorbis::picture(&block) {
                tags.picture = true;
                if pictures {
                    tags.pictures.push(picture);
                }
            }
        }
        at += length;
        if header[0] & 0x80 != 0 {
            break;
        }
    }
    if let Some(comments) = comments {
        tags.keep(vorbis::section(&comments));
        tags.picture = tags.picture || !comments.pictures.is_empty();
        if pictures {
            tags.pictures.extend(comments.pictures);
        }
        tags.properties = comments.fields;
    }
    Ok(Some(tags))
}
