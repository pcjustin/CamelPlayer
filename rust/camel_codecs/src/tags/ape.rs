// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use std::collections::BTreeMap;

use super::{bytes, le32, utf8, Part, Picture, Properties, Section};
use crate::{Input, Result};

const FOOTER: u64 = 32;

const KEYS: [(&str, &str); 7] = [
    ("ALBUM ARTIST", "ALBUMARTIST"),
    ("TRACK", "TRACKNUMBER"),
    ("YEAR", "DATE"),
    ("DISC", "DISCNUMBER"),
    ("MIXARTIST", "REMIXER"),
    ("MUSICBRAINZ_ALBUMSTATUS", "RELEASESTATUS"),
    ("MUSICBRAINZ_ALBUMTYPE", "RELEASETYPE"),
];

const PICTURES: [(&str, u8); 2] = [("COVER ART (FRONT)", 3), ("COVER ART (BACK)", 4)];

struct Item {
    key: String,
    kind: u32,
    value: Vec<u8>,
}

pub(super) struct Tag {
    items: BTreeMap<String, Item>,
}

fn names_an_item(key: &[u8]) -> bool {
    (2..=255).contains(&key.len())
        && key.iter().all(|byte| (0x20..=0x7E).contains(byte))
        && ![&b"ID3"[..], b"TAG", b"OGGS", b"MP+"]
            .iter()
            .any(|reserved| key.eq_ignore_ascii_case(reserved))
}

fn values(value: &[u8]) -> Vec<String> {
    let mut values: Vec<&[u8]> = value.split(|&byte| byte == 0).collect();
    if values.last().is_some_and(|last| last.is_empty()) {
        values.pop();
    }
    values.into_iter().map(utf8).collect()
}

impl Tag {
    fn parse(mut rest: &[u8], count: u32) -> Self {
        let mut items = BTreeMap::new();
        for _ in 0..count {
            let (Some(length), Some(flags)) = (le32(rest, 0), le32(rest, 4)) else {
                break;
            };
            let Some(key) = rest[8..].iter().position(|&byte| byte == 0) else {
                break;
            };
            let value = 8 + key + 1;
            let Some(end) = usize::try_from(length)
                .ok()
                .and_then(|length| value.checked_add(length))
                .filter(|&end| end <= rest.len())
            else {
                break;
            };
            let key = &rest[8..8 + key];
            if names_an_item(key) {
                let key = utf8(key);
                items.insert(
                    key.to_ascii_uppercase(),
                    Item {
                        key,
                        kind: flags >> 1 & 3,
                        value: rest[value..end].to_vec(),
                    },
                );
            }
            rest = &rest[end..];
        }
        Self { items }
    }

    pub(super) fn part(&self, pictures: bool) -> Part {
        let mut properties = Properties::new();
        let mut section = Section::named("APEv2");
        for (upper, item) in self.items.iter().filter(|(_, item)| item.kind == 0) {
            let key = KEYS
                .iter()
                .find(|(from, _)| from == upper)
                .map_or(upper.as_str(), |&(_, to)| to);
            let values = values(&item.value);
            section.add(item.key.clone(), key.to_owned(), values.clone());
            properties.entry(key.to_owned()).or_default().extend(values);
        }
        let found = PICTURES.iter().filter_map(|&(key, kind)| {
            let item = self.items.get(key).filter(|item| item.kind == 1)?;
            let named = item.value.iter().position(|&byte| byte == 0);
            Some((kind, &item.value[named.map_or(0, |end| end + 1)..]))
        });
        let found: Vec<(u8, &[u8])> = found.collect();
        Part {
            empty: self.items.is_empty(),
            properties,
            section,
            picture: !found.is_empty(),
            pictures: found
                .into_iter()
                .filter(|_| pictures)
                .map(|(kind, bytes)| Picture {
                    kind: Some(kind),
                    bytes: bytes.to_vec(),
                })
                .collect(),
        }
    }
}

pub(super) fn ending_at(input: &mut Input, end: u64) -> Result<Option<(Tag, u64)>> {
    let Some(start) = end.checked_sub(FOOTER) else {
        return Ok(None);
    };
    let Some(footer) =
        bytes(input, start, FOOTER)?.filter(|footer| footer.starts_with(b"APETAGEX"))
    else {
        return Ok(None);
    };
    let (Some(size), Some(count)) = (le32(&footer, 12), le32(&footer, 16)) else {
        return Ok(None);
    };
    let Some(items) = u64::from(size)
        .checked_sub(FOOTER)
        .filter(|&items| items <= start)
    else {
        return Ok(None);
    };
    let headed = le32(&footer, 20).is_some_and(|flags| flags & 0x8000_0000 != 0);
    let first = (start - items).saturating_sub(if headed { FOOTER } else { 0 });
    Ok(bytes(input, start - items, items)?.map(|items| (Tag::parse(&items, count), first)))
}
