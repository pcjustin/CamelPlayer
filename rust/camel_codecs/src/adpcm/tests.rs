// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::Format;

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

type File = (&'static [u8], u32, u64, u64);

// Written by libsndfile; its samples, dr_wav's and macOS's are the same, but for `ima4`, where macOS differs. With the
// channels, the frames and a hash of the samples.
const FILES: [File; 5] = [
    (
        include_bytes!("../../fuzz/seeds/adpcm/ima1.wav"),
        1,
        1515,
        0x3625_a710_d7f4_0d11,
    ),
    (
        include_bytes!("../../fuzz/seeds/adpcm/ima2.wav"),
        2,
        1515,
        0xfdc7_71af_f238_40db,
    ),
    (
        include_bytes!("../../fuzz/seeds/adpcm/ms1.wav"),
        1,
        1300,
        0xce1a_fcaa_4c86_56b3,
    ),
    (
        include_bytes!("../../fuzz/seeds/adpcm/ms2.wav"),
        2,
        1300,
        0xa631_9132_8331_b453,
    ),
    (
        include_bytes!("../../fuzz/seeds/adpcm/ima4.aifc"),
        2,
        1344,
        0x85eb_26aa_0d88_3888,
    ),
];
const IMA: usize = 1;
const MICROSOFT: usize = 3;

fn open(bytes: &[u8]) -> Result<Box<dyn Stream>> {
    let format = match bytes.starts_with(b"FORM") {
        true => Format::Aiff,
        false => Format::Adpcm,
    };
    crate::open(Box::new(Bytes(bytes.to_vec())), format)
}

fn decode(stream: &mut dyn Stream, step: usize) -> (Vec<i32>, Option<Error>) {
    let channels = stream.info().channels as usize;
    let (mut all, mut out) = (Vec::new(), vec![0; step * channels]);
    loop {
        match stream.read(&mut out) {
            Ok(0) => return (all, None),
            Ok(frames) => all.extend_from_slice(&out[..frames * channels]),
            Err(error) => return (all, Some(error)),
        }
    }
}

fn at(bytes: &[u8], name: &[u8]) -> usize {
    bytes.windows(4).position(|here| here == name).unwrap()
}

/// `file` with `value` at so many bytes into the chunk `name`.
fn with(file: &[u8], name: &[u8], offset: usize, value: &[u8]) -> Vec<u8> {
    let mut bytes = file.to_vec();
    let start = at(file, name) + 8 + offset;
    bytes[start..start + value.len()].copy_from_slice(value);
    bytes
}

#[test]
fn files_decode_to_the_samples_other_decoders_give() {
    for (file, channels, frames, expected) in FILES {
        for step in [4096, 64, 7] {
            let mut stream = open(file).unwrap();
            let info = stream.info().clone();
            assert_eq!((info.channels, info.bits_per_sample), (channels, 16));
            assert_eq!((info.sample_rate, info.frames), (11_025, Some(frames)));
            let (samples, error) = decode(&mut *stream, step);
            assert_eq!(error, None);
            assert_eq!(samples.len() as u64, frames * u64::from(channels));
            let hash = samples.iter().fold(0xcbf2_9ce4_8422_2325, |hash, &sample| {
                (hash ^ u64::from(sample as u32)).wrapping_mul(0x0100_0000_01b3)
            });
            assert_eq!(hash, expected, "{channels} channels, {frames} frames");
        }
    }
}

#[test]
fn a_seek_is_exact() {
    for (file, channels, frames, _) in FILES {
        let channels = channels as usize;
        let whole = decode(&mut *open(file).unwrap(), 4096).0;
        let mut stream = open(file).unwrap();
        let mut out = vec![0; 3 * channels];
        for frame in (0..frames).rev().step_by(11).chain(0..20) {
            stream.seek(frame).unwrap();
            let got = stream.read(&mut out).unwrap();
            let start = frame as usize * channels;
            assert_eq!(out[..got * channels], whole[start..][..got * channels]);
        }
        assert_eq!(stream.seek(frames), Err(Error::PastEnd));
    }
}

#[test]
fn the_fact_chunk_ends_the_sound_in_the_last_block_only() {
    let frames = |told: u32| {
        let bytes = with(FILES[MICROSOFT].0, b"fact", 0, &told.to_le_bytes());
        open(&bytes).unwrap().info().frames
    };
    assert_eq!(frames(1_300), Some(1_300));
    assert_eq!(frames(1_001), Some(1_001));
    for elsewhere in [0, 1, 650, 1_000, 1_500, 2_600, u32::MAX] {
        assert_eq!(frames(elsewhere), Some(1_500));
    }
}

#[test]
fn a_short_last_block_plays_to_its_end() {
    for (nth, cut, frames) in [
        (IMA, 8, 1_507),
        (MICROSOFT, 10, 1_490),
        (MICROSOFT, 500, 1_000),
    ] {
        let (file, channels, ..) = FILES[nth];
        let start = at(file, b"data") + 8;
        let length = file.len() - start - cut;
        let bytes = with(file, b"fact", 0, &[0; 4]);
        let mut bytes = with(&bytes, b"data", 0, &[]);
        bytes.truncate(start + length);
        bytes[start - 4..start].copy_from_slice(&(length as u32).to_le_bytes());
        let mut stream = open(&bytes).unwrap();
        assert_eq!(stream.info().frames, Some(frames));
        let (samples, error) = decode(&mut *stream, 100);
        assert_eq!(error, None);
        assert_eq!(samples.len() as u64, frames * u64::from(channels));
    }
}

#[test]
fn a_block_may_be_its_head_alone() {
    for (nth, head, per_block) in [(IMA, 8_u16, 1), (MICROSOFT, 14, 2)] {
        let bytes = with(FILES[nth].0, b"fmt ", 12, &head.to_le_bytes());
        let mut stream = open(&bytes).unwrap();
        let blocks = stream.info().frames.unwrap() / per_block;
        assert!(blocks > 50);
        let (samples, error) = decode(&mut *stream, 100);
        assert_eq!(
            (samples.len() as u64, error),
            (2 * blocks * per_block, None)
        );
    }
}

#[test]
fn a_file_cut_short_plays_as_far_as_it_goes() {
    for (file, ..) in &FILES[..4] {
        let whole = decode(&mut *open(file).unwrap(), 4096).0;
        let cut = &file[..file.len() - 300];
        let (samples, error) = decode(&mut *open(cut).unwrap(), 64);
        assert!(samples.len() < whole.len() && whole.starts_with(&samples));
        assert!(matches!(error, None | Some(Error::Corrupt(_))));
    }
}

#[test]
fn other_kinds_are_refused() {
    let file = FILES[IMA].0;
    let error = |offset, value: &[u8]| open(&with(file, b"fmt ", offset, value)).err();
    assert!(matches!(error(0, &[1, 0]), Some(Error::Unsupported(_))));
    assert!(matches!(error(2, &[3, 0]), Some(Error::Unsupported(_))));
    assert!(matches!(error(14, &[3, 0]), Some(Error::Unsupported(_))));
    assert!(matches!(error(4, &[0; 4]), Some(Error::Corrupt(_))));
    assert!(matches!(error(12, &[7, 0]), Some(Error::Corrupt(_))));
    assert!(matches!(open(&file[..40]), Err(Error::Corrupt(_))));
}

#[test]
fn a_pair_the_file_does_not_define_is_taken_for_the_first() {
    let file = FILES[MICROSOFT].0;
    let first = decode(&mut *open(&with(file, b"data", 0, &[0, 0])).unwrap(), 4096).0;
    let undefined = decode(
        &mut *open(&with(file, b"data", 0, &[7, 255])).unwrap(),
        4096,
    )
    .0;
    assert!(first == undefined);
}

#[test]
fn damaged_files_neither_panic_nor_hang() {
    let mut state = 1_u32;
    let mut random = move || {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        state as usize
    };
    for round in 0..4_000 {
        let mut bytes = FILES[round % FILES.len()].0.to_vec();
        for _ in 0..1 + random() % 8 {
            let place = random() % if random() % 2 == 0 { 100 } else { bytes.len() };
            bytes[place] = random() as u8;
        }
        if let Ok(mut stream) = open(&bytes) {
            let mut out = vec![0; 100 * stream.info().channels as usize];
            let mut reads = 0;
            while let Ok(1..) = stream.read(&mut out) {
                reads += 1;
                assert!(reads < 100_000);
            }
            let _ = stream.seek(random() as u64 % 2_000);
            let _ = stream.read(&mut out);
        }
    }
}
