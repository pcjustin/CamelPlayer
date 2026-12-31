// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::mp4::tests::{boxed, Bytes};
use crate::Stream;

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
    starts_of(ADTS)
}

fn starts_of(file: &[u8]) -> Vec<usize> {
    let mut at = 0;
    let mut found = Vec::new();
    while let Some(head) = file.get(at..at + 7) {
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
    let told = |sample_rate, channels, highs| {
        Ok(Config {
            sample_rate,
            channels,
            highs,
        })
    };
    assert_eq!(read_config(&[0x12, 0x10]), told(44_100, 2, Highs::Untold));
    assert_eq!(read_config(&[0x11, 0xB0]), told(48_000, 6, Highs::Untold));
    assert_eq!(
        read_config(&[0x17, 0x80, 0x5D, 0xC0, 0x10]),
        told(48_000, 2, Highs::Untold)
    );
    assert_eq!(
        read_config(&[0x2B, 0x92, 0x08, 0x00]),
        told(22_050, 2, Highs::Told)
    );
    assert_eq!(
        read_config(&[0xEB, 0x8A, 0x08, 0x00]),
        told(22_050, 1, Highs::ToldWithStereo)
    );
    assert!(read_config(&[0x2B, 0x93, 0x88, 0x00]).is_err());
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

const HIGH_EFFICIENCY: [&[u8]; 2] = [
    include_bytes!("../../../../tests/fixtures/aac-he.m4a"),
    include_bytes!("../../../../tests/fixtures/aac-he-v2.aac"),
];
const TOOLS: [&[u8]; 3] = [
    include_bytes!("../../../../tests/fixtures/aac-tools-48000-1.aac"),
    include_bytes!("../../../../tests/fixtures/aac-tools-44100-2.aac"),
    include_bytes!("../../../../tests/fixtures/aac-tools-48000-6.aac"),
];

fn sound_of(file: &[u8]) -> Result<Box<dyn Stream>> {
    crate::open(Box::new(Bytes(file.to_vec())), crate::Format::Aac)
}

fn rest_of(stream: &mut dyn Stream) -> Vec<f32> {
    let channels = stream.info().channels as usize;
    let mut out = vec![0.0; 777 * channels];
    let mut all = Vec::new();
    loop {
        match stream.read_float(&mut out).unwrap() {
            0 => return all,
            frames => all.extend_from_slice(&out[..frames * channels]),
        }
    }
}

#[test]
fn both_containers_sound_the_same() {
    let mut movie = sound_of(MOVIE).unwrap();
    let frames = movie.info().frames.unwrap() as usize;
    let whole = rest_of(&mut *movie);
    assert_eq!(whole.len(), frames * 2);
    assert_eq!(whole, rest_of(&mut *sound_of(ADTS).unwrap())[..frames * 2]);
    assert!(movie.damage().is_empty());
}

#[test]
fn a_seek_lands_on_the_sample() {
    for file in TOOLS
        .into_iter()
        .chain(HIGH_EFFICIENCY)
        .chain([MOVIE, ADTS])
    {
        let mut stream = sound_of(file).unwrap();
        let channels = stream.info().channels as usize;
        let whole = rest_of(&mut *stream);
        assert!(stream.damage().is_empty());
        let frames = whole.len() / channels;
        for frame in [frames - 1, 0, 1, 1023, 1024, frames / 2, frames / 3] {
            stream.seek(frame as u64).unwrap();
            assert!(
                rest_of(&mut *stream) == whole[frame * channels..],
                "{frame}"
            );
        }
        assert_eq!(stream.seek(frames as u64), Err(Error::PastEnd));
    }
}

#[test]
fn a_damaged_packet_is_silence_of_its_length() {
    let whole = rest_of(&mut *sound_of(ADTS).unwrap());
    let packet = PACKET_FRAMES as usize * 2;
    let (first, second) = (starts()[40], starts()[41]);
    let mut broken = ADTS.to_vec();
    broken[first + 7..second].fill(0);
    let mut stream = sound_of(&broken).unwrap();
    let played = rest_of(&mut *stream);
    assert_eq!(played.len(), whole.len());
    assert_eq!(played[..40 * packet], whole[..40 * packet]);
    assert!(played[40 * packet..41 * packet].iter().all(|&x| x == 0.0));
    assert_eq!(played[42 * packet..], whole[42 * packet..]);
    assert_eq!(stream.damage(), [40 * u64::from(PACKET_FRAMES)]);
}

#[test]
fn high_efficiency_plays_at_the_full_rate_in_stereo() {
    for (file, packets) in HIGH_EFFICIENCY.into_iter().zip([218, 44]) {
        let mut stream = sound_of(file).unwrap();
        assert_eq!(stream.info().sample_rate, 44_100);
        assert_eq!(stream.info().channels, 2);
        let whole = rest_of(&mut *stream);
        assert_eq!(whole.len(), packets * 2 * PACKET_FRAMES as usize * 2);
        assert!(stream.damage().is_empty());
    }
}

fn named_as(kind: [u8; 4]) -> Vec<u8> {
    const HINTED: [u8; 10] = [5, 0x80, 0x80, 0x80, 5, 0x13, 0x90, 0x56, 0xE5, 0xA0];
    const PADDING: usize = 6;
    let mut file = HIGH_EFFICIENCY[0].to_vec();
    let at = file
        .windows(HINTED.len())
        .position(|bytes| bytes == HINTED)
        .unwrap();
    file[at + 4] = 4;
    file[at + 5..][..4].copy_from_slice(&kind);
    file.copy_within(at + 10..at + 10 + PADDING, at + 9);
    file[at - 14] -= 1;
    file[at - 22] -= 1;
    file
}

#[test]
fn a_movie_that_names_high_efficiency_sounds_the_same() {
    let whole = rest_of(&mut *sound_of(HIGH_EFFICIENCY[0]).unwrap());
    assert!(rest_of(&mut *sound_of(&named_as([0x2B, 0x92, 0x08, 0x00])).unwrap()) == whole);
}

#[test]
fn highs_and_stereo_are_right_soon_after_a_damaged_packet() {
    const PACKET: usize = 2 * PACKET_FRAMES as usize;
    const DELAY: usize = 962;
    const DAMAGED: usize = 20;
    let file = HIGH_EFFICIENCY[1];
    let whole = rest_of(&mut *sound_of(file).unwrap());
    let starts = starts_of(file);
    let mut broken = file.to_vec();
    broken[starts[DAMAGED] + 7..starts[DAMAGED + 1]].fill(0);
    let mut stream = sound_of(&broken).unwrap();
    let played = rest_of(&mut *stream);
    let at = |packet: usize| packet * PACKET - DELAY;
    let of = |packet: usize| 2 * at(packet)..2 * at(packet + 1);
    assert_eq!(stream.damage(), [at(DAMAGED) as u64]);
    assert_eq!(played.len(), whole.len());
    assert!(played[..2 * at(DAMAGED)] == whole[..2 * at(DAMAGED)]);
    assert!(played[of(DAMAGED)].iter().all(|&x| x == 0.0));
    let agreement = |packet: usize| {
        let pairs = whole[of(packet)].iter().zip(&played[of(packet)]);
        let (level, wrong) = pairs.fold((0.0, 0.0), |(level, wrong), (x, y)| {
            (level + x * x, wrong + (x - y) * (x - y))
        });
        10.0 * (level / wrong).log10()
    };
    assert!(agreement(DAMAGED + 2) > 10.0);
    assert!(agreement(DAMAGED + 3) > 40.0);
}

#[test]
fn damage_anywhere_ends_without_a_panic() {
    let mut noise = 1u32;
    let mut random = || {
        noise ^= noise << 13;
        noise ^= noise >> 17;
        noise ^= noise << 5;
        noise as usize
    };
    for file in TOOLS.into_iter().chain(HIGH_EFFICIENCY) {
        for _ in 0..if cfg!(miri) { 1 } else { 200 } {
            let mut broken = file.to_vec();
            for _ in 0..1 + random() % 8 {
                let at = random() % broken.len();
                broken[at] = random() as u8;
            }
            broken.truncate(broken.len() - random() % 100);
            let Ok(mut stream) = sound_of(&broken) else {
                continue;
            };
            let mut out = vec![0.0; PACKET_FRAMES as usize * stream.info().channels as usize];
            while let Ok(1..) = stream.read_float(&mut out) {
                assert!(out.iter().all(|sample| sample.is_finite()));
            }
        }
    }
}

#[test]
fn stereo_kept_over_a_change_of_steps_and_highs_past_their_fill_do_not_panic() {
    for file in [
        &include_bytes!("../../fuzz/seeds/aac/high-other-steps")[..],
        include_bytes!("../../fuzz/seeds/aac/high-past-its-fill"),
    ] {
        let mut stream = sound_of(file).unwrap();
        rest_of(&mut *stream);
    }
}

#[test]
fn fill_of_any_length_is_passed_over() {
    let mut bits = String::from("110") + "1111" + "00000000" + &"0".repeat(14 * 8);
    bits += &"1100000".repeat(7);
    let fill: Vec<u8> = bits
        .as_bytes()
        .chunks(8)
        .map(|byte| byte.iter().fold(0, |all, bit| all << 1 | (bit - b'0')))
        .collect();
    let mut packets = open(ADTS).unwrap();
    let mut filled = Vec::new();
    for (packet, at) in all(&mut packets).into_iter().zip(starts()) {
        let size = 7 + fill.len() + packet.len();
        let mut head = ADTS[at..at + 7].to_vec();
        head[3] = head[3] & !3 | (size >> 11) as u8;
        head[4] = (size >> 3) as u8;
        head[5] = head[5] & 31 | (size << 5) as u8;
        filled.extend([head, fill.clone(), packet].concat());
    }
    let whole = rest_of(&mut *sound_of(ADTS).unwrap());
    assert!(rest_of(&mut *sound_of(&filled).unwrap()) == whole);
}

#[test]
fn every_band_joined_turns_intensity_as_each_band_joined_does() {
    let decoded = |mask: &str| {
        let one_band = "0".to_owned() + "00" + "0" + "000001" + "0";
        let left = "01111000".to_owned() + "0001" + "00001" + "0" + "000" + "10000";
        let right = "01111000".to_owned() + "1111" + "00001" + "0" + "000";
        let bits = ["001", "0000", "1", &one_band, mask, &left, &right, "111"].concat();
        let packet: Vec<u8> = bits
            .as_bytes()
            .chunks(8)
            .map(|byte| {
                let value = byte.iter().fold(0, |all, bit| all << 1 | (bit - b'0'));
                value << (8 - byte.len())
            })
            .collect();
        let mut decoder = decoder::Decoder::new(44_100, 2);
        let mut out = vec![0.0; super::PACKET_FRAMES as usize * 2];
        decoder.read(&packet, 0).unwrap();
        decoder.sound(&mut out).unwrap();
        out
    };
    let apart = decoded("00");
    assert!(apart.iter().any(|&sample| sample != 0.0));
    assert!(apart.chunks(2).all(|frame| frame[0] == frame[1]));
    for joined in ["10", "011"] {
        assert!(decoded(joined).chunks(2).all(|frame| frame[0] == -frame[1]));
    }
}

#[test]
fn the_codes_read_after_one_refill_fit_its_bits() {
    for (n, book) in books::TABLES.books[..10].iter().enumerate() {
        let (signs, codes) = if n < 4 {
            (4, decoder::QUADS_A_REFILL)
        } else {
            (2, decoder::PAIRS_A_REFILL)
        };
        assert!(
            codes as u32 * (book.longest() + signs) <= 56,
            "book {}",
            n + 1
        );
    }
}
