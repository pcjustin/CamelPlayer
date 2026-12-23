// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! Streams written here use what an encoder seldom does; tests/engine_tests decodes libFLAC's.

use super::*;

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

fn open(bytes: &[u8]) -> Result<Flac> {
    Flac::open(Box::new(Bytes(bytes.to_vec())))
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
    used: u32,
}

impl Writer {
    fn put(&mut self, value: u64, bits: u32) {
        for bit in (0..bits).rev() {
            if self.used == 0 {
                self.bytes.push(0);
            }
            *self.bytes.last_mut().unwrap() |= ((value >> bit & 1) as u8) << (7 - self.used);
            self.used = (self.used + 1) % 8;
        }
    }
    fn unary(&mut self, zeros: u32) {
        (0..zeros).for_each(|_| self.put(0, 1));
        self.put(1, 1);
    }
}

#[derive(Clone, Debug)]
enum Kind {
    Constant,
    Verbatim,
    Fixed(usize),
    Linear(Vec<i32>, u32),
}

/// How residuals are written.
#[derive(Clone, Copy, Debug)]
enum Coding {
    /// Rice, its parameter less than the best by so much, in so many partitions (as a power of two).
    Rice(u32, u32),
    Escape,
}

fn subframe_of(
    out: &mut Writer,
    samples: &[i32],
    depth: u32,
    kind: &Kind,
    wasted: u32,
    coding: Coding,
) {
    let code = match kind {
        Kind::Constant => 0,
        Kind::Verbatim => 1,
        Kind::Fixed(order) => 8 + order,
        Kind::Linear(c, _) => 31 + c.len(),
    };
    out.put(code as u64, 7);
    out.put((wasted > 0) as u64, 1);
    if wasted > 0 {
        out.unary(wasted - 1);
    }
    let samples: Vec<i32> = samples.iter().map(|s| s >> wasted).collect();
    let depth = depth - wasted;
    let (coefficients, shift) = match kind {
        Kind::Constant => return out.put(samples[0] as u64, depth),
        Kind::Verbatim => return samples.iter().for_each(|&s| out.put(s as u64, depth)),
        Kind::Fixed(order) => {
            let rows: [&[i32]; 5] = [&[], &[1], &[2, -1], &[3, -3, 1], &[4, -6, 4, -1]];
            (rows[*order].to_vec(), 0)
        }
        Kind::Linear(c, shift) => (c.clone(), *shift),
    };
    let order = coefficients.len();
    samples[..order]
        .iter()
        .for_each(|&s| out.put(s as u64, depth));
    if matches!(kind, Kind::Linear(..)) {
        out.put(14, 4);
        out.put(shift as u64, 5);
        coefficients.iter().for_each(|&c| out.put(c as u64, 15));
    }
    let residuals: Vec<i32> = (order..samples.len())
        .map(|at| {
            let pairs = coefficients.iter().zip(samples[..at].iter().rev());
            let sum: i64 = pairs.map(|(&c, &s)| c as i64 * s as i64).sum();
            samples[at] - (sum >> shift) as i32
        })
        .collect();
    let (less, power) = match coding {
        Coding::Rice(less, power) => (less, power),
        Coding::Escape => (0, 0),
    };
    out.put(1, 2);
    out.put(power as u64, 4);
    let length = samples.len() >> power;
    let mut from = 0;
    for to in (1..=1 << power).map(|part| part * length - order) {
        let part = &residuals[from..to];
        from = to;
        let largest = part
            .iter()
            .map(|&r| (r ^ r >> 31) as u32)
            .max()
            .unwrap_or(0);
        let width = 33 - largest.leading_zeros();
        if matches!(coding, Coding::Escape) {
            let width = if part.iter().all(|&r| r == 0) {
                0
            } else {
                width
            };
            out.put(31, 5);
            out.put(width as u64, 5);
            part.iter().for_each(|&r| out.put(r as u64, width));
            continue;
        }
        let parameter = (width.max(3) - 3).saturating_sub(less);
        out.put(parameter as u64, 5);
        for &r in part {
            let folded = (r << 1 ^ r >> 31) as u32;
            out.unary(folded >> parameter);
            out.put(folded as u64, parameter);
        }
    }
}

fn coded(number: u64) -> Vec<u8> {
    if number < 128 {
        return vec![number as u8];
    }
    let more = (1..7).find(|more| number < 1 << (6 + 5 * more)).unwrap();
    let mut bytes = vec![(0xFF00u32 >> (more + 1)) as u8 | (number >> (6 * more)) as u8];
    bytes.extend(
        (0..more)
            .rev()
            .map(|at| 0x80 | (number >> (6 * at)) as u8 & 0x3F),
    );
    bytes
}

/// A file being written: channels of `samples`, frame by frame.
struct File {
    bytes: Vec<u8>,
    depth: u32,
    samples: Vec<Vec<i32>>,
    /// Where each frame begins: its sample and its offset behind the metadata.
    frames: Vec<(usize, usize)>,
    variable: bool,
    first_number: u64,
}

impl File {
    fn new(samples: Vec<Vec<i32>>, depth: u32) -> Self {
        Self {
            bytes: Vec::new(),
            depth,
            samples,
            frames: Vec::new(),
            variable: false,
            first_number: 0,
        }
    }

    fn done(&self) -> usize {
        self.frames.len()
    }

    fn frame(
        &mut self,
        from: usize,
        block: usize,
        stereo: Stereo,
        kind: &Kind,
        wasted: u32,
        coding: Coding,
    ) {
        self.frames.push((from, self.bytes.len()));
        let mut out = Writer::default();
        out.put(0xFFF8 | self.variable as u64, 16);
        out.put(7, 4);
        out.put(0, 4);
        out.put(
            match stereo {
                Stereo::Independent => self.samples.len() as u64 - 1,
                Stereo::LeftSide => 8,
                Stereo::SideRight => 9,
                Stereo::MidSide => 10,
            },
            4,
        );
        out.put(0, 4);
        let number = if self.variable {
            from as u64
        } else {
            self.done() as u64 - 1
        };
        coded(self.first_number + number)
            .iter()
            .for_each(|&b| out.put(b as u64, 8));
        out.put(block as u64 - 1, 16);
        out.put(crc8(&out.bytes) as u64, 8);
        let part: Vec<&[i32]> = self
            .samples
            .iter()
            .map(|c| &c[from..from + block])
            .collect();
        let join = |f: fn(i32, i32) -> i32| -> Vec<i32> {
            part[0]
                .iter()
                .zip(part[1])
                .map(|(&l, &r)| f(l, r))
                .collect()
        };
        let channels: Vec<(Vec<i32>, u32)> = match stereo {
            Stereo::Independent => part.iter().map(|c| (c.to_vec(), 0)).collect(),
            Stereo::LeftSide => vec![(part[0].to_vec(), 0), (join(|l, r| l - r), 1)],
            Stereo::SideRight => vec![(join(|l, r| l - r), 1), (part[1].to_vec(), 0)],
            Stereo::MidSide => vec![(join(|l, r| (l + r) >> 1), 0), (join(|l, r| l - r), 1)],
        };
        for (samples, side) in channels {
            subframe_of(&mut out, &samples, self.depth + side, kind, wasted, coding);
        }
        out.used = 0;
        let crc = crc16(&out.bytes);
        out.put(crc as u64, 16);
        self.bytes.extend(out.bytes);
    }

    /// The whole file; `points` are the seek table's samples and offsets.
    fn finish(&self, total: u64, blocks: [u16; 2], points: &[(u64, u64)]) -> Vec<u8> {
        let mut out = Writer::default();
        b"fLaC".iter().for_each(|&b| out.put(b as u64, 8));
        out.put(34, 32);
        blocks.iter().for_each(|&b| out.put(b as u64, 16));
        out.put(0, 48);
        out.put(48000, 20);
        out.put(self.samples.len() as u64 - 1, 3);
        out.put(self.depth as u64 - 1, 5);
        out.put(total, 36);
        out.put(7, 64);
        out.put(7, 64);
        out.put(0x83, 8);
        out.put(points.len() as u64 * 18, 24);
        for &(sample, offset) in points {
            out.put(sample, 64);
            out.put(offset, 64);
            out.put(1, 16);
        }
        out.bytes.extend(&self.bytes);
        out.bytes
    }

    fn interleaved(&self) -> Vec<i32> {
        let frames = 0..self.samples[0].len();
        frames
            .flat_map(|at| self.samples.iter().map(move |c| c[at]))
            .collect()
    }
}

/// Tones and noise; every value a multiple of 2 to the `wasted`.
fn signal(channels: usize, frames: usize, depth: u32, wasted: u32) -> Vec<Vec<i32>> {
    let mut next = numbers(7 + depth);
    let full = ((1u32 << (depth - 1)) - 1) as f64;
    (0..channels)
        .map(|c| {
            let tone = move |at: usize| (at as f64 * (0.03 + 0.01 * c as f64)).sin() * 0.6;
            (0..frames)
                .map(|at| {
                    let noise = next() as i32 as f64 / 2f64.powi(31);
                    let value = match at % 997 {
                        5 => [1.0, -1.0][(at + c) % 2],
                        _ => tone(at) + noise * 0.05,
                    };
                    ((value * full) as i32) >> wasted << wasted
                })
                .collect()
        })
        .collect()
}

/// What a decode gives, `step` frames a read, and how it ends.
fn decode(flac: &mut Flac, step: usize) -> (Vec<i32>, Option<Error>) {
    let channels = flac.info().channels as usize;
    let mut out = vec![0; step * channels];
    let mut all = Vec::new();
    loop {
        match flac.read(&mut out) {
            Ok(0) => return (all, None),
            Ok(frames) => all.extend(&out[..frames * channels]),
            Err(error) => return (all, Some(error)),
        }
    }
}

const RICE: Coding = Coding::Rice(0, 2);

#[test]
fn every_subframe_coding_and_depth_decodes() {
    let taps = |order: usize| -> Kind {
        let c = (0..order)
            .map(|at| [7000, -5000, 3000, -900][at % 4] / (1 + at as i32 / 4))
            .collect();
        Kind::Linear(c, 12)
    };
    let mut kinds = vec![Kind::Verbatim];
    kinds.extend((0..=4).map(Kind::Fixed));
    kinds.extend((1..=32).map(taps));
    for depth in [8, 12, 16, 20, 24] {
        for (index, kind) in kinds.iter().enumerate() {
            let wasted = [0, 0, 3][index % 3];
            let codings = [RICE, Coding::Rice(3, 0), Coding::Escape];
            let mut file = File::new(signal(2, 4 * 240, depth, wasted), depth);
            for (at, stereo) in [
                Stereo::Independent,
                Stereo::LeftSide,
                Stereo::SideRight,
                Stereo::MidSide,
            ]
            .into_iter()
            .enumerate()
            {
                // The sum of two channels loses a wasted bit when halved.
                let wasted = if stereo == Stereo::MidSide { 0 } else { wasted };
                file.frame(
                    at * 240,
                    240,
                    stereo,
                    kind,
                    wasted,
                    codings[(index + at) % 3],
                );
            }
            let mut flac = open(&file.finish(960, [240, 240], &[])).unwrap();
            assert_eq!(flac.info().bits_per_sample, depth);
            assert_eq!(
                decode(&mut flac, 100),
                (file.interleaved(), None),
                "{depth} bits, {kind:?}"
            );
        }
    }
}

#[test]
fn one_to_eight_channels_silence_and_single_samples_decode() {
    for channels in 1..=8 {
        let mut samples = signal(channels, 1000, 16, 0);
        samples.iter_mut().for_each(|c| c[500..900].fill(-3));
        let mut file = File {
            variable: true,
            ..File::new(samples, 16)
        };
        file.frame(
            0,
            500,
            Stereo::Independent,
            &Kind::Fixed(2),
            0,
            Coding::Rice(0, 1),
        );
        file.frame(500, 400, Stereo::Independent, &Kind::Constant, 0, RICE);
        file.frame(
            900,
            99,
            Stereo::Independent,
            &Kind::Fixed(1),
            0,
            Coding::Escape,
        );
        file.frame(999, 1, Stereo::Independent, &Kind::Verbatim, 0, RICE);
        let mut flac = open(&file.finish(1000, [16, 500], &[])).unwrap();
        assert_eq!(
            decode(&mut flac, 333),
            (file.interleaved(), None),
            "{channels}"
        );
    }
}

fn long_file(variable: bool) -> (File, Vec<u8>) {
    let mut file = File::new(signal(2, 60_000, 16, 0), 16);
    file.variable = variable;
    let mut next = numbers(3);
    let mut from = 0;
    while from < 60_000 {
        let block = if variable {
            16 + next() as usize % 900
        } else {
            576
        }
        .min(60_000 - from);
        let kind = [Kind::Fixed(2), Kind::Verbatim, Kind::Fixed(1)][from / 20_000].clone();
        file.frame(from, block, Stereo::MidSide, &kind, 0, Coding::Rice(0, 0));
        from += block;
    }
    let blocks = if variable { [16, 1000] } else { [576, 576] };
    let bytes = file.finish(60_000, blocks, &[]);
    (file, bytes)
}

#[test]
fn a_seek_gives_what_a_decode_from_the_start_has_there() {
    for variable in [false, true] {
        let (file, plain) = long_file(variable);
        let all = file.interleaved();
        let blocks = if variable { [16, 1000] } else { [576, 576] };
        let right: Vec<_> = file
            .frames
            .iter()
            .step_by(10)
            .map(|&(s, o)| (s as u64, o as u64))
            .collect();
        let wrong: Vec<_> = right.iter().map(|&(s, o)| (s, o / 2 + 1)).collect();
        let files = [
            plain,
            file.finish(60_000, blocks, &right),
            file.finish(60_000, blocks, &wrong),
            file.finish(0, blocks, &[]), // of unknown length
            file.finish(0, blocks, &right),
        ];
        for (index, bytes) in files.iter().enumerate() {
            let mut flac = open(bytes).unwrap();
            let mut next = numbers(11);
            let ends = [0, 59_999, 1, 576, 575, 59_998];
            for target in ends
                .into_iter()
                .chain((0..300).map(|_| next() as usize % 60_000))
            {
                flac.seek(target as u64).unwrap();
                let mut out = [0; 2 * 700];
                let mut done = 0;
                while done < 700.min(60_000 - target) * 2 {
                    done += flac.read(&mut out[done..]).unwrap() * 2;
                }
                assert_eq!(
                    out[..done],
                    all[target * 2..][..done],
                    "file {index}, {target}"
                );
            }
            assert_eq!(flac.seek(60_000), Err(Error::PastEnd));
            flac.seek(0).unwrap();
            assert_eq!(decode(&mut flac, 4096), (all.clone(), None));
        }
    }
}

#[test]
fn a_stream_cut_from_another_begins_at_its_first_frame() {
    let mut file = File::new(signal(1, 2304, 16, 0), 16);
    file.first_number = 5000;
    for at in 0..4 {
        file.frame(at * 576, 576, Stereo::Independent, &Kind::Fixed(1), 0, RICE);
    }
    let mut flac = open(&file.finish(2304, [576, 576], &[])).unwrap();
    assert_eq!(decode(&mut flac, 4096), (file.interleaved(), None));
    flac.seek(1800).unwrap();
    assert_eq!(
        decode(&mut flac, 4096),
        (file.samples[0][1800..].to_vec(), None)
    );
}

#[test]
fn tags_before_and_bytes_between_and_behind_the_frames_are_passed_over() {
    let (file, bytes) = long_file(false);
    let start = bytes.len() - file.bytes.len();
    let (_, middle) = file.frames[50];
    let junk: Vec<u8> = (0..3000u32)
        .map(|at| {
            if at % 7 == 0 {
                0xFF
            } else {
                (at * 37) as u8 | 0xF8
            }
        })
        .collect();
    let mut changed = b"ID3\x04\0\0\0\0\0\x05hello".to_vec();
    for part in [
        &bytes[..start],
        &junk,
        &file.bytes[..middle],
        &junk,
        &file.bytes[middle..],
        &junk,
    ] {
        changed.extend(part);
    }
    let mut flac = open(&changed).unwrap();
    assert_eq!(decode(&mut flac, 4096), (file.interleaved(), None));
    flac.seek(50 * 576 - 10).unwrap();
    let mut out = [0; 40];
    assert_eq!(flac.read(&mut out), Ok(20));
    assert_eq!(out, file.interleaved()[(50 * 576 - 10) * 2..][..40]);
    // Of unknown length it ends with the last frame.
    let mut open_end = file.finish(0, [576, 576], &[]);
    open_end.extend(&junk);
    assert_eq!(
        decode(&mut open(&open_end).unwrap(), 4096),
        (file.interleaved(), None)
    );
}

#[test]
fn damage_is_silence_and_no_wrong_sample() {
    let (file, bytes) = long_file(false);
    let all = file.interleaved();
    let start = bytes.len() - file.bytes.len();
    let mut next = numbers(5);
    for round in 0..400 {
        let mut damaged = bytes.clone();
        let at = start + next() as usize % file.bytes.len();
        match round % 4 {
            0 => damaged.truncate(at),
            1 => drop(damaged.drain(at..(at + 1 + next() as usize % 2000).min(bytes.len()))),
            _ => (0..1 + round % 3).for_each(|more| {
                damaged[(at + more).min(bytes.len() - 1)] ^= 1 + next() as u8 % 255
            }),
        }
        let Ok(mut flac) = open(&damaged) else {
            continue;
        };
        let (got, error) = decode(&mut flac, 4096);
        assert!(error.is_some() || got.len() == all.len(), "round {round}");
        assert!(round % 4 < 2 || error.is_none(), "round {round}: {error:?}");
        assert_eq!(
            flac.damage().is_empty(),
            got == all[..got.len()],
            "round {round}"
        );
        let channels = flac.info().channels as usize;
        for (frame, (got, want)) in got.chunks(channels).zip(all.chunks(channels)).enumerate() {
            let silent = got.iter().all(|&sample| sample == 0);
            let damaged = flac
                .damage()
                .first()
                .is_some_and(|&first| first <= frame as u64);
            assert!(
                got == want || silent && damaged,
                "round {round}, frame {frame}"
            );
        }
        let _ = flac.seek(next() as u64 % 60_000);
        let _ = decode(&mut flac, 512);
    }
}

#[test]
fn damaged_metadata_does_no_harm() {
    let (_, bytes) = long_file(true);
    let bytes = &bytes[..4000];
    let mut next = numbers(9);
    for _ in 0..3000 {
        let mut damaged = bytes.to_vec();
        for _ in 0..1 + next() % 4 {
            damaged[next() as usize % 80] = next() as u8;
        }
        if let Ok(mut flac) = open(&damaged) {
            let _ = decode(&mut flac, 1000);
            let _ = flac.seek(next() as u64 % 2000);
            let _ = decode(&mut flac, 1000);
        }
    }
}

#[test]
fn what_is_not_played_is_refused() {
    let refused =
        |depth| open(&File::new(vec![vec![0; 16]], depth).finish(16, [16, 16], &[])).err();
    assert_eq!(
        refused(32),
        Some(Error::Unsupported(c"FLAC of more than 24 bits"))
    );
    assert_eq!(refused(16), Some(ENDS_EARLY)); // no frame
    assert_eq!(open(b"fLaC").err(), Some(ENDS_EARLY));
    assert_eq!(
        open(b"RIFF....").err(),
        Some(Error::Corrupt(c"no FLAC stream"))
    );

    let mut file = File::new(signal(2, 400, 16, 0), 16);
    file.frame(0, 200, Stereo::Independent, &Kind::Verbatim, 0, RICE);
    file.samples.pop();
    file.frame(200, 200, Stereo::Independent, &Kind::Verbatim, 0, RICE);
    file.samples.push(Vec::new());
    let mut flac = open(&file.finish(400, [200, 200], &[])).unwrap();
    let (got, error) = decode(&mut flac, 4096);
    assert_eq!(
        (got.len(), error),
        (
            400,
            Some(Error::Unsupported(c"the channels or the depth change"))
        )
    );
}

#[test]
fn a_seek_into_frames_that_are_gone_plays_silence_and_goes_on() {
    let (file, bytes) = long_file(false);
    let all = file.interleaved();
    let start = bytes.len() - file.bytes.len();
    for gone in [1, 3, 9] {
        let mut damaged = bytes.clone();
        for &(_, at) in &file.frames[50..50 + gone] {
            damaged[start + at..start + at + 6].fill(0);
        }
        for into in [10, gone * 576 - 1] {
            let mut flac = open(&damaged).unwrap();
            let target = 50 * 576 + into;
            assert_eq!(flac.seek(target as u64), Ok(()), "{gone} {into}");
            let (got, error) = decode(&mut flac, 700);
            assert_eq!(error, None);
            let silent = (gone * 576 - into) * 2;
            assert!(got[..silent].iter().all(|&sample| sample == 0));
            assert!(got[silent..] == all[target * 2 + silent..], "{gone} {into}");
        }
    }
}

#[test]
fn a_first_frame_that_is_damaged_leaves_the_others_in_their_places() {
    for variable in [false, true] {
        let (file, mut bytes) = long_file(variable);
        let all = file.interleaved();
        let start = bytes.len() - file.bytes.len();
        let gone = file.frames[1].0;
        bytes[start..start + 8].fill(0);
        let mut flac = open(&bytes).unwrap();
        let (got, error) = decode(&mut flac, 4096);
        assert_eq!((got.len(), error), (all.len(), None));
        assert!(got[..gone * 2].iter().all(|&sample| sample == 0));
        assert!(got[gone * 2..] == all[gone * 2..]);
        assert_eq!(flac.damage(), [0]);
        for target in [5, 30_000] {
            flac.seek(target as u64).unwrap();
            assert!(decode(&mut flac, 4096) == (got[target * 2..].to_vec(), None));
        }
    }
}

struct Counted(Bytes, std::sync::Arc<std::sync::atomic::AtomicUsize>);

impl Source for Counted {
    fn size(&self) -> u64 {
        self.0.size()
    }
    fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
        let count = self.0.read_at(offset, out)?;
        self.1.fetch_add(count, std::sync::atomic::Ordering::Relaxed);
        Ok(count)
    }
}

#[test]
fn a_missing_frame_is_not_looked_for_through_the_file() {
    let mut file = File::new(signal(2, 400_000, 24, 0), 24);
    for from in (0..400_000).step_by(4000) {
        file.frame(from, 4000, Stereo::Independent, &Kind::Verbatim, 0, RICE);
    }
    let mut bytes = file.finish(400_000, [4000, 4000], &[]);
    let at = bytes.len() - file.bytes.len() + file.frames[3].1;
    bytes[at..at + 8].fill(0);
    let read = std::sync::Arc::new(std::sync::atomic::AtomicUsize::new(0));
    let mut flac = Flac::open(Box::new(Counted(Bytes(bytes), read.clone()))).unwrap();
    let mut out = vec![0; 8000];
    let mut done = 0;
    while done < 20_000 {
        done += flac.read(&mut out).unwrap();
    }
    assert_eq!(flac.damage(), [12_000]);
    let read = read.load(std::sync::atomic::Ordering::Relaxed);
    assert!(read < 400_000, "{read} bytes");
}

#[test]
fn damage_that_runs_past_the_end_leaves_the_frame_behind_it() {
    let mut samples = signal(1, 4 * 576, 16, 0);
    samples[0][3 * 576..].fill(5);
    let mut file = File::new(samples, 16);
    for at in 0..3 {
        file.frame(at * 576, 576, Stereo::Independent, &Kind::Fixed(1), 0, RICE);
    }
    file.frame(3 * 576, 576, Stereo::Independent, &Kind::Constant, 0, RICE);
    let mut bytes = file.finish(4 * 576, [576, 576], &[]);
    let at = bytes.len() - file.bytes.len() + file.frames[2].1;
    // Verbatim, with more bits a sample than the file has left.
    let subframe = at + 4 + 1 + 2 + 1;
    bytes[subframe] = 1 << 1;
    let mut flac = open(&bytes).unwrap();
    let (got, error) = decode(&mut flac, 4096);
    assert_eq!((got.len(), error), (4 * 576, None));
    assert!(got[2 * 576..3 * 576].iter().all(|&sample| sample == 0));
    assert!(got[3 * 576..] == file.samples[0][3 * 576..]);
    assert_eq!(flac.damage(), [2 * 576]);
}

#[test]
fn a_number_far_ahead_does_not_stand_for_years_of_silence() {
    let mut file = File::new(signal(1, 2 * 576, 16, 0), 16);
    file.frame(0, 576, Stereo::Independent, &Kind::Fixed(1), 0, RICE);
    file.first_number = (1 << 31) - 2;
    file.frame(576, 576, Stereo::Independent, &Kind::Fixed(1), 0, RICE);
    let mut flac = open(&file.finish(0, [576, 576], &[])).unwrap();
    let mut out = [0; 48_000];
    let mut frames = 0;
    while frames < 48_000 * 60 {
        match flac.read(&mut out) {
            Ok(0) => break,
            Ok(more) => frames += more,
            Err(error) => panic!("{error:?}"),
        }
    }
    assert_eq!(frames, 576);
}
