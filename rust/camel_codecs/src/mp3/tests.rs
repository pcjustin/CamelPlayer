// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::{Source, Stream};

const JOINT: &[u8] = include_bytes!("../../../../tests/fixtures/mp3-joint.mp3");
const JOINT_DECODE: &[u8] = include_bytes!("../../../../tests/fixtures/mp3-joint.f32");
const MPEG2: &[u8] = include_bytes!("../../../../tests/fixtures/mp3-mpeg2-mono.mp3");
const MPEG2_DECODE: &[u8] = include_bytes!("../../../../tests/fixtures/mp3-mpeg2-mono.f32");

struct Bytes(Vec<u8>);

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

fn floats(bytes: &[u8]) -> Vec<f32> {
    bytes
        .as_chunks::<4>()
        .0
        .iter()
        .map(|&b| f32::from_le_bytes(b))
        .collect()
}

/// Every frame of `file`, header frames too, decoded on their own.
fn frames(file: &[u8], mut decoder: Decoder) -> Vec<f32> {
    let mut out = Vec::new();
    let mut at = 0;
    while let Some(h) = file
        .get(at..at + 4)
        .and_then(|b| Header::parse([b[0], b[1], b[2], b[3]]))
    {
        let frame = &file[at..at + h.length()];
        if !matches!(
            frame.get(h.static_bytes()..h.static_bytes() + 4),
            Some(b"Info" | b"Xing")
        ) {
            decoder.decode(frame, &mut out).unwrap();
        }
        at += h.length();
    }
    out
}

fn worst(a: &[f32], b: &[f32]) -> f32 {
    assert_eq!(a.len(), b.len());
    a.iter()
        .zip(b)
        .map(|(x, y)| (x - y).abs())
        .fold(0.0, f32::max)
}

fn read_all(stream: &mut dyn Stream) -> Vec<f32> {
    let mut all = Vec::new();
    let mut buffer = vec![0.0; 1000 * stream.info().channels as usize];
    loop {
        let frames = stream.read_float(&mut buffer).unwrap();
        if frames == 0 {
            return all;
        }
        all.extend_from_slice(&buffer[..frames * stream.info().channels as usize]);
    }
}

// LAME's joint stereo with every window shape, and MPEG-2 mono at 22.05 kHz, against mpg123's float decode.
#[test]
fn lame_files_decode_as_mpg123_does() {
    for (file, decode) in [(JOINT, JOINT_DECODE), (MPEG2, MPEG2_DECODE)] {
        let expected = floats(decode);
        assert!(worst(&frames(file, Decoder::new()), &expected) < 1e-5);
        assert!(worst(&frames(file, Decoder::reference()), &expected) < 1e-5);
    }
}

#[test]
fn the_fast_transforms_keep_to_the_formulas() {
    for file in [JOINT, MPEG2] {
        assert!(
            worst(
                &frames(file, Decoder::new()),
                &frames(file, Decoder::reference())
            ) < 1e-6
        );
    }
}

#[test]
fn the_stream_trims_as_lame_declares_and_seeks_exactly() {
    let mut stream = open(Box::new(Bytes(JOINT.to_vec()))).unwrap();
    assert_eq!(stream.info().frames, Some(13230));
    let all = read_all(stream.as_mut());
    let raw = floats(JOINT_DECODE);
    assert!(worst(&all, &raw[(576 + 529) * 2..(576 + 529 + 13230) * 2]) < 1e-5);
    for target in [0u64, 1, 1151, 1152, 4000, 13229, 700] {
        stream.seek(target).unwrap();
        let mut two = [0.0; 2];
        assert_eq!(stream.read_float(&mut two), Ok(1));
        assert_eq!(two, all[target as usize * 2..][..2], "{target}");
    }
    assert_eq!(stream.seek(13230), Err(Error::PastEnd));

    let mut stream = open(Box::new(Bytes(MPEG2.to_vec()))).unwrap();
    assert_eq!(stream.info().frames, None);
    assert!(worst(&read_all(stream.as_mut()), &floats(MPEG2_DECODE)) < 1e-5);
}

// What is cut off or appended after encoding leaves the header's count wrong: the file plays to its end, behind tags.
#[test]
fn a_file_cut_short_or_appended_to_plays_what_it_holds() {
    let cut = [&JOINT[..JOINT.len() - 700], b"TAG", &[0; 125]].concat();
    let mut stream = open(Box::new(Bytes(cut))).unwrap();
    assert_eq!(stream.info().frames, None);
    assert!(read_all(stream.as_mut()).len() < 13230 * 2);

    let tag = [b"ID3\x04\0\0\0\0\0\x05", &[0; 5][..]].concat();
    let longer = [&tag, JOINT, MPEG2, JOINT].concat();
    let mut stream = open(Box::new(Bytes(longer))).unwrap();
    assert_eq!(stream.info().frames, None);
    let all = read_all(stream.as_mut());
    // The second file's Info frame plays as the silence it holds; the MPEG-2 frames are not this stream's.
    assert_eq!(all.len(), (14976 + 1152 + 14976 - 1105) * 2);
}

// A LAME tag named in another case or by another encoder whose CRC holds, and a header whose byte count is off but
// whose frames are all there, still trim as mpg123 does.
#[test]
fn the_padding_goes_when_the_counted_frames_are_all_there() {
    let info = JOINT.windows(4).position(|w| w == b"Info").unwrap();
    let mut renamed = JOINT.to_vec();
    renamed[info + 120..info + 124].copy_from_slice(b"Lame");
    let stream = open(Box::new(Bytes(renamed.clone()))).unwrap();
    assert_eq!(stream.info().frames, Some(13230));
    renamed[info + 120..info + 124].copy_from_slice(b"SIT4");
    assert_eq!(
        open(Box::new(Bytes(renamed.clone())))
            .unwrap()
            .info()
            .frames,
        Some(14976)
    );
    let crc = renamed[..info + 154].iter().fold(0u16, |crc, &byte| {
        (0..8).fold(crc ^ u16::from(byte), |crc, _| {
            (crc >> 1) ^ if crc & 1 != 0 { 0xA001 } else { 0 }
        })
    });
    renamed[info + 154..info + 156].copy_from_slice(&crc.to_be_bytes());
    assert_eq!(
        open(Box::new(Bytes(renamed))).unwrap().info().frames,
        Some(13230)
    );

    let mut miscounted = JOINT.to_vec();
    miscounted[info + 15] ^= 1;
    let mut stream = open(Box::new(Bytes(miscounted.clone()))).unwrap();
    assert_eq!(stream.info().frames, None);
    let all = read_all(stream.as_mut());
    assert_eq!(all.len(), 13230 * 2);
    stream.seek(13229).unwrap();
    let mut out = [0.0; 4];
    assert_eq!(stream.read_float(&mut out), Ok(1));
    assert_eq!(out[..2], all[13229 * 2..]);

    let longer = [&miscounted[..], &JOINT[417..]].concat();
    assert!(read_all(open(Box::new(Bytes(longer))).unwrap().as_mut()).len() > 13230 * 2);
}

#[test]
fn a_frame_that_does_not_decode_plays_as_silence() {
    let mut file = JOINT.to_vec();
    let second = Header::parse([file[0], file[1], file[2], file[3]])
        .unwrap()
        .length();
    file[second + 6..second + 32].fill(0xFF);
    let mut stream = open(Box::new(Bytes(file))).unwrap();
    assert_eq!(read_all(stream.as_mut()).len(), 13230 * 2);
}

#[test]
fn no_flipped_bit_or_cut_panics() {
    let mut file = JOINT[..1500].to_vec();
    for bit in 0..file.len() * 8 {
        file[bit / 8] ^= 1 << (bit % 8);
        if let Ok(mut stream) = open(Box::new(Bytes(file.clone()))) {
            let mut buffer = [0.0; 4096];
            while let Ok(1..) = stream.read_float(&mut buffer) {}
            let _ = stream.seek(1500);
        }
        file[bit / 8] ^= 1 << (bit % 8);
    }
    for end in 0..JOINT.len() {
        if let Ok(mut stream) = open(Box::new(Bytes(JOINT[..end].to_vec()))) {
            let mut buffer = [0.0; 4096];
            while let Ok(1..) = stream.read_float(&mut buffer) {}
        }
    }
}

#[test]
fn a_seek_past_a_free_format_frame_does_not_panic() {
    let mut file = MPEG2.to_vec();
    let mut at = 0;
    for _ in 0..4 {
        at += Header::parse(file[at..at + 4].try_into().unwrap())
            .unwrap()
            .length();
    }
    file[at + 2] &= 0x0C;
    if let Ok(mut stream) = open(Box::new(Bytes(file))) {
        let _ = stream.seek(10 * 576);
    }
}

#[test]
fn every_book_is_a_complete_prefix_code() {
    let kraft = |lengths: &mut dyn Iterator<Item = u8>| {
        lengths.map(|l| 0.5f64.powi(i32::from(l))).sum::<f64>()
    };
    for (table, &(pairs, _)) in BIG_VALUES.iter().enumerate() {
        if !pairs.is_empty() {
            assert_eq!(kraft(&mut pairs.iter().map(|p| p.2)), 1.0, "table {table}");
        }
    }
    for quads in [&QUADS_A, &QUADS_B] {
        assert_eq!(kraft(&mut quads.iter().map(|q| q.1)), 1.0);
    }
    for (long, short) in LONG_BANDS.iter().zip(&SHORT_BANDS) {
        assert!(long.is_sorted() && short.is_sorted());
        assert_eq!((long[22], short[13]), (576, 192));
    }
}

#[derive(Default)]
struct Writer {
    bits: Vec<bool>,
}

impl Writer {
    fn put(&mut self, value: u32, count: u32) {
        self.bits
            .extend((0..count).rev().map(|bit| value >> bit & 1 == 1));
    }
}

fn frame_with_windows_apart(mode: u8) -> Vec<u8> {
    let mut out = Writer::default();
    out.put(0, 9 + 3 + 8);
    for _ in 0..2 {
        for short in [true, false] {
            out.put(3, 12);
            out.put(1, 9);
            out.put(210, 8);
            out.put(0, 4);
            out.put(u32::from(short), 1);
            if short {
                out.put(2, 2);
                out.put(0, 1);
                out.put(1, 5);
                out.put(0, 5 + 9);
            } else {
                out.put(1, 5);
                out.put(0, 10 + 7);
            }
            out.put(0, 3);
        }
    }
    for _ in 0..4 {
        out.put(0b010, 3);
    }
    let mut frame = vec![0xFF, 0xFB, 0x90, mode << 6];
    frame.extend(out.bits.chunks(8).map(|byte| {
        byte.iter()
            .enumerate()
            .fold(0, |all, (at, &bit)| all | u8::from(bit) << (7 - at))
    }));
    frame.resize(417, 0);
    frame
}

#[test]
fn joint_stereo_frames_coded_left_and_right_may_differ_in_windows() {
    let decode = |mode| {
        let (mut decoder, mut out) = (Decoder::new(), Vec::new());
        decoder
            .decode(&frame_with_windows_apart(mode), &mut out)
            .unwrap();
        assert!(!decoder.damaged, "{mode}");
        out
    };
    let stereo = decode(0);
    assert!(stereo.iter().any(|&sample| sample != 0.0));
    assert_eq!(decode(1), stereo);
}

/// A stereo frame whose first granule has one pair of lines on its left, `quads` its table of quads and `stuffing` ones
/// behind them.
fn frame_with_a_pair(gain: u32, big_values: u32, quads: u32, stuffing: u32) -> Vec<u8> {
    let mut out = Writer::default();
    out.put(0, 9 + 3 + 8);
    for granule in 0..4 {
        let first = u32::from(granule == 0);
        out.put(first * (big_values * 3 + stuffing), 12);
        out.put(first * big_values, 9);
        out.put(gain, 8);
        out.put(0, 4 + 1);
        out.put(1, 5);
        out.put(0, 10 + 7 + 2);
        out.put(quads, 1);
    }
    if big_values > 0 {
        out.put(0b010, 3);
    }
    out.put(!0, stuffing);
    let mut frame = vec![0xFF, 0xFB, 0x90, 0];
    frame.extend(out.bits.chunks(8).map(|byte| {
        byte.iter()
            .enumerate()
            .fold(0, |all, (at, &bit)| all | u8::from(bit) << (7 - at))
    }));
    frame.resize(417, 0);
    frame
}

#[test]
fn stuffing_shorter_than_a_quad_is_no_damage() {
    for (big_values, stuffing) in [(1, 1), (1, 2), (1, 3), (0, 2)] {
        let decode = |stuffing| {
            let (mut decoder, mut out) = (Decoder::new(), Vec::new());
            let frame = frame_with_a_pair(210, big_values, 1, stuffing);
            decoder.decode(&frame, &mut out).unwrap();
            assert!(!decoder.damaged, "{big_values} {stuffing}");
            out
        };
        assert_eq!(decode(stuffing), decode(0));
    }
}

#[test]
fn frames_lost_to_their_headers_keep_their_places_in_a_constant_bitrate() {
    let whole: Vec<u8> = (0..220)
        .flat_map(|n| frame_with_a_pair(150 + n % 90, 1, 0, 0))
        .collect();
    let decode = |file: &[u8], from: u64| {
        let mut stream = open(Box::new(Bytes(file.to_vec()))).unwrap();
        stream.seek(from).unwrap();
        (read_all(stream.as_mut()), stream.damage())
    };
    let sound = decode(&whole, 0).0;
    let mut file = whole.clone();
    for n in [10, 11, 40] {
        file[n * 417..n * 417 + 4].fill(0);
    }
    let (all, damage) = decode(&file, 0);
    assert_eq!(damage, [10 * 1152, 40 * 1152]);
    assert_eq!(all.len(), sound.len());
    assert!(
        all[..10 * 2304] == sound[..10 * 2304]
            && all[13 * 2304..40 * 2304] == sound[13 * 2304..40 * 2304]
    );
    assert!(all[42 * 2304..] == sound[42 * 2304..]);
    assert!(all[11 * 2304..12 * 2304]
        .iter()
        .all(|&sample| sample == 0.0));
    for frame in [10, 11, 12, 39, 41, 150, 219] {
        let at = frame * 1152 + 7;
        assert!(decode(&file, at).0 == all[at as usize * 2..], "{frame}");
    }
}

#[test]
fn a_frame_lost_to_its_header_is_recorded_and_its_bytes_are_not_taken_from_others() {
    let mut file = JOINT.to_vec();
    file[4178..4182].fill(0);
    let mut stream = open(Box::new(Bytes(file))).unwrap();
    let mut all = Vec::new();
    let mut buffer = [0.0; 2000];
    while let Ok(frames @ 1..) = stream.read_float(&mut buffer) {
        all.extend_from_slice(&buffer[..frames * 2]);
    }
    let end = 10 * 1152 - 1105;
    assert!(all[(end - 96) * 2..end * 2]
        .iter()
        .all(|&sample| sample == 0.0));
    assert_eq!(stream.damage(), [9 * 1152 - 1105]);
    let after = all[end * 2..].to_vec();
    stream.seek(end as u64).unwrap();
    let frames = stream.read_float(&mut buffer).unwrap();
    assert_eq!(buffer[..frames * 2], after[..frames * 2]);
}

#[test]
fn a_file_joined_behind_a_large_tag_plays_on() {
    let tag = [b"ID3\x04\0\0", &[0, 6, 13, 32][..], &vec![0; 100_000]].concat();
    let joined = [JOINT, &tag, JOINT].concat();
    let mut stream = open(Box::new(Bytes(joined))).unwrap();
    assert_eq!(
        read_all(stream.as_mut()).len(),
        (14976 + 1152 + 14976 - 1105) * 2
    );
    assert_eq!(stream.damage(), [0; 0]);

    let zeroed = [JOINT, &vec![0; 100_000], JOINT].concat();
    let mut stream = open(Box::new(Bytes(zeroed))).unwrap();
    assert_eq!(
        read_all(stream.as_mut()).len(),
        (14976 + 1152 + 14976 - 1105) * 2
    );
    assert_eq!(stream.damage(), [14976 - 1105]);
}
