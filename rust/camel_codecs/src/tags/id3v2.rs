// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::id3v1::genre;
use super::inflate::inflate;
use super::text::{latin1, until_nul, Encoding};
use super::{available, be32, bytes, Part, Picture, Properties, Section, TimedLyrics};
use crate::input::id3_length;
use crate::{Input, Result};

const KEYS: [(&str, &str); 66] = [
    ("COMM", "COMMENT"),
    ("GRP1", "GROUPING"),
    ("MVIN", "MOVEMENTNUMBER"),
    ("MVNM", "MOVEMENTNAME"),
    ("PCST", "PODCAST"),
    ("TALB", "ALBUM"),
    ("TBPM", "BPM"),
    ("TCAT", "PODCASTCATEGORY"),
    ("TCMP", "COMPILATION"),
    ("TCOM", "COMPOSER"),
    ("TCON", "GENRE"),
    ("TCOP", "COPYRIGHT"),
    ("TDAT", "DATE"),
    ("TDEN", "ENCODINGTIME"),
    ("TDES", "PODCASTDESC"),
    ("TDLY", "PLAYLISTDELAY"),
    ("TDOR", "ORIGINALDATE"),
    ("TDRC", "DATE"),
    ("TDRL", "RELEASEDATE"),
    ("TDTG", "TAGGINGDATE"),
    ("TENC", "ENCODEDBY"),
    ("TEXT", "LYRICIST"),
    ("TFLT", "FILETYPE"),
    ("TGID", "PODCASTID"),
    ("TIME", "DATE"),
    ("TIT1", "WORK"),
    ("TIT2", "TITLE"),
    ("TIT3", "SUBTITLE"),
    ("TKEY", "INITIALKEY"),
    ("TLAN", "LANGUAGE"),
    ("TLEN", "LENGTH"),
    ("TMED", "MEDIA"),
    ("TMOO", "MOOD"),
    ("TOAL", "ORIGINALALBUM"),
    ("TOFN", "ORIGINALFILENAME"),
    ("TOLY", "ORIGINALLYRICIST"),
    ("TOPE", "ORIGINALARTIST"),
    ("TOWN", "OWNER"),
    ("TPE1", "ARTIST"),
    ("TPE2", "ALBUMARTIST"),
    ("TPE3", "CONDUCTOR"),
    ("TPE4", "REMIXER"),
    ("TPOS", "DISCNUMBER"),
    ("TPRO", "PRODUCEDNOTICE"),
    ("TPUB", "LABEL"),
    ("TRCK", "TRACKNUMBER"),
    ("TRDA", "DATE"),
    ("TRSN", "RADIOSTATION"),
    ("TRSO", "RADIOSTATIONOWNER"),
    ("TSOA", "ALBUMSORT"),
    ("TSOC", "COMPOSERSORT"),
    ("TSOP", "ARTISTSORT"),
    ("TSOT", "TITLESORT"),
    ("TSO2", "ALBUMARTISTSORT"),
    ("TSRC", "ISRC"),
    ("TSSE", "ENCODING"),
    ("TSST", "DISCSUBTITLE"),
    ("TYER", "DATE"),
    ("WCOP", "COPYRIGHTURL"),
    ("WFED", "PODCASTURL"),
    ("WOAF", "FILEWEBPAGE"),
    ("WOAR", "ARTISTWEBPAGE"),
    ("WOAS", "AUDIOSOURCEWEBPAGE"),
    ("WORS", "RADIOSTATIONWEBPAGE"),
    ("WPAY", "PAYMENTWEBPAGE"),
    ("WPUB", "PUBLISHERWEBPAGE"),
];

const THREE_LETTER_IDS: [(&str, &str); 76] = [
    ("BUF", "RBUF"),
    ("CNT", "PCNT"),
    ("COM", "COMM"),
    ("CRA", "AENC"),
    ("ETC", "ETCO"),
    ("GEO", "GEOB"),
    ("GP1", "GRP1"),
    ("IPL", "TIPL"),
    ("MCI", "MCDI"),
    ("MLL", "MLLT"),
    ("MVI", "MVIN"),
    ("MVN", "MVNM"),
    ("PCS", "PCST"),
    ("PIC", "APIC"),
    ("POP", "POPM"),
    ("REV", "RVRB"),
    ("SLT", "SYLT"),
    ("STC", "SYTC"),
    ("TAL", "TALB"),
    ("TBP", "TBPM"),
    ("TCM", "TCOM"),
    ("TCO", "TCON"),
    ("TCP", "TCMP"),
    ("TCR", "TCOP"),
    ("TCT", "TCAT"),
    ("TDR", "TDRL"),
    ("TDS", "TDES"),
    ("TDY", "TDLY"),
    ("TEN", "TENC"),
    ("TFT", "TFLT"),
    ("TID", "TGID"),
    ("TKE", "TKEY"),
    ("TLA", "TLAN"),
    ("TLE", "TLEN"),
    ("TMT", "TMED"),
    ("TOA", "TOPE"),
    ("TOF", "TOFN"),
    ("TOL", "TOLY"),
    ("TOR", "TDOR"),
    ("TOT", "TOAL"),
    ("TP1", "TPE1"),
    ("TP2", "TPE2"),
    ("TP3", "TPE3"),
    ("TP4", "TPE4"),
    ("TPA", "TPOS"),
    ("TPB", "TPUB"),
    ("TRC", "TSRC"),
    ("TRD", "TDRC"),
    ("TRK", "TRCK"),
    ("TS2", "TSO2"),
    ("TSA", "TSOA"),
    ("TSC", "TSOC"),
    ("TSP", "TSOP"),
    ("TSS", "TSSE"),
    ("TST", "TSOT"),
    ("TT1", "TIT1"),
    ("TT2", "TIT2"),
    ("TT3", "TIT3"),
    ("TXT", "TEXT"),
    ("TXX", "TXXX"),
    ("TYE", "TDRC"),
    ("UFI", "UFID"),
    ("ULT", "USLT"),
    ("WAF", "WOAF"),
    ("WAR", "WOAR"),
    ("WAS", "WOAS"),
    ("WCM", "WCOM"),
    ("WCP", "WCOP"),
    ("WFD", "WFED"),
    ("WPB", "WPUB"),
    ("WXX", "WXXX"),
    ("TDA", ""),
    ("TIM", ""),
    ("TSI", ""),
    ("TRDA", ""),
    ("TSIZ", ""),
];

const VERSION_3_IDS: [(&str, &str); 3] = [("TORY", "TDOR"), ("IPLS", "TIPL"), ("TYER", "TDRC")];

const ROLES: [(&str, &str); 5] = [
    ("ARRANGER", "ARRANGER"),
    ("DJ-MIX", "DJMIXER"),
    ("ENGINEER", "ENGINEER"),
    ("MIX", "MIXER"),
    ("PRODUCER", "PRODUCER"),
];

const DESCRIBED_KEYS: [(&str, &str); 12] = [
    ("MUSICBRAINZ ALBUM ID", "MUSICBRAINZ_ALBUMID"),
    ("MUSICBRAINZ ARTIST ID", "MUSICBRAINZ_ARTISTID"),
    ("MUSICBRAINZ ALBUM ARTIST ID", "MUSICBRAINZ_ALBUMARTISTID"),
    ("MUSICBRAINZ RELEASE GROUP ID", "MUSICBRAINZ_RELEASEGROUPID"),
    ("MUSICBRAINZ RELEASE TRACK ID", "MUSICBRAINZ_RELEASETRACKID"),
    ("MUSICBRAINZ WORK ID", "MUSICBRAINZ_WORKID"),
    ("ACOUSTID ID", "ACOUSTID_ID"),
    ("ACOUSTID FINGERPRINT", "ACOUSTID_FINGERPRINT"),
    ("MUSICIP PUID", "MUSICIP_PUID"),
    ("MUSICBRAINZ ALBUM TYPE", "RELEASETYPE"),
    ("MUSICBRAINZ ALBUM STATUS", "RELEASESTATUS"),
    ("MUSICBRAINZ ALBUM RELEASE COUNTRY", "RELEASECOUNTRY"),
];

fn found<'a>(table: &[(&str, &'a str)], name: &str) -> Option<&'a str> {
    table
        .iter()
        .find(|(from, _)| *from == name)
        .map(|&(_, to)| to)
}

struct Frame {
    id: String,
    data: Vec<u8>,
}

pub(super) struct Tag {
    version: u8,
    frames: Vec<Frame>,
}

struct Listing {
    label: String,
    entries: Vec<(String, Vec<String>)>,
    unkeyed: Option<Vec<String>>,
}

fn syncsafe(bytes: &[u8]) -> usize {
    bytes
        .iter()
        .fold(0, |size, &byte| size << 7 | usize::from(byte & 0x7F))
}

fn plain(bytes: &[u8]) -> usize {
    bytes
        .iter()
        .fold(0, |size, &byte| size << 8 | usize::from(byte))
}

fn resynchronised(bytes: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(bytes.len());
    let mut after_all_ones = false;
    for &byte in bytes {
        if !(after_all_ones && byte == 0) {
            out.push(byte);
        }
        after_all_ones = byte == 0xFF;
    }
    out
}

fn names_a_frame(id: &[u8]) -> bool {
    id.iter()
        .all(|byte| byte.is_ascii_uppercase() || byte.is_ascii_digit())
}

fn frame_could_follow(body: &[u8], at: usize) -> bool {
    match body.get(at..) {
        None => false,
        Some([]) | Some([0, ..]) => true,
        Some(rest) => rest.get(..4).is_some_and(names_a_frame),
    }
}

fn latest_size(body: &[u8], at: usize, size: &[u8]) -> usize {
    let (safe, whole) = (syncsafe(size), plain(size));
    if safe == whole || size.iter().all(|&byte| byte < 0x80) && frame_could_follow(body, at + safe)
    {
        safe
    } else if size.iter().any(|&byte| byte >= 0x80) || frame_could_follow(body, at + whole) {
        whole
    } else {
        safe
    }
}

const MOST_INFLATED: usize = 64 << 20;

fn payload(version: u8, flags: u8, all_resynchronised: bool, data: &[u8]) -> Option<Vec<u8>> {
    match version {
        ..=2 => Some(data.to_vec()),
        3 => {
            if flags & 0x40 != 0 {
                return None;
            }
            let grouped = usize::from(flags & 0x20 != 0);
            if flags & 0x80 == 0 {
                return Some(data.get(grouped..)?.to_vec());
            }
            let size = plain(data.get(..4)?).min(MOST_INFLATED);
            inflate(data.get(4 + grouped..)?, size)
        }
        _ => {
            if flags & 0x04 != 0 {
                return None;
            }
            let resynchronised_data;
            let mut data = data;
            if flags & 0x02 != 0 || all_resynchronised {
                resynchronised_data = resynchronised(data);
                data = &resynchronised_data;
            }
            data = data.get(usize::from(flags & 0x40 != 0)..)?;
            let mut size = MOST_INFLATED;
            if flags & 0x01 != 0 {
                size = size.min(syncsafe(data.get(..4)?));
                data = &data[4..];
            }
            if flags & 0x08 == 0 {
                return Some(data.to_vec());
            }
            inflate(data, size)
        }
    }
}

fn fields(data: &[u8], always: usize) -> Vec<String> {
    match data.split_first() {
        Some((&encoding, text)) => Encoding::of(encoding).strings(text, always),
        None => Vec::new(),
    }
}

fn filled(data: &[u8]) -> Vec<String> {
    fields(data, 0)
}

fn number(text: &str) -> Option<i64> {
    text.trim_start_matches(['\t', '\n', '\x0b', '\x0c', '\r', ' '])
        .parse()
        .ok()
}

fn genres(fields: &[String]) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    for field in fields {
        if let Some(number) = number(field) {
            out.push(genre(number).to_owned());
            continue;
        }
        let first = out.len();
        let mut rest = field.as_str();
        while let Some((inside, after)) =
            rest.strip_prefix('(').and_then(|rest| rest.split_once(')'))
        {
            let name = match number(inside) {
                Some(number) => genre(number),
                None if inside == "RX" || inside == "CR" => inside,
                None => "",
            };
            if !name.is_empty() {
                out.push(name.to_owned());
            }
            rest = after;
        }
        if !rest.is_empty() && !out[first..].iter().any(|given| given == rest) {
            out.push(rest.to_owned());
        }
    }
    out
}

fn paired(
    fields: &[String],
    key: impl Fn(&str) -> Option<String>,
) -> Option<Vec<(String, Vec<String>)>> {
    let mut entries = Properties::new();
    let (pairs, []) = fields.as_chunks::<2>() else {
        return None;
    };
    for [role, names] in pairs {
        let named = names.split(',').map(str::to_owned);
        entries.entry(key(role)?).or_default().extend(named);
    }
    Some(entries.into_iter().collect())
}

fn described(data: &[u8]) -> (String, String) {
    let parts = || {
        let (&encoding, rest) = data.split_first()?;
        let encoding = Encoding::of(encoding);
        let rest = rest.get(3..)?;
        let (end, next) = encoding.terminator(rest)?;
        let mut order = None;
        let description = encoding.text(&rest[..end], &mut order);
        let text = encoding.pieces(&rest[next..])[0];
        Some((description, encoding.text(text, &mut order)))
    };
    parts().unwrap_or_default()
}

fn keyed(prefix: &str, description: &str) -> String {
    let description = description.to_ascii_uppercase();
    if description.is_empty() || description == prefix {
        prefix.to_owned()
    } else {
        format!("{prefix}:{description}")
    }
}

fn timed(data: &[u8]) -> TimedLyrics {
    let mut lyrics = TimedLyrics {
        in_milliseconds: true,
        lines: Vec::new(),
    };
    let [encoding, _, _, _, format, _, rest @ ..] = data else {
        return lyrics;
    };
    lyrics.in_milliseconds = *format == 2;
    let encoding = Encoding::of(*encoding);
    let mut order = None;
    let Some((end, next)) = encoding.terminator(rest) else {
        return lyrics;
    };
    encoding.text(&rest[..end], &mut order);
    let mut rest = &rest[next..];
    while let Some((end, next)) = encoding.terminator(rest) {
        let Some(time) = be32(rest, next) else {
            break;
        };
        lyrics
            .lines
            .push((time, encoding.text(&rest[..end], &mut order)));
        rest = &rest[next + 4..];
    }
    lyrics
}

impl Tag {
    fn parse(tag: &[u8]) -> Self {
        let version = tag[3];
        let mut tag = Self {
            version,
            frames: Self::frames(version, tag[5], &tag[10..]).unwrap_or_default(),
        };
        if version == 3 {
            tag.join_the_date();
        }
        tag.frames.retain(|frame| !frame.id.is_empty());
        tag
    }

    fn frames(version: u8, flags: u8, body: &[u8]) -> Option<Vec<Frame>> {
        let resynchronised_body;
        let mut body = body;
        if version < 4 && flags & 0x80 != 0 {
            resynchronised_body = resynchronised(body);
            body = &resynchronised_body;
        }
        if version >= 3 && flags & 0x40 != 0 {
            let size = body.get(..4)?;
            let skipped = if version == 3 {
                plain(size) + 4
            } else {
                syncsafe(size)
            };
            body = body.get(skipped..)?;
        }
        let (name, header) = if version < 3 { (3, 6) } else { (4, 10) };
        let mut frames = Vec::new();
        let mut at = 0;
        while let Some(head) = body.get(at..at + header) {
            let id = &head[..name];
            if !names_a_frame(id) {
                break;
            }
            at += header;
            let size = match version {
                ..=2 => plain(&head[3..6]),
                3 => plain(&head[4..8]),
                _ => latest_size(body, at, &head[4..8]),
            };
            if size == 0 {
                continue;
            }
            let Some(data) = at.checked_add(size).and_then(|end| body.get(at..end)) else {
                break;
            };
            at += size;
            let id = latin1(id);
            let renamed = if version == 2 {
                found(&THREE_LETTER_IDS, &id)
            } else if version == 3 {
                found(&VERSION_3_IDS, &id).or(found(&THREE_LETTER_IDS[74..], &id))
            } else {
                None
            };
            let frame_flags = if version < 3 { 0 } else { head[9] };
            if let Some(data) = payload(version, frame_flags, flags & 0x80 != 0, data) {
                frames.push(Frame {
                    id: renamed.map_or(id, str::to_owned),
                    data,
                });
            }
        }
        Some(frames)
    }

    fn join_the_date(&mut self) {
        let mut part = |id: &str| {
            let mut found = Vec::new();
            for frame in self.frames.iter_mut().filter(|frame| frame.id == id) {
                let written = filled(&frame.data).into_iter().next();
                found.push(written.filter(|text| text.len() == 4 && text.is_ascii()));
                frame.id.clear();
            }
            match &mut found[..] {
                [only] => only.take(),
                _ => None,
            }
        };
        let (day, time) = (part("TDAT"), part("TIME"));
        let mut years = self.frames.iter_mut().filter(|frame| frame.id == "TDRC");
        let (Some(year), None, Some(day)) = (years.next(), years.next(), day) else {
            return;
        };
        let [written] = &filled(&year.data)[..] else {
            return;
        };
        if written.len() != 4 {
            return;
        }
        let mut date = format!("\x03{written}-{}-{}", &day[2..], &day[..2]);
        if let Some(time) = time {
            date += &format!("T{}:{}", &time[..2], &time[2..]);
        }
        year.data = date.into_bytes();
    }

    fn listing(&self, frame: &Frame) -> Option<Listing> {
        let id = frame.id.as_str();
        let data = &frame.data[..];
        let key = found(&KEYS, id);
        let one = |label: String, key: String, values: Vec<String>| Listing {
            label,
            entries: vec![(key, values)],
            unkeyed: None,
        };
        let is_text = id.starts_with('T') || matches!(id, "GRP1" | "MVNM" | "MVIN" | "WFED");
        Some(match id {
            "TXXX" => {
                let mut values = fields(data, 1);
                let description = if values.is_empty() {
                    String::new()
                } else {
                    values.remove(0)
                };
                if values.is_empty() {
                    values.push(String::new());
                }
                let upper = description.to_ascii_uppercase();
                let key = found(&DESCRIBED_KEYS, &upper).map_or(upper, str::to_owned);
                one(format!("TXXX:{description}"), key, values)
            }
            "WXXX" => {
                let parts = || {
                    let (&encoding, rest) = data.split_first()?;
                    let encoding = Encoding::of(encoding);
                    let (end, next) = encoding.terminator(rest)?;
                    Some((
                        encoding.text(&rest[..end], &mut None),
                        latin1(until_nul(&rest[next..])),
                    ))
                };
                let (description, address) = parts().unwrap_or_default();
                one(
                    format!("WXXX:{description}"),
                    keyed("URL", &description),
                    vec![address],
                )
            }
            "COMM" => {
                let (description, text) = described(data);
                let label = if description.is_empty() {
                    id.to_owned()
                } else {
                    format!("COMM:{description}")
                };
                one(label, keyed("COMMENT", &description), vec![text])
            }
            _ if is_text => {
                let fields = filled(data);
                let entries = match id {
                    "TIPL" => paired(&fields, |role| {
                        found(&ROLES, &role.to_ascii_uppercase()).map(str::to_owned)
                    }),
                    "TMCL" => paired(&fields, |instrument| {
                        Some(format!("PERFORMER:{}", instrument.to_ascii_uppercase()))
                    }),
                    "TCON" => Some(vec![("GENRE".to_owned(), genres(&fields))]),
                    "TDRC" => Some(vec![(
                        "DATE".to_owned(),
                        fields.iter().map(|date| date.replace('T', " ")).collect(),
                    )]),
                    _ => key.map(|key| vec![(key.to_owned(), fields.clone())]),
                };
                Listing {
                    label: id.to_owned(),
                    unkeyed: entries.is_none().then_some(fields),
                    entries: entries.unwrap_or_default(),
                }
            }
            _ if id.starts_with('W') => Listing {
                label: id.to_owned(),
                entries: key
                    .map(|key| (key.to_owned(), vec![latin1(until_nul(data))]))
                    .into_iter()
                    .collect(),
                unkeyed: None,
            },
            _ => return None,
        })
    }

    fn unlisted(frame: &Frame) -> Option<(String, Vec<String>)> {
        let data = &frame.data[..];
        match frame.id.as_str() {
            "USLT" => {
                let (description, text) = described(data);
                Some((keyed("LYRICS", &description), vec![text]))
            }
            "UFID" => {
                let end = data.iter().position(|&byte| byte == 0)?;
                (&data[..end] == b"http://musicbrainz.org").then(|| {
                    (
                        "MUSICBRAINZ_TRACKID".to_owned(),
                        vec![latin1(&data[end + 1..])],
                    )
                })
            }
            id => found(&KEYS, id).map(|key| (key.to_owned(), Vec::new())),
        }
    }

    fn picture(&self, data: &[u8]) -> Option<Picture> {
        let (&encoding, rest) = data.split_first()?;
        let rest = if self.version < 3 {
            rest.get(3..)?
        } else {
            &rest[rest.iter().position(|&byte| byte == 0)? + 1..]
        };
        let (&kind, rest) = rest.split_first()?;
        let (_, next) = Encoding::of(encoding).terminator(rest)?;
        Some(Picture {
            kind: (kind <= 20).then_some(kind),
            bytes: rest[next..].to_vec(),
        })
    }

    pub(super) fn timed_lyrics(&self) -> Vec<TimedLyrics> {
        self.frames
            .iter()
            .filter(|frame| frame.id == "SYLT")
            .map(|frame| timed(&frame.data))
            .collect()
    }

    pub(super) fn part(&self, pictures: bool) -> Part {
        let mut properties = Properties::new();
        let mut section = Section::named(format!("ID3v2.{}", self.version));
        let mut found = Vec::new();
        let mut picture = false;
        for frame in &self.frames {
            if frame.id == "APIC" {
                picture = true;
                if pictures {
                    found.extend(self.picture(&frame.data));
                }
            } else if let Some(listing) = self.listing(frame) {
                for (key, values) in listing.entries {
                    section.add(listing.label.clone(), key.clone(), values.clone());
                    properties.entry(key).or_default().extend(values);
                }
                if let Some(fields) = listing.unkeyed {
                    section.add(listing.label, String::new(), fields);
                }
            } else if let Some((key, values)) = Self::unlisted(frame) {
                properties.entry(key).or_default().extend(values);
            }
        }
        Part {
            empty: self.frames.is_empty(),
            properties,
            section,
            picture,
            pictures: found,
        }
    }
}

pub(super) fn length(input: &mut Input, offset: u64) -> Result<Option<u64>> {
    Ok(bytes(input, offset, 10)?
        .filter(|header| {
            header.starts_with(b"ID3")
                && header[3] != 0xFF
                && header[4] != 0xFF
                && header[6..].iter().all(|&byte| byte < 0x80)
        })
        .map(|header| id3_length(&header)))
}

pub(super) fn read(input: &mut Input, offset: u64) -> Result<Option<Tag>> {
    let Some(length) = length(input, offset)? else {
        return Ok(None);
    };
    Ok(available(input, offset, length)?.map(|tag| Tag::parse(&tag)))
}
