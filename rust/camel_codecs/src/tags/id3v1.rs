// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::text::{latin1, until_nul};
use super::{Part, Properties, Section};

const GENRES: [&str; 192] = [
    "Blues",
    "Classic Rock",
    "Country",
    "Dance",
    "Disco",
    "Funk",
    "Grunge",
    "Hip-Hop",
    "Jazz",
    "Metal",
    "New Age",
    "Oldies",
    "Other",
    "Pop",
    "R&B",
    "Rap",
    "Reggae",
    "Rock",
    "Techno",
    "Industrial",
    "Alternative",
    "Ska",
    "Death Metal",
    "Pranks",
    "Soundtrack",
    "Euro-Techno",
    "Ambient",
    "Trip-Hop",
    "Vocal",
    "Jazz-Funk",
    "Fusion",
    "Trance",
    "Classical",
    "Instrumental",
    "Acid",
    "House",
    "Game",
    "Sound Clip",
    "Gospel",
    "Noise",
    "Alternative Rock",
    "Bass",
    "Soul",
    "Punk",
    "Space",
    "Meditative",
    "Instrumental Pop",
    "Instrumental Rock",
    "Ethnic",
    "Gothic",
    "Darkwave",
    "Techno-Industrial",
    "Electronic",
    "Pop-Folk",
    "Eurodance",
    "Dream",
    "Southern Rock",
    "Comedy",
    "Cult",
    "Gangsta",
    "Top 40",
    "Christian Rap",
    "Pop/Funk",
    "Jungle",
    "Native American",
    "Cabaret",
    "New Wave",
    "Psychedelic",
    "Rave",
    "Showtunes",
    "Trailer",
    "Lo-Fi",
    "Tribal",
    "Acid Punk",
    "Acid Jazz",
    "Polka",
    "Retro",
    "Musical",
    "Rock & Roll",
    "Hard Rock",
    "Folk",
    "Folk Rock",
    "National Folk",
    "Swing",
    "Fast Fusion",
    "Bebop",
    "Latin",
    "Revival",
    "Celtic",
    "Bluegrass",
    "Avant-garde",
    "Gothic Rock",
    "Progressive Rock",
    "Psychedelic Rock",
    "Symphonic Rock",
    "Slow Rock",
    "Big Band",
    "Chorus",
    "Easy Listening",
    "Acoustic",
    "Humour",
    "Speech",
    "Chanson",
    "Opera",
    "Chamber Music",
    "Sonata",
    "Symphony",
    "Booty Bass",
    "Primus",
    "Porn Groove",
    "Satire",
    "Slow Jam",
    "Club",
    "Tango",
    "Samba",
    "Folklore",
    "Ballad",
    "Power Ballad",
    "Rhythmic Soul",
    "Freestyle",
    "Duet",
    "Punk Rock",
    "Drum Solo",
    "A Cappella",
    "Euro-House",
    "Dancehall",
    "Goa",
    "Drum & Bass",
    "Club-House",
    "Hardcore Techno",
    "Terror",
    "Indie",
    "Britpop",
    "Worldbeat",
    "Polsk Punk",
    "Beat",
    "Christian Gangsta Rap",
    "Heavy Metal",
    "Black Metal",
    "Crossover",
    "Contemporary Christian",
    "Christian Rock",
    "Merengue",
    "Salsa",
    "Thrash Metal",
    "Anime",
    "Jpop",
    "Synthpop",
    "Abstract",
    "Art Rock",
    "Baroque",
    "Bhangra",
    "Big Beat",
    "Breakbeat",
    "Chillout",
    "Downtempo",
    "Dub",
    "EBM",
    "Eclectic",
    "Electro",
    "Electroclash",
    "Emo",
    "Experimental",
    "Garage",
    "Global",
    "IDM",
    "Illbient",
    "Industro-Goth",
    "Jam Band",
    "Krautrock",
    "Leftfield",
    "Lounge",
    "Math Rock",
    "New Romantic",
    "Nu-Breakz",
    "Post-Punk",
    "Post-Rock",
    "Psytrance",
    "Shoegaze",
    "Space Rock",
    "Trop Rock",
    "World Music",
    "Neoclassical",
    "Audiobook",
    "Audio Theatre",
    "Neue Deutsche Welle",
    "Podcast",
    "Indie Rock",
    "G-Funk",
    "Dubstep",
    "Garage Rock",
    "Psybient",
];

pub(super) fn genre(number: i64) -> &'static str {
    usize::try_from(number)
        .ok()
        .and_then(|number| GENRES.get(number))
        .copied()
        .unwrap_or("")
}

pub(super) const LENGTH: u64 = 128;

pub(super) fn read(block: &[u8]) -> Option<Part> {
    let [b'T', b'A', b'G', fields @ ..] = block else {
        return None;
    };
    let fields: &[u8; 125] = fields.try_into().ok()?;
    let trimmed = |bytes: &[u8]| {
        latin1(until_nul(bytes))
            .trim_matches(['\t', '\n', '\x0c', '\r', ' '])
            .to_owned()
    };
    let numbered = fields[122] == 0 && fields[123] != 0;
    let comment = latin1(until_nul(&fields[94..if numbered { 122 } else { 124 }]));
    let written = trimmed(&fields[90..94]);
    let digits = written.trim_start_matches(['+', '-']);
    let signed = written.len() - digits.len() <= 1;
    let digits = &digits[..digits.bytes().take_while(u8::is_ascii_digit).count()];
    let sign = if written.starts_with('-') { -1 } else { 1 };
    let year = digits
        .parse::<i64>()
        .ok()
        .filter(|&year| signed && year > 0);
    let year = year.map(|year| sign * year);
    let track = if numbered { fields[123] } else { 0 };
    let found = [
        ("ALBUM", trimmed(&fields[60..90])),
        ("ARTIST", trimmed(&fields[30..60])),
        ("COMMENT", comment),
        (
            "DATE",
            year.map(|year| year.to_string()).unwrap_or_default(),
        ),
        ("GENRE", genre(i64::from(fields[124])).to_owned()),
        ("TITLE", trimmed(&fields[..30])),
        (
            "TRACKNUMBER",
            if track > 0 {
                track.to_string()
            } else {
                String::new()
            },
        ),
    ];
    let mut properties = Properties::new();
    let mut section = Section::named("ID3v1");
    for (key, value) in found {
        if !value.is_empty() {
            section.add(key.to_owned(), key.to_owned(), vec![value.clone()]);
            properties.insert(key.to_owned(), vec![value]);
        }
    }
    Some(Part {
        empty: properties.is_empty(),
        properties,
        section,
        picture: false,
        pictures: Vec::new(),
    })
}
