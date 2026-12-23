// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::mp4::tests::{boxed, movie_of, Bytes, Movie};

fn open(bytes: &[u8]) -> Result<Box<dyn Stream>> {
    super::open(Box::new(Bytes(bytes.to_vec())))
}

fn numbers(mut state: u32) -> impl FnMut() -> u32 {
    move || {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        state
    }
}

#[derive(Default)]
struct Writer {
    bytes: Vec<u8>,
    bits: usize,
}

impl Writer {
    fn put(&mut self, value: u32, bits: u32) {
        for bit in (0..bits).rev() {
            if self.bits.is_multiple_of(8) {
                self.bytes.push(0);
            }
            let byte = self.bytes.last_mut().unwrap();
            *byte |= (value >> bit & 1) as u8 * (0x80 >> (self.bits % 8));
            self.bits += 1;
        }
    }
}

/// A packet of samples that are not compressed, each channel in ALAC's order.
fn plain_packet(samples: &[Vec<i32>], bits: u32, packet_frames: usize) -> Vec<u8> {
    let mut out = Writer::default();
    let elements: &[usize] = match samples.len() {
        1 => &[1],
        2 => &[2],
        3 => &[1, 2],
        4 => &[1, 2, 1],
        5 => &[1, 2, 2],
        6 => &[1, 2, 2, 1],
        7 => &[1, 2, 2, 1, 1],
        _ => &[1, 2, 2, 2, 1],
    };
    let mut channel = 0;
    for &count in elements {
        // Filling and data, which are passed over.
        out.put(6, 3);
        out.put(2, 4);
        out.put(0xFFFF, 16);
        out.put(6, 3);
        out.put(0xF00, 12);
        out.put(0, 14 * 8 - 96);
        (0..3).for_each(|_| out.put(0, 32));
        out.put(4, 3);
        out.put(0, 4);
        out.put(1, 1);
        out.put(3, 8);
        while out.bits % 8 != 0 {
            out.put(0, 1);
        }
        out.put(0xFF_FFFF, 24);

        out.put(u32::from(count == 2), 3);
        out.put(0, 16);
        let frames = samples[0].len();
        let partial = frames < packet_frames;
        out.put(u32::from(partial), 1);
        out.put(1, 3);
        if partial {
            out.put(frames as u32, 32);
        }
        for frame in 0..frames {
            for channel in &samples[channel..channel + count] {
                out.put(channel[frame] as u32 & (u32::MAX >> (32 - bits)), bits);
            }
        }
        channel += count;
    }
    out.put(7, 3);
    out.bytes
}

fn cookie(packet_frames: u32, bits: u8, channels: u8, rate: u32) -> Vec<u8> {
    let mut out = vec![0; 4];
    out.extend(packet_frames.to_be_bytes());
    out.extend([0, bits, 40, 10, 14, channels, 0, 255]);
    out.extend([0; 8]);
    out.extend(rate.to_be_bytes());
    boxed(b"alac", &out)
}

/// A file of plain packets and its samples in WAVE's order.
fn file(frames: usize, channels: usize, bits: u32, shape: &Movie) -> (Vec<u8>, Vec<i32>) {
    const PACKET: usize = 256;
    let mut next = numbers(3);
    let samples: Vec<Vec<i32>> = (0..channels)
        .map(|_| (0..frames).map(|_| signed(next() as i32, bits)).collect())
        .collect();
    let packets: Vec<Vec<u8>> = (0..frames)
        .step_by(PACKET)
        .map(|at| {
            let part = |channel: &Vec<i32>| channel[at..frames.min(at + PACKET)].to_vec();
            plain_packet(&samples.iter().map(part).collect::<Vec<_>>(), bits, PACKET)
        })
        .collect();
    let cookie = cookie(PACKET as u32, bits as u8, channels as u8, 96_000);
    let order = Config::read(cookie[8..].first_chunk().unwrap())
        .unwrap()
        .order()
        .0;
    let mut wanted = vec![0; frames * channels];
    for (samples, place) in samples.iter().zip(order) {
        for (frame, &sample) in samples.iter().enumerate() {
            wanted[frame * channels + place] = sample;
        }
    }
    let whole = (frames / PACKET) as u32;
    let mut times = vec![(whole, PACKET as u32)];
    if !frames.is_multiple_of(PACKET) {
        times.push((1, (frames % PACKET) as u32));
    }
    (movie_of(shape, &cookie, 96_000, &packets, &times), wanted)
}

fn decode(stream: &mut dyn Stream, step: usize) -> (Vec<i32>, Option<Error>) {
    let channels = stream.info().channels as usize;
    let mut out = vec![0; step * channels];
    let mut all = Vec::new();
    loop {
        match stream.read(&mut out) {
            Ok(0) => return (all, None),
            Ok(frames) => all.extend(&out[..frames * channels]),
            Err(error) => return (all, Some(error)),
        }
    }
}

fn plays(file: &[u8], wanted: &[i32], channels: usize) {
    let mut stream = open(file).unwrap();
    let frames = wanted.len() / channels;
    assert_eq!(stream.info().frames, Some(frames as u64));
    for step in [4096, 100, 1000] {
        let (samples, error) = decode(&mut *stream, step);
        assert_eq!(error, None);
        assert!(samples == wanted, "{step}");
        stream.seek(0).unwrap();
    }
    let mut next = numbers(11);
    let ends = [0, 1, 255, 256, frames - 1].into_iter();
    for target in ends.chain((0..40).map(|_| next() as usize % frames)) {
        stream.seek(target as u64).unwrap();
        let mut out = vec![0; 700 * channels];
        let got = stream.read(&mut out).unwrap();
        assert_eq!(got, 700.min(frames - target));
        assert!(out[..got * channels] == wanted[target * channels..][..got * channels]);
    }
    assert_eq!(stream.seek(frames as u64), Err(Error::PastEnd));
}

#[test]
fn every_number_of_channels_plays_in_waves_order() {
    for channels in 1..=8 {
        for bits in [16, 24] {
            let (file, wanted) = file(3000, channels, bits, &Movie::default());
            plays(&file, &wanted, channels);
            let info = open(&file).unwrap().info().clone();
            assert_eq!((info.sample_rate, info.bits_per_sample), (96_000, bits));
            assert_eq!(info.channels, channels as u32);
            let speakers = [0, 0, 7, 0x107, 0x37, 0x3F, 0x70F, 0x6CF][channels - 1];
            assert_eq!(info.channel_mask, speakers);
        }
    }
}

#[test]
fn a_movie_of_any_shape_plays() {
    let shapes = [
        Movie {
            sound_first: true,
            ..Movie::default()
        },
        Movie {
            wide: true,
            ..Movie::default()
        },
        Movie {
            per_chunk: 1,
            ..Movie::default()
        },
        Movie {
            per_chunk: 100,
            ..Movie::default()
        },
        Movie {
            wave: true,
            ..Movie::default()
        },
        // The whole track, in the movie's 1/600 of a second.
        Movie {
            edits: vec![(19, 0)],
            ..Movie::default()
        },
        Movie {
            edits: vec![(60, -1), (19, 0)],
            wide: true,
            ..Movie::default()
        },
        // Edits that are passed over: two that play, and one behind the end.
        Movie {
            edits: vec![(5, 0), (5, 1000)],
            ..Movie::default()
        },
        Movie {
            edits: vec![(5, 3072)],
            ..Movie::default()
        },
    ];
    for shape in shapes {
        let (file, wanted) = file(3072, 2, 16, &shape);
        plays(&file, &wanted, 2);
    }
    let shape = Movie {
        edits: vec![(10, 500)],
        ..Movie::default()
    };
    let (file, wanted) = file(3072, 2, 16, &shape);
    plays(&file, &wanted[1000..1000 + 3200], 2);
}

// Twice the sample rate, as some muxers count.
#[test]
fn times_finer_than_frames_are_counted_in_frames() {
    let edited = Movie {
        edits: vec![(10, 1000)],
        ..Movie::default()
    };
    for (shape, from, frames) in [(Movie::default(), 0, 600), (edited, 500, 100)] {
        let packets = vec![plain_packet(&[(0..300).collect()], 16, 300); 2];
        let cookie = cookie(300, 16, 1, 6000);
        let file = movie_of(&shape, &cookie, 12_000, &packets, &[(2, 600)]);
        let wanted: Vec<i32> = (0..300).chain(0..300).collect();
        let (samples, error) = decode(&mut *open(&file).unwrap(), 4096);
        assert_eq!(error, None);
        assert!(samples == wanted[from..from + frames]);
    }
}

#[test]
fn a_file_cut_short_plays_what_it_has_and_tells() {
    let (file, wanted) = file(3000, 2, 16, &Movie::default());
    let mut cut = open(&file[..file.len() - 1500]).unwrap();
    let (samples, error) = decode(&mut *cut, 1000);
    assert_eq!(error, Some(ENDS_EARLY));
    assert!(samples.len() > 2 * 2048 && wanted.starts_with(&samples));
}

#[test]
fn what_is_not_played_is_refused() {
    let shape = Movie::default();
    let refused = |cookie: &[u8], scale| {
        open(&movie_of(&shape, cookie, scale, &[vec![0; 9]], &[(1, 9)]))
            .err()
            .unwrap()
    };
    for (bits, channels) in [(20, 2), (32, 2), (16, 0), (16, 9)] {
        let refused = refused(&cookie(256, bits, channels, 96_000), 96_000);
        assert!(
            matches!(refused, Error::Unsupported(_)),
            "{bits} {channels}"
        );
    }
    assert!(matches!(
        refused(&cookie(256, 16, 2, 96_000), 100_000),
        Error::Unsupported(_)
    ));
    for cookie in [
        cookie(0, 16, 2, 96_000),
        cookie(8, 16, 2, 96_000),
        cookie(256, 16, 2, 0),
        boxed(b"alac", b"short"),
        vec![],
    ] {
        assert!(matches!(refused(&cookie, 96_000), Error::Corrupt(_)));
    }
    assert!(matches!(open(b"\0\0\0\x08ftyp"), Err(Error::Corrupt(_))));
    // A packet of nothing is damaged, and plays as silence.
    for first in [0xFF, 0x40, 0xA0] {
        let mut empty = open(&movie_of(
            &shape,
            &cookie(256, 16, 2, 96_000),
            96_000,
            &[vec![first; 9]],
            &[(1, 9)],
        ))
        .unwrap();
        let mut out = [1; 64];
        assert_eq!(empty.read(&mut out), Ok(9), "{first:x}");
        assert_eq!((&out[..18], empty.damage()), (&[0; 18][..], vec![0]));
    }
}

// Encoded by others; Symphonia decodes them to the same samples.
#[test]
fn compressed_files_give_the_samples_others_do() {
    let files: [(&[u8], u32, u32, usize, u64); 4] = [
        (
            include_bytes!("../../../../tests/fixtures/alac-16-44.1k.m4a"),
            44_100,
            16,
            22_050,
            5_692_622_329_104_435_401,
        ),
        (
            include_bytes!("../../../../tests/fixtures/alac-24-96k.m4a"),
            96_000,
            24,
            24_000,
            10_849_332_658_381_335_162,
        ),
        (
            include_bytes!("../../../../tests/fixtures/alac-24-192k.m4a"),
            192_000,
            24,
            48_000,
            17_129_456_640_693_767_000,
        ),
        (
            include_bytes!("../../../../tests/fixtures/alac-short.m4a"),
            44_100,
            16,
            4_410,
            3_912_181_834_011_093_525,
        ),
    ];
    for (file, rate, bits, frames, hash) in files {
        let mut stream = open(file).unwrap();
        let info = stream.info().clone();
        assert_eq!((info.sample_rate, info.bits_per_sample), (rate, bits));
        let (samples, error) = decode(&mut *stream, 4096);
        assert_eq!(error, None);
        let found = samples
            .iter()
            .fold(0xCBF2_9CE4_8422_2325u64, |hash, &sample| {
                (hash ^ u64::from(sample as u32)).wrapping_mul(0x100_0000_01B3)
            });
        assert_eq!(
            (samples.len() / info.channels as usize, found),
            (frames, hash)
        );
        plays(file, &samples, info.channels as usize);
    }
}

#[test]
fn damaged_files_do_no_harm() {
    let fixture = include_bytes!("../../../../tests/fixtures/alac-short.m4a");
    let files = [fixture.to_vec(), file(1000, 3, 24, &Movie::default()).0];
    let mut next = numbers(9);
    for round in 0..1000 {
        let mut damaged = files[round % 2].clone();
        for _ in 0..1 + next() % 4 {
            let values = [next() as u8, 0, 1, 0x7F, 0xFF];
            // The header more often than the sound.
            let most = if next().is_multiple_of(2) {
                1500
            } else {
                usize::MAX
            };
            let at = next() as usize % damaged.len().min(most);
            damaged[at] = values[next() as usize % values.len()];
        }
        if let Ok(mut stream) = open(&damaged) {
            for target in [next() % 3000, 0] {
                let _ = decode(&mut *stream, 1000);
                let _ = stream.seek(target.into());
            }
        }
    }
}
