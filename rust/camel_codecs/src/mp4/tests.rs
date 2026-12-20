// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::Source;

pub struct Bytes(pub Vec<u8>);

impl Source for Bytes {
    fn size(&self) -> u64 {
        self.0.len() as u64
    }
    fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
        let rest = &self.0[self.0.len().min(offset as usize)..];
        let count = rest.len().min(out.len());
        out[..count].copy_from_slice(&rest[..count]);
        Ok(count)
    }
}

/// How a file made here is laid out.
pub struct Movie {
    /// The movie box behind the sound.
    pub sound_first: bool,
    /// 64-bit forms of the boxes that have one.
    pub wide: bool,
    /// The configuration in QuickTime's `wave` box, behind the fields of version 1.
    pub wave: bool,
    pub per_chunk: usize,
    /// Durations in 1/600 of a second, and starts in frames.
    pub edits: Vec<(u32, i32)>,
}

impl Default for Movie {
    fn default() -> Self {
        Self {
            sound_first: false,
            wide: false,
            wave: false,
            per_chunk: 5,
            edits: Vec::new(),
        }
    }
}

pub fn boxed(kind: &[u8; 4], body: &[u8]) -> Vec<u8> {
    [&(body.len() as u32 + 8).to_be_bytes(), &kind[..], body].concat()
}

fn longs(values: impl IntoIterator<Item = u32>) -> Vec<u8> {
    values.into_iter().flat_map(u32::to_be_bytes).collect()
}

fn table(kind: &[u8; 4], entries: &[Vec<u32>]) -> Vec<u8> {
    let count = entries.len() as u32;
    boxed(kind, &longs([0, count].into_iter().chain(entries.concat())))
}

fn scale(kind: &[u8; 4], wide: bool, scale: u32) -> Vec<u8> {
    let head: &[u32] = if wide {
        &[1 << 24, 0, 1, 0, 1]
    } else {
        &[0, 1, 1]
    };
    boxed(
        kind,
        &longs(head.iter().copied().chain([scale, 0, 0, 0, 0])),
    )
}

/// An MP4 file of one `alac` track behind one of another kind.
pub fn movie_of(
    shape: &Movie,
    config: &[u8],
    rate: u32,
    packets: &[Vec<u8>],
    times: &[(u32, u32)],
) -> Vec<u8> {
    let start = boxed(b"ftyp", b"M4A \0\0\0\0");
    let mut offset = start.len() as u32 + 8;
    let mut entry = [
        &[0; 8][..],
        &(u32::from(shape.wave) << 16).to_be_bytes(),
        &[0; 16],
    ]
    .concat();
    entry[7] = 1;
    if shape.wave {
        entry.extend([0; 16]);
        entry.extend(boxed(
            b"wave",
            &[boxed(b"frma", b"alac"), config.to_vec()].concat(),
        ));
    } else {
        entry.extend(config);
    }
    let mut description = vec![0, 0, 0, 0, 0, 0, 0, 1];
    description.extend(boxed(b"alac", &entry));
    let gap = [0xAA; 7]; // between chunks
    let sound: Vec<u8> = packets
        .chunks(shape.per_chunk)
        .flat_map(|chunk| [chunk.concat(), gap.to_vec()].concat())
        .collect();

    let build = |offset: u32| {
        let mut at = offset;
        let mut chunks = Vec::new();
        for chunk in packets.chunks(shape.per_chunk) {
            chunks.push(if shape.wide { vec![0, at] } else { vec![at] });
            at += chunk.iter().map(Vec::len).sum::<usize>() as u32 + gap.len() as u32;
        }
        let mut runs = Vec::new();
        for (index, chunk) in packets.chunks(shape.per_chunk).enumerate() {
            let count = chunk.len() as u32;
            if runs.last().is_none_or(|run: &Vec<u32>| run[1] != count) {
                runs.push(vec![index as u32 + 1, count, 1]);
            }
        }
        let sizes = packets.iter().map(|packet| packet.len() as u32);
        let tables = [
            boxed(b"stsd", &description),
            table(
                b"stts",
                &times.iter().map(|&(a, b)| vec![a, b]).collect::<Vec<_>>(),
            ),
            table(b"stsc", &runs),
            boxed(
                b"stsz",
                &longs([0, 0, packets.len() as u32].into_iter().chain(sizes)),
            ),
            table(if shape.wide { b"co64" } else { b"stco" }, &chunks),
        ]
        .concat();
        let media = |kind: &[u8; 4]| {
            let handler = boxed(b"hdlr", &[&[0; 8], &kind[..], &[0; 13]].concat());
            let info = boxed(b"minf", &boxed(b"stbl", &tables));
            boxed(
                b"mdia",
                &[scale(b"mdhd", shape.wide, rate), handler, info].concat(),
            )
        };
        let edits: Vec<Vec<u32>> = shape
            .edits
            .iter()
            .map(|&(length, start)| {
                if shape.wide {
                    vec![0, length, (start >> 31) as u32, start as u32, 1 << 16]
                } else {
                    vec![length, start as u32, 1 << 16]
                }
            })
            .collect();
        let mut list = table(b"elst", &edits);
        list[8] = u8::from(shape.wide);
        let movie = [
            scale(b"mvhd", shape.wide, 600),
            boxed(b"trak", &media(b"vide")),
            boxed(b"trak", &[boxed(b"edts", &list), media(b"soun")].concat()),
        ];
        boxed(b"moov", &movie.concat())
    };
    if !shape.sound_first {
        offset += build(0).len() as u32;
    }
    let (movie, sound) = (build(offset), boxed(b"mdat", &sound));
    match shape.sound_first {
        true => [start, sound, movie].concat(),
        false => [start, movie, sound].concat(),
    }
}

#[test]
fn tables_that_do_not_agree_play_what_all_know() {
    let packets = vec![vec![1; 10]; 12];
    let track = |shape: &Movie, times: &[(u32, u32)], change: &dyn Fn(&mut Vec<u8>)| {
        let mut file = movie_of(shape, &[], 8000, &packets, times);
        change(&mut file);
        Track::open(&mut Input::new(Box::new(Bytes(file))), b"alac")
    };
    let shape = Movie::default();
    let none = |_: &mut Vec<u8>| {};
    let mut track_ = track(&shape, &[(3, 100), (0, 7), (2, 50), (20, 100)], &none).unwrap();
    let found = &mut track_.packets;
    assert_eq!(
        (found.count(), found.frames(), found.longest()),
        (12, 1100, 100)
    );
    assert_eq!(found.packet_of(0), (0, 0));
    assert_eq!(found.packet_of(349), (3, 300));
    assert_eq!(found.packet_of(350), (4, 350));
    assert_eq!(found.packet_of(1099), (11, 1000));
    assert_eq!((found.frames_of(3), found.frames_of(5)), (50, 100));
    let (first, _) = found.find(0);
    for packet in [0, 4, 5, 9, 10, 11, 2, 3] {
        let gaps = u64::from(packet / 5) * 7;
        assert_eq!(
            found.find(packet),
            (first + u64::from(packet) * 10 + gaps, 10)
        );
    }
    assert_eq!(
        track(&shape, &[(3, 100)], &none).unwrap().packets.count(),
        3
    );

    let place = |file: &[u8], kind: &[u8; 4]| file.windows(4).rposition(|at| at == kind).unwrap();
    // More entries than the box holds, and runs of chunks out of order.
    for (kind, at, value) in [
        (b"stsz", 12, 1),
        (b"stco", 8, 1),
        (b"stsc", 15, 2),
        (b"stsc", 27, 1),
    ] {
        let damage = |file: &mut Vec<u8>| {
            let at = place(file, kind) + at;
            file[at] = value;
        };
        assert!(
            track(&shape, &[(12, 100)], &damage).is_err(),
            "{kind:?} {at}"
        );
    }
    assert_eq!(
        Track::open(
            &mut Input::new(Box::new(Bytes(movie_of(&shape, &[], 8000, &packets, &[])))),
            b"mp4a"
        )
        .err(),
        Some(Error::Unsupported(c"a sound track of another codec"))
    );
}
