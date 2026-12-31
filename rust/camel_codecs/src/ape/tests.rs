// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::mp4::tests::Bytes;
use crate::{probe, Format};

const LEVELS: [Level; 5] = [
    Level::Fast,
    Level::Normal,
    Level::High,
    Level::ExtraHigh,
    Level::Insane,
];
const VERSIONS: [u16; 7] = [3930, 3940, 3950, 3970, 3979, 3980, 3990];

struct Coder {
    bytes: Vec<u8>,
    low: u32,
    range: u32,
}

impl Coder {
    fn shift(&mut self) {
        if self.low >> 31 != 0 {
            for byte in self.bytes.iter_mut().rev() {
                *byte = byte.wrapping_add(1);
                if *byte != 0 {
                    break;
                }
            }
        }
        self.bytes.push((self.low >> 23) as u8);
        self.low = (self.low & 0x7F_FFFF) << 8;
        self.range <<= 8;
    }

    fn normalize(&mut self) {
        while self.range <= 1 << 23 {
            self.shift();
        }
    }

    fn symbol(&mut self, model: &Model, symbol: usize) {
        self.normalize();
        self.range >>= 16;
        self.low += self.range * model.totals[symbol];
        self.range *= model.totals[symbol + 1] - model.totals[symbol];
    }

    fn part(&mut self, of: u32, value: u32) {
        assert!(value < of);
        self.normalize();
        self.range /= of;
        self.low += self.range * value;
    }

    fn value(&mut self, model: &Model, state: &mut State, value: i32) {
        let value = unsigned(value);
        let mut pivot = (state.sum / 32).max(1);
        if value / i64::from(pivot) > 0xFFFF {
            self.symbol(model, 63);
            self.part(1 << 16, 0);
            self.part(1 << 16, 1);
            pivot = 1 << 15;
        }
        let overflow = (value / i64::from(pivot)) as u32;
        let base = (value % i64::from(pivot)) as u32;
        self.symbol(model, overflow.min(63) as usize);
        if overflow >= 63 {
            self.part(1 << 16, overflow >> 16);
            self.part(1 << 16, overflow & 0xFFFF);
        }
        if pivot < 1 << 16 {
            self.part(pivot, base);
        } else {
            let shift = pivot.ilog2() - 15;
            self.part((pivot >> shift) + 1, base >> shift);
            self.part(1 << shift, base & ((1 << shift) - 1));
        }
        state.signed(value);
    }

    fn old_value(&mut self, model: &Model, state: &mut State, value: i32) {
        let value = unsigned(value);
        let mut k = state.k.saturating_sub(1);
        let overflow = value >> k;
        self.symbol(model, overflow.min(63) as usize);
        if overflow >= 63 {
            k = value.ilog2() + 1;
            self.part(32, k);
        }
        self.part(1 << k.min(16), value as u32 & ((1 << k.min(16)) - 1));
        if k > 16 {
            self.part(1 << (k - 16), (value >> 16) as u32 & ((1 << (k - 16)) - 1));
        }
        state.signed(value);
        state.follow_sum();
    }
}

fn unsigned(value: i32) -> i64 {
    match i64::from(value) {
        value @ 1.. => value * 2 - 1,
        value => value * -2,
    }
}

#[derive(Clone)]
struct Made {
    version: u16,
    level: Level,
    bits: u32,
    channels: usize,
    frame_length: usize,
    wide: bool,
    samples: Vec<i32>,
}

impl Made {
    fn new(version: u16, level: Level, bits: u32, channels: usize, frames: usize) -> Self {
        Self {
            version,
            level,
            bits,
            channels,
            frame_length: match version {
                3980.. => 1000,
                3950.. => 294_912,
                _ => 73_728,
            },
            wide: false,
            samples: signal(bits, channels, frames, 0.5),
        }
    }

    fn frame(&self, samples: &[i32]) -> Vec<u8> {
        match self.level {
            Level::Fast => self.frame_of::<()>(samples),
            Level::Normal => self.frame_of::<Normal>(samples),
            Level::High => self.frame_of::<High>(samples),
            Level::ExtraHigh => self.frame_of::<ExtraHigh>(samples),
            Level::Insane => self.frame_of::<Insane>(samples),
        }
    }

    fn frame_of<F: Filters>(&self, samples: &[i32]) -> Vec<u8> {
        let model = Model::new(self.version);
        let mut states = vec![State::default(); self.channels];
        let mut predictors = vec![Predictor::<F>::new(self.version); self.channels];
        predictors.iter_mut().for_each(|one| one.start(self.wide));
        let mut coder = Coder {
            bytes: vec![0],
            low: 0,
            range: 1 << 31,
        };
        let mut code = |state: &mut State, predictor: &mut Predictor<F>, sample: i32, other| {
            let coded = sample.wrapping_sub(predictor.clone().next(0, other));
            assert_eq!(predictor.next(coded, other), sample);
            if self.version >= 3990 {
                coder.value(&model, state, coded);
            } else {
                coder.old_value(&model, state, coded);
            }
        };
        let mut before = 0;
        for frame in samples.chunks(self.channels) {
            let mut frame = frame.to_vec();
            for &at in pairs(self.channels) {
                let side = frame[at + 1] - frame[at];
                frame[at] += side / 2;
                frame[at + 1] = side;
            }
            if self.channels == 2 && self.version >= 3950 {
                code(&mut states[1], &mut predictors[1], frame[1], before);
                code(&mut states[0], &mut predictors[0], frame[0], frame[1]);
                before = frame[0];
            } else {
                for (at, &sample) in frame.iter().enumerate() {
                    code(&mut states[at], &mut predictors[at], sample, 0);
                }
            }
        }
        coder.normalize();
        (0..4).for_each(|_| coder.shift());
        let mut bytes = checksum(samples, self.bits).to_be_bytes().to_vec();
        bytes.extend(coder.bytes);
        bytes
    }

    fn file(&self) -> Vec<u8> {
        let per_frame = self.frame_length * self.channels;
        let frames: Vec<_> = self
            .samples
            .chunks(per_frame)
            .map(|samples| self.frame(samples))
            .collect();
        self.file_of(&frames)
    }

    fn file_of(&self, frames: &[Vec<u8>]) -> Vec<u8> {
        let level = 1000
            * (1 + LEVELS
                .iter()
                .position(|&level| level == self.level)
                .unwrap());
        let count = frames.len() as u32;
        let total = self.samples.len() / self.channels;
        let last = (total - (frames.len() - 1) * self.frame_length) as u32;
        let mut sound = frames.concat();
        sound.resize(sound.len().next_multiple_of(4), 0);
        sound
            .as_chunks_mut::<4>()
            .0
            .iter_mut()
            .for_each(|w| w.reverse());

        let mut file = b"MAC ".to_vec();
        let short = |file: &mut Vec<u8>, value: usize| file.extend((value as u16).to_le_bytes());
        let long = |file: &mut Vec<u8>, value: u32| file.extend(value.to_le_bytes());
        short(&mut file, self.version.into());
        if self.version >= 3980 {
            short(&mut file, 0);
            for value in [52, 24, count * 4, 0, sound.len() as u32, 0, 0] {
                long(&mut file, value);
            }
            file.extend([0; 16]);
            short(&mut file, level);
            short(&mut file, 1 << 5);
            for value in [self.frame_length as u32, last, count] {
                long(&mut file, value);
            }
            short(&mut file, self.bits as usize);
            short(&mut file, self.channels);
            long(&mut file, 44_100);
        } else {
            short(&mut file, level);
            short(&mut file, 1 << 5 | if self.bits == 24 { 1 << 3 } else { 0 });
            short(&mut file, self.channels);
            for value in [44_100, 0, 0, count, last] {
                long(&mut file, value);
            }
        }
        let mut start = file.len() as u32 + count * 4;
        for frame in frames {
            long(&mut file, start);
            start += frame.len() as u32;
        }
        file.extend(sound);
        file
    }
}

fn numbers(mut state: u32) -> impl FnMut() -> u32 {
    move || {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        state
    }
}

fn signal(bits: u32, channels: usize, frames: usize, level: f64) -> Vec<i32> {
    let mut next = numbers(99);
    let full = f64::from(1 << (bits - 1));
    (0..frames * channels)
        .map(|at| {
            let time = (at / channels) as f64;
            let noise = f64::from(next() as i32) / f64::from(i32::MAX);
            let tone = (time * 0.031 * (at % channels + 1) as f64).sin();
            let sample = level * (tone * 0.95 + noise * 0.05);
            (sample * full).clamp(-full, full - 1.0) as i32
        })
        .collect()
}

fn checksum(samples: &[i32], bits: u32) -> u32 {
    let narrow: Vec<i16> = samples.iter().map(|&sample| sample as i16).collect();
    let sum = match bits {
        24 => camel_simd::crc32_of_24(!0, samples),
        _ => camel_simd::crc32_of_16(!0, &narrow),
    };
    !sum >> 1
}

fn open(file: &[u8]) -> Result<Ape> {
    Ape::open(Box::new(Bytes(file.to_vec())))
}

fn all(ape: &mut Ape) -> Vec<i32> {
    let channels = ape.info.channels as usize;
    let mut out = vec![0; 700 * channels];
    let mut got = Vec::new();
    while let Ok(frames @ 1..) = ape.read(&mut out) {
        got.extend_from_slice(&out[..frames * channels]);
    }
    got
}

fn plays(made: &Made) {
    let mut ape = open(&made.file()).unwrap();
    assert_eq!(ape.info.bits_per_sample, made.bits);
    assert_eq!(ape.info.channels as usize, made.channels);
    let what = (made.version, made.level, made.bits, made.channels);
    assert!(all(&mut ape) == made.samples, "{what:?}");
    assert!(ape.damage().is_empty(), "{what:?}");
}

#[test]
fn every_version_level_and_depth_decodes_to_the_same_samples() {
    for version in VERSIONS {
        for level in LEVELS {
            if version >= 3950 || level != Level::Insane {
                for bits in [16, 24] {
                    plays(&Made::new(version, level, bits, 2, 2500));
                }
            }
        }
    }
}

#[test]
fn every_channel_count_decodes_to_the_same_samples() {
    for version in [3940, 3970, 3990] {
        for channels in 1..=9 {
            plays(&Made::new(version, Level::Normal, 24, channels, 1500));
        }
    }
}

#[test]
fn noise_and_a_burst_after_silence_decode_to_the_same_samples() {
    for version in [3940, 3970, 3990] {
        for bits in [16, 24] {
            let mut made = Made::new(version, Level::High, bits, 2, 3000);
            let mut next = numbers(3);
            made.samples
                .iter_mut()
                .for_each(|sample| *sample = next() as i32 >> (32 - bits));
            plays(&made);
            made.samples[200..5000].fill(0);
            plays(&made);
        }
    }
}

#[test]
fn a_24_bit_file_of_the_versions_with_wide_sums_decodes() {
    let mut made = Made::new(3990, Level::ExtraHigh, 24, 2, 5000);
    made.samples = signal(24, 2, 5000, 1.0);
    let narrow = made.file();
    plays(&made);
    made.wide = true;
    assert_ne!(narrow, made.file());
    plays(&made);
}

#[test]
fn frames_marked_silent_or_the_same_in_both_channels_decode() {
    let special = |codes: u32, samples: &[i32], coded: Vec<u8>| {
        let crc = checksum(samples, 16) | 1 << 31;
        let mut frame = crc.to_be_bytes().to_vec();
        frame.extend(codes.to_be_bytes());
        frame.extend(coded);
        frame
    };
    let mut made = Made::new(3990, Level::High, 16, 2, 2000);
    let one = Made::new(3990, Level::High, 16, 1, 1000);
    made.samples = one.samples.iter().flat_map(|&s| [s, s]).collect();
    made.samples.resize(4000, 0);
    let frames = [
        special(
            4,
            &made.samples[..2000],
            one.frame(&one.samples)[4..].to_vec(),
        ),
        special(3, &made.samples[2000..], vec![0; 8]),
    ];
    let mut ape = open(&made.file_of(&frames)).unwrap();
    assert!(all(&mut ape) == made.samples);

    let mut made = Made::new(3990, Level::High, 16, 1, 900);
    made.samples.fill(0);
    let frames = [special(1, &made.samples, vec![0; 8])];
    let mut ape = open(&made.file_of(&frames)).unwrap();
    assert!(all(&mut ape) == made.samples);
    assert!(ape.damage().is_empty());
}

#[test]
fn seeks_are_exact() {
    let made = Made::new(3990, Level::Normal, 16, 2, 3300);
    let mut ape = open(&made.file()).unwrap();
    let mut out = [0; 80];
    for to in [0, 999, 1000, 3299, 1001, 1500, 1400, 2999, 0, 3260] {
        ape.seek(to).unwrap();
        let frames = ape.read(&mut out).unwrap();
        assert_eq!(frames, 40.min(3300 - to as usize));
        assert_eq!(
            out[..frames * 2],
            made.samples[to as usize * 2..][..frames * 2]
        );
    }
    assert_eq!(ape.seek(3300), Err(Error::PastEnd));
}

#[test]
fn reads_of_any_length_between_seeks_give_the_same_samples() {
    for (version, bits) in [(3990, 16), (3990, 24), (3950, 24)] {
        let made = Made::new(version, Level::High, bits, 2, 4700);
        let mut ape = open(&made.file()).unwrap();
        let mut next = numbers(version.into());
        let mut out = [0; 1400];
        let mut at = 0;
        for step in 0..400 {
            if step % 7 == 3 {
                at = next() as usize % 4700;
                ape.seek(at as u64).unwrap();
            }
            let room = 2 * (1 + next() as usize % 700);
            let frames = ape.read(&mut out[..room]).unwrap();
            assert_eq!(frames, (room / 2).min(4700 - at), "{version} {at}");
            assert!(out[..frames * 2] == made.samples[at * 2..][..frames * 2]);
            at += frames;
        }
        assert!(ape.damage().is_empty());
    }
}

#[test]
fn a_damaged_frame_is_silence_and_marked_once_and_the_rest_plays() {
    let made = Made::new(3990, Level::High, 24, 2, 4500);
    let mut file = made.file();
    let ape = open(&file).unwrap();
    let (second, last) = (ape.header.starts[1], ape.header.starts[4]);
    file[second as usize + 300] ^= 0x10;
    file[last as usize + 40] ^= 1;
    let mut wanted = made.samples.clone();
    wanted[2000..4000].fill(0);
    wanted[8000..].fill(0);
    let mut ape = open(&file).unwrap();
    assert!(all(&mut ape) == wanted);
    assert_eq!(ape.damage(), [1000, 4000]);
    ape.seek(1200).unwrap();
    assert!(all(&mut ape) == wanted[2400..]);
    assert_eq!(ape.damage(), [1000, 4000]);
}

#[test]
fn a_broken_seek_table_entry_loses_only_its_frames() {
    let made = Made::new(3990, Level::Fast, 16, 1, 5000);
    let mut file = made.file();
    file[76 + 2 * 4 + 3] = 0x70;
    let mut ape = open(&file).unwrap();
    let got = all(&mut ape);
    assert_eq!(got.len(), 5000);
    assert_eq!(got[..1000], made.samples[..1000]);
    assert_eq!(got[3000..], made.samples[3000..]);
    assert_eq!(ape.damage(), [2000]);
}

#[test]
fn a_cut_file_plays_to_where_it_ends() {
    let made = Made::new(3990, Level::Normal, 16, 2, 4000);
    let file = made.file();
    let third = open(&file).unwrap().header.starts[2] as usize;
    let mut ape = open(&file[..third + 100]).unwrap();
    let mut out = vec![0; 6000];
    assert_eq!(ape.read(&mut out), Ok(3000));
    assert_eq!(out[..4000], made.samples[..4000]);
    assert_eq!(out[4000..], [0; 2000]);
    assert_eq!(ape.read(&mut out), Err(ENDS_EARLY));
    assert_eq!(ape.damage(), [2000]);
}

#[test]
fn a_tag_in_front_is_passed_over() {
    let made = Made::new(3970, Level::Normal, 16, 2, 800);
    let mut file = b"ID3\x04\0\0\0\0\0\x05.....".to_vec();
    file.extend(made.file());
    assert_eq!(probe(Box::new(Bytes(file.clone()))), Ok(Some(Format::Ape)));
    let table = 15 + 32;
    let start = u32::from_le_bytes(number(&file, table));
    assert_eq!(start, 36);
    assert!(all(&mut open(&file).unwrap()) == made.samples);
}

#[test]
fn what_is_not_supported_is_refused_with_its_reason() {
    let file = Made::new(3990, Level::Fast, 16, 2, 100).file();
    let changed = |at: usize, value: &[u8]| {
        let mut file = file.clone();
        file[at..at + value.len()].copy_from_slice(value);
        open(&file).err()
    };
    let unsupported = |why| Some(Error::Unsupported(why));
    let corrupt = |why| Some(Error::Corrupt(why));
    assert_eq!(changed(0, b"MACF"), unsupported(c"APE with float samples"));
    assert_eq!(
        changed(4, &3920u16.to_le_bytes()),
        unsupported(c"APE made before Monkey's Audio 3.93")
    );
    for bits in [8, 32] {
        assert_eq!(
            changed(68, &[bits]),
            unsupported(c"APE of other than 16 or 24 bits a sample")
        );
    }
    assert_eq!(changed(70, &[33]), unsupported(c"too many channels"));
    assert_eq!(changed(70, &[0]), corrupt(c"no sample rate or no channels"));
    assert_eq!(
        changed(52, &[1]),
        corrupt(c"an unknown APE compression level")
    );
    assert_eq!(
        changed(56, &[0xFF; 4]),
        corrupt(c"an impossible APE frame length")
    );
    assert_eq!(changed(64, &[0]), corrupt(c"an APE file without frames"));
    assert_eq!(changed(64, &[9]), corrupt(c"a damaged APE seek table"));
}

#[test]
fn damaged_files_never_panic() {
    let mut next = numbers(17);
    for (version, level) in [
        (3940, Level::High),
        (3970, Level::Normal),
        (3990, Level::Insane),
    ] {
        let file = Made::new(version, level, 24, 2, 1200).file();
        for _ in 0..150 {
            let mut file = file.clone();
            for _ in 0..1 + next() % 4 {
                let at = match next() % 2 {
                    0 => next() as usize % 80,
                    _ => next() as usize % file.len(),
                };
                file[at] = next() as u8;
            }
            if let Ok(mut ape) = open(&file) {
                let mut out = vec![0; 500 * ape.info.channels as usize];
                for _ in 0..8 {
                    let _ = ape.read(&mut out);
                }
                let _ = ape.seek(u64::from(next() % 1200));
            }
        }
    }
}

#[test]
#[ignore = "writes files for the official decoder into the folder CAMEL_APE_FILES names"]
fn writes_files_of_every_version() {
    let folder = std::path::PathBuf::from(std::env::var_os("CAMEL_APE_FILES").unwrap());
    let write = |made: &Made, name: &str| {
        let samples = made.samples.iter();
        let bytes = made.bits as usize / 8;
        let raw: Vec<u8> = samples
            .flat_map(|sample| sample.to_le_bytes()[..bytes].to_vec())
            .collect();
        std::fs::write(folder.join(format!("{name}.ape")), made.file()).unwrap();
        std::fs::write(folder.join(format!("{name}.raw")), raw).unwrap();
    };
    for version in VERSIONS {
        for level in LEVELS {
            if version < 3950 && level == Level::Insane {
                continue;
            }
            for bits in [16, 24] {
                for channels in [1, 2] {
                    let mut made = Made::new(version, level, bits, channels, 80_000);
                    if version >= 3980 {
                        made.frame_length = 73_728;
                    }
                    write(&made, &format!("{version}-{level:?}-{bits}-{channels}"));
                }
            }
        }
    }
    let mut made = Made::new(3990, Level::ExtraHigh, 24, 2, 80_000);
    made.frame_length = 73_728;
    made.samples = signal(24, 2, 80_000, 1.0);
    made.wide = true;
    write(&made, "wide");
}
