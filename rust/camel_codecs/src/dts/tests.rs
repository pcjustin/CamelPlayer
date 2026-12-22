// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;

/// 14-bit little-endian frames, 6 channels, and FFmpeg's decode of them.
const CD: &[u8] = include_bytes!("../../../../tests/fixtures/dts-cd.wav");
const CD_DECODE: &[u8] = include_bytes!("../../../../tests/fixtures/dts-cd.f32");
/// 16-bit big-endian frames of 5.1 at 48 kHz, and FFmpeg's decode of them as 32-bit integers.
const SURROUND: &[u8] = include_bytes!("../../../../tests/fixtures/dts-51-lfe.bin");
const SURROUND_DECODE: &[u8] = include_bytes!("../../../../tests/fixtures/dts-51-lfe.s32");
/// 16-bit big-endian stereo frames.
const STEREO: &[u8] = include_bytes!("../../../../tests/fixtures/dts-stereo.bin");

fn decode_all(bytes: &[u8]) -> Result<Vec<Decoded>> {
    let mut decoder = Decoder::new();
    let mut frames = Vec::new();
    let mut at = 0;
    while let Some((start, _)) = find_sync(bytes, at) {
        frames.push(decoder.decode(&bytes[start..])?);
        at = start + frame_info(&bytes[start..])?.container_bytes;
    }
    Ok(frames)
}

fn samples(frames: &[Decoded]) -> Vec<f32> {
    frames
        .iter()
        .flat_map(|f| f.samples.iter().copied())
        .collect()
}

#[test]
fn a_dts_cd_decodes_as_ffmpeg_does() {
    let frames = decode_all(&CD[44..]).unwrap();
    assert_eq!(frames.len(), 43);
    for f in &frames {
        assert_eq!(
            (f.channels, f.channel_mask, f.frames, f.sample_rate),
            (6, 0x3f, 512, 44100)
        );
    }
    let ours = samples(&frames);
    let reference: Vec<f32> = CD_DECODE
        .as_chunks::<4>()
        .0
        .iter()
        .map(|&b| f32::from_le_bytes(b))
        .collect();
    assert_eq!(ours.len(), reference.len());
    let worst = ours
        .iter()
        .zip(&reference)
        .map(|(a, b)| (a - b).abs())
        .fold(0.0, f32::max);
    assert!(worst < 1e-5, "{worst}");
}

#[test]
fn surround_at_48_khz_decodes_as_ffmpeg_does() {
    let frames = decode_all(SURROUND).unwrap();
    assert_eq!(frames.len(), 10);
    for f in &frames {
        assert_eq!(
            (f.channels, f.channel_mask, f.sample_rate),
            (6, 0x3f, 48000)
        );
    }
    let ours = samples(&frames);
    let reference = SURROUND_DECODE.as_chunks::<4>().0;
    assert_eq!(ours.len(), reference.len());
    let worst = ours
        .iter()
        .zip(reference)
        .map(|(a, &b)| (f64::from(*a) - f64::from(i32::from_le_bytes(b)) / 2_147_483_648.0).abs())
        .fold(0.0, f64::max);
    assert!(worst < 1e-5, "{worst}");
}

/// `stream`, 16-bit big-endian, in each of the four packings; a 14-bit frame starts on a word.
fn packings(stream: &[u8]) -> [Vec<u8>; 4] {
    let words14 = |little: bool| {
        let mut out = Vec::new();
        let mut at = 0;
        while at < stream.len() {
            let size = frame_info(&stream[at..]).unwrap().container_bytes;
            let (mut acc, mut held) = (0u64, 0);
            for &byte in stream[at..at + size].iter().chain(&[0; 2]) {
                acc = acc << 8 | u64::from(byte);
                held += 8;
                if held >= 14 {
                    held -= 14;
                    let word = (acc >> held) as u16 & 0x3fff;
                    let word = word | if word & 0x2000 != 0 { 0xc000 } else { 0 };
                    out.extend(if little {
                        word.to_le_bytes()
                    } else {
                        word.to_be_bytes()
                    });
                }
            }
            at += size;
        }
        out
    };
    let swapped = stream
        .as_chunks::<2>()
        .0
        .iter()
        .flat_map(|w| [w[1], w[0]])
        .collect();
    [stream.to_vec(), swapped, words14(false), words14(true)]
}

#[test]
fn every_packing_decodes_alike() {
    let expected = samples(&decode_all(STEREO).unwrap());
    assert_eq!(expected.len(), 5 * 512 * 2);
    for (packing, bytes) in packings(STEREO).iter().enumerate() {
        assert_eq!(
            samples(&decode_all(bytes).unwrap()),
            expected,
            "packing {packing}"
        );
    }
}

#[test]
fn a_cut_or_damaged_frame_is_an_error_that_keeps_the_filters() {
    let size = frame_info(STEREO).unwrap().container_bytes;
    let (first, second) = (&STEREO[..size], &STEREO[size..2 * size]);
    let mut reference = Decoder::new();
    reference.decode(first).unwrap();
    let expected = reference.decode(second).unwrap().samples;

    let mut decoder = Decoder::new();
    decoder.decode(first).unwrap();
    for len in 0..size {
        assert!(decoder.decode(&first[..len]).is_err(), "{len} bytes");
    }
    let mut damaged = first.to_vec();
    damaged[size - 2] ^= 0xff; // in the last DSYNC
    assert!(decoder.decode(&damaged).is_err());
    assert_eq!(decoder.decode(second).unwrap().samples, expected);
}

#[test]
fn no_flipped_bit_panics() {
    let size = frame_info(STEREO).unwrap().container_bytes;
    let mut frame = STEREO[..size].to_vec();
    let mut decoder = Decoder::new();
    for bit in 0..size * 8 {
        frame[bit / 8] ^= 1 << (bit % 8);
        let _ = decoder.decode(&frame);
        frame[bit / 8] ^= 1 << (bit % 8);
    }
}

#[test]
fn every_book_is_a_complete_prefix_code() {
    let all = TMODE_BOOKS
        .iter()
        .chain(&ABITS_BOOKS)
        .chain(&SCALES_BOOKS)
        .chain(&AUDIO_BOOKS);
    for (n, book) in all.enumerate() {
        let kraft: f64 = book
            .iter()
            .map(|&(_, length, _)| 0.5f64.powi(i32::from(length)))
            .sum();
        assert_eq!(kraft, 1.0, "book {n}");
    }
}
