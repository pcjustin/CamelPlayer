// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::mp4::tests::{boxed, Bytes};

const MOVIE: &[u8] = include_bytes!("../../../../tests/fixtures/aac.m4a");
const ADTS: &[u8] = include_bytes!("../../../../tests/fixtures/aac.aac");
const PACKETS: usize = 131;

fn open(file: &[u8]) -> Result<AacPackets> {
    AacPackets::open(Box::new(Bytes(file.to_vec())))
}

fn all(packets: &mut AacPackets) -> Vec<Vec<u8>> {
    (0..)
        .map(|packet| {
            let mut out = vec![0; 8192];
            let size = packets.read(packet, &mut out).unwrap();
            out.truncate(size);
            out
        })
        .take_while(|packet| !packet.is_empty())
        .collect()
}

fn starts() -> Vec<usize> {
    let mut at = 0;
    let mut found = Vec::new();
    while let Some(head) = ADTS.get(at..at + 7) {
        found.push(at);
        at +=
            usize::from(head[3] & 3) << 11 | usize::from(head[4]) << 3 | usize::from(head[5] >> 5);
    }
    found
}

#[test]
fn both_containers_give_the_packets_and_their_length() {
    for file in [MOVIE, ADTS] {
        let mut packets = open(file).unwrap();
        assert_eq!((packets.sample_rate(), packets.channels()), (44_100, 2));
        assert_eq!(packets.config()[..2], [0x12, 0x10]);
        let estimate = packets.estimated_frames();
        assert!(estimate.abs_diff(134_144) < 13_000, "{estimate}");
        assert_eq!(all(&mut packets).len(), PACKETS);
        assert!(packets.frames().is_some_and(|frames| frames <= 134_144));
        assert!(packets.frames().is_some_and(|frames| frames > 133_120));
    }
}

#[test]
fn a_packet_is_the_same_out_of_order() {
    let wanted = all(&mut open(ADTS).unwrap());
    let mut packets = open(ADTS).unwrap();
    let mut out = [0; 8192];
    for packet in [100, 3, 130, 0, 99] {
        let size = packets.read(packet, &mut out).unwrap();
        assert_eq!(out[..size], wanted[packet as usize]);
    }
    assert_eq!(packets.read(131, &mut out), Ok(0));
    assert_eq!(packets.read(u32::MAX, &mut out), Ok(0));
}

#[test]
fn tags_and_damage_between_adts_frames_are_passed_over() {
    let wanted = all(&mut open(ADTS).unwrap());
    let tag = [b"ID3\x04\0\0\0\0\0\x05".as_slice(), &[0; 5]].concat();
    assert_eq!(all(&mut open(&[&tag, ADTS].concat()).unwrap()), wanted);
    let end = [ADTS, b"TAG", &[0; 125]].concat();
    assert_eq!(all(&mut open(&end).unwrap()), wanted);
    let at = starts()[40];
    let noise = [&ADTS[..at], &[0xFF; 100], &ADTS[at..]].concat();
    assert_eq!(all(&mut open(&noise).unwrap()), wanted);
    let mut broken = ADTS.to_vec();
    broken[at] = 0;
    let mut packets = open(&broken).unwrap();
    let mut out = [0; 8192];
    let damaged = Err(Error::Corrupt(c"a damaged AAC packet"));
    for (packet, wanted) in wanted.iter().enumerate() {
        let size = packets.read(packet as u32, &mut out);
        match packet {
            40 => assert_eq!(size, damaged),
            _ => assert_eq!(out[..size.unwrap()], wanted[..]),
        }
    }
    assert_eq!(packets.read(PACKETS as u32, &mut out), Ok(0));
}

#[test]
fn a_file_cut_short_ends_or_fails_without_a_panic() {
    let mut packets = open(&ADTS[..starts()[50] + 20]).unwrap();
    assert_eq!(all(&mut packets).len(), 50);
    for length in 0..64 {
        let _ = open(&ADTS[..length]);
        let _ = open(&MOVIE[..length]);
    }
}

#[test]
fn a_configuration_tells_rate_and_channels() {
    assert_eq!(read_config(&[0x12, 0x10]), Ok((44_100, 2)));
    assert_eq!(read_config(&[0x11, 0xB0]), Ok((48_000, 6)));
    assert_eq!(
        read_config(&[0x17, 0x80, 0x5D, 0xC0, 0x10]),
        Ok((48_000, 2))
    );
    assert!(read_config(&[0x12, 0x00]).is_err());
    assert!(read_config(&[0x12, 0x14]).is_err());
    assert!(read_config(&[0x16, 0x90]).is_err());
    assert!(read_config(&[]).is_err());
}

fn words(values: &[u32]) -> Vec<u8> {
    values
        .iter()
        .flat_map(|value| value.to_be_bytes())
        .collect()
}

enum Placed {
    FromFragment,
    InTheFile,
    BehindTheLast,
}

fn fragmented(packets: &[Vec<u8>], placed: &Placed, usual_size: bool) -> Vec<u8> {
    let movie_start = MOVIE.windows(4).position(|name| name == b"esds").unwrap() - 4;
    let size = u32::from_be_bytes(MOVIE[movie_start..][..4].try_into().unwrap()) as usize;
    let esds = &MOVIE[movie_start..][..size];
    let entry = [&[0; 7], &[1][..], &[0; 20], esds].concat();
    let description = [words(&[0, 1]), boxed(b"mp4a", &entry)].concat();
    let empty = |kind| boxed(kind, &words(&[0, 0]));
    let table = [
        boxed(b"stsd", &description),
        empty(b"stts"),
        empty(b"stsc"),
        boxed(b"stsz", &words(&[0, 0, 0])),
        empty(b"stco"),
    ]
    .concat();
    let media = [
        boxed(b"mdhd", &words(&[0, 0, 0, 44_100, 0, 0])),
        boxed(b"hdlr", &[&[0; 8], &b"soun"[..], &[0; 13]].concat()),
        boxed(b"minf", &boxed(b"stbl", &table)),
    ]
    .concat();
    let track = [
        boxed(b"tkhd", &words(&[0, 0, 0, 7, 0, 0])),
        boxed(b"mdia", &media),
    ]
    .concat();
    let usual = [
        boxed(b"trex", &words(&[0, 6, 1, 1, 1, 0])),
        boxed(b"trex", &words(&[0, 7, 1, 1024, 0, 0])),
    ]
    .concat();
    let movie = [boxed(b"trak", &track), boxed(b"mvex", &usual)].concat();
    let mut file = [boxed(b"ftyp", b"iso5\0\0\0\0"), boxed(b"moov", &movie)].concat();
    for part in packets.chunks(9) {
        let other = [
            boxed(b"tfhd", &words(&[0x2_0010, 6, 5])),
            boxed(b"trun", &words(&[1, 1, 0])),
        ];
        let other = boxed(b"traf", &other.concat());
        let build = |start: u32| {
            let mut header = match placed {
                Placed::FromFragment => vec![0x2_0000, 7],
                Placed::InTheFile => vec![1, 7, 0, start],
                Placed::BehindTheLast => vec![0, 7],
            };
            if usual_size {
                header[0] |= 0x10;
                header.push(part[0].len() as u32);
            }
            let runs: Vec<u8> = part
                .chunks(5)
                .enumerate()
                .flat_map(|(index, run)| {
                    let mut fields = vec![0x800, run.len() as u32];
                    if index == 0 && !matches!(placed, Placed::BehindTheLast) {
                        fields[0] |= 1;
                        let from_file = matches!(placed, Placed::InTheFile);
                        fields.push(if from_file {
                            0
                        } else {
                            start - file.len() as u32
                        });
                    }
                    if !usual_size {
                        fields[0] |= 0x200;
                    }
                    for packet in run {
                        if !usual_size {
                            fields.push(packet.len() as u32);
                        }
                        fields.push(0);
                    }
                    boxed(b"trun", &words(&fields))
                })
                .collect();
            let track = boxed(b"traf", &[boxed(b"tfhd", &words(&header)), runs].concat());
            let other = match placed {
                Placed::BehindTheLast => {
                    let base = [
                        boxed(b"tfhd", &words(&[0x10, 6, 5])),
                        boxed(b"trun", &words(&[1, 1, start - 5 - file.len() as u32])),
                    ];
                    boxed(b"traf", &base.concat())
                }
                _ => other.clone(),
            };
            boxed(
                b"moof",
                &[boxed(b"mfhd", &words(&[0, 1])), other, track].concat(),
            )
        };
        let start = file.len() + build(file.len() as u32 + 1000).len() + 8 + 5;
        let fragment = build(start as u32);
        file.extend(fragment);
        file.extend(boxed(b"mdat", &[vec![0xAA; 5], part.concat()].concat()));
    }
    file
}

#[test]
fn a_fragmented_movie_gives_every_packet() {
    let wanted = all(&mut open(ADTS).unwrap());
    let alike: Vec<Vec<u8>> = (0..30).map(|packet| vec![packet; 40]).collect();
    for placed in [
        Placed::FromFragment,
        Placed::InTheFile,
        Placed::BehindTheLast,
    ] {
        for (packets, usual_size) in [(&wanted, false), (&alike, true)] {
            let mut movie = open(&fragmented(packets, &placed, usual_size)).unwrap();
            assert_eq!(movie.frames(), Some(packets.len() as u64 * 1024));
            assert!(all(&mut movie) == *packets);
        }
    }
}

#[test]
fn another_tracks_runs_past_the_file_are_refused() {
    let alike: Vec<Vec<u8>> = (0..30).map(|packet| vec![packet; 40]).collect();
    let file = fragmented(&alike, &Placed::FromFragment, true);
    let first = file.windows(4).position(|name| name == b"moof").unwrap() - 4;
    let runs = vec![boxed(b"trun", &words(&[0, file.len() as u32 / 2])); 100].concat();
    let other = [boxed(b"tfhd", &words(&[0x2_0010, 6, 1])), runs].concat();
    let fragment = boxed(b"moof", &boxed(b"traf", &other));
    assert!(open(&[&file[..first], &fragment, &file[first..]].concat()).is_err());
}
