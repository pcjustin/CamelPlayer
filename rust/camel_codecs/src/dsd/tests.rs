// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;

const DSD64: u32 = 64 * 44_100;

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

fn open(bytes: &[u8]) -> Result<Dsd> {
    Dsd::open(Box::new(Bytes(bytes.to_vec())))
}

fn numbers(mut state: u32) -> impl FnMut() -> u32 {
    move || {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        state
    }
}

/// Interleaved bytes, the oldest bit on top.
fn raw(frames: usize, channels: usize) -> Vec<u8> {
    let mut next = numbers(5);
    (0..frames * channels).map(|_| next() as u8).collect()
}

/// `field` 0 is the rate, 1 the bits a sample, 2 the count of bits.
fn dsf_file(raw: &[u8], channels: usize, fields: [u64; 3]) -> Vec<u8> {
    let frames = raw.len() / channels;
    // Padding that would be heard.
    let mut sound = vec![0xA5; frames.div_ceil(BLOCK) * BLOCK * channels];
    for (at, &byte) in raw.iter().enumerate() {
        let (frame, channel) = (at / channels, at % channels);
        let place = (frame / BLOCK * channels + channel) * BLOCK + frame % BLOCK;
        sound[place] = if fields[1] == 1 {
            byte.reverse_bits()
        } else {
            byte
        };
    }
    let mut out = b"DSD ".to_vec();
    out.extend(
        [28, 92 + sound.len() as u64, 0]
            .map(u64::to_le_bytes)
            .concat(),
    );
    out.extend(b"fmt ");
    out.extend(52u64.to_le_bytes());
    let count = channels as u32;
    out.extend(
        [1, 0, count, count, fields[0] as u32, fields[1] as u32]
            .map(u32::to_le_bytes)
            .concat(),
    );
    out.extend(fields[2].to_le_bytes());
    out.extend([4096u32, 0].map(u32::to_le_bytes).concat());
    out.extend(b"data");
    out.extend((12 + sound.len() as u64).to_le_bytes());
    out.extend(sound);
    out
}

fn part(name: &[u8; 4], body: &[u8]) -> Vec<u8> {
    let pad = vec![0; body.len() % 2];
    [name, &(body.len() as u64).to_be_bytes()[..], body, &pad].concat()
}

fn properties(channels: u16, rate: u32, codec: &[u8; 4]) -> Vec<u8> {
    let names = vec![b'x'; 4 * usize::from(channels)];
    let parts = [
        b"SND ".to_vec(),
        part(b"FS  ", &rate.to_be_bytes()),
        part(b"CHNL", &[&channels.to_be_bytes()[..], &names].concat()),
        part(b"CMPR", &[codec, &b"\x0Enot compressed"[..]].concat()),
        part(b"ID3 ", b"odd"),
    ];
    part(b"PROP", &parts.concat())
}

fn dsdiff_file(parts: &[Vec<u8>]) -> Vec<u8> {
    let version = part(b"FVER", &[1, 5, 0, 0]);
    part(b"FRM8", &[b"DSD ", &version[..], &parts.concat()].concat())
}

fn decode(dsd: &mut Dsd, step: usize) -> (Vec<u8>, Option<Error>) {
    let channels = dsd.info().channels as usize;
    let mut out = vec![0; step * channels];
    let mut all = Vec::new();
    loop {
        match dsd.read(&mut out) {
            Ok(0) => return (all, None),
            Ok(frames) => all.extend(out[..frames * channels].iter().map(|&byte| byte as u8)),
            Err(error) => return (all, Some(error)),
        }
    }
}

fn plays(file: &[u8], wanted: &[u8], channels: usize) {
    let mut dsd = open(file).unwrap();
    let frames = wanted.len() / channels;
    assert_eq!(dsd.info().channels as usize, channels);
    assert_eq!(dsd.info().frames, Some(frames as u64));
    for step in [4096, 1000, 10_000] {
        assert_eq!(decode(&mut dsd, step), (wanted.to_vec(), None));
        dsd.seek(0).unwrap();
    }
    let mut next = numbers(7);
    let ends = [0, 1, 4095, 4096, 4097, frames - 1];
    for target in ends
        .into_iter()
        .chain((0..50).map(|_| next() as usize % frames))
    {
        dsd.seek(target as u64).unwrap();
        let mut out = vec![0; 5000 * channels];
        let got = dsd.read(&mut out).unwrap();
        assert_eq!(got, 5000.min(frames - target));
        let wanted = wanted[target * channels..]
            .iter()
            .map(|&byte| i32::from(byte));
        assert!(out[..got * channels]
            .iter()
            .copied()
            .eq(wanted.take(got * channels)));
    }
    assert_eq!(dsd.seek(frames as u64), Err(Error::PastEnd));
}

#[test]
fn dsf_plays_in_either_bit_order_without_its_padding() {
    for channels in [1, 2, 3, 6] {
        for frames in [4099, 4 * BLOCK, 9 * BLOCK + 77] {
            let raw = raw(frames, channels);
            for order in [1, 8] {
                let fields = [2 * u64::from(DSD64), order, frames as u64 * 8 + 5];
                plays(&dsf_file(&raw, channels, fields), &raw, channels);
            }
        }
    }
    let file = dsf_file(&raw(4096, 2), 2, [4 * u64::from(DSD64), 1, 1 << 60]);
    let info = open(&file).unwrap().info().clone();
    assert_eq!((info.sample_rate, info.frames), (DSD64 / 2, Some(4096)));
    assert_eq!((info.bits_per_sample, info.encoding), (1, Encoding::Dsd));
}

#[test]
fn a_dsf_of_left_right_centre_and_lfe_tells_so() {
    for (kind, mask) in [(4u8, 0), (5, 0xF)] {
        let mut file = dsf_file(&raw(4096, 4), 4, [2 * u64::from(DSD64), 1, 4096 * 8]);
        file[28 + 20] = kind;
        assert_eq!(open(&file).unwrap().info().channel_mask, mask);
    }
}

#[test]
fn dsdiff_plays() {
    for channels in [1, 2, 5] {
        let raw = raw(40_001, channels);
        let parts = [
            properties(channels as u16, DSD64, b"DSD "),
            part(b"COMT", b"odd"),
            part(b"DSD ", &raw),
            part(b"DIIN", b"behind"),
        ];
        plays(&dsdiff_file(&parts), &raw, channels);
    }
}

#[test]
fn a_file_cut_short_plays_what_it_has_and_tells() {
    let raw = raw(5 * BLOCK, 2);
    let dsf = dsf_file(&raw, 2, [u64::from(DSD64), 1, 5 * 8 * BLOCK as u64]);
    let mut cut = open(&dsf[..92 + 2 * BLOCK * 3 + 100]).unwrap();
    assert_eq!(
        decode(&mut cut, 5000),
        (raw[..2 * BLOCK * 3].to_vec(), Some(ENDS_EARLY))
    );
    cut.seek(4 * BLOCK as u64).unwrap();
    assert_eq!(decode(&mut cut, 5000), (vec![], Some(ENDS_EARLY)));

    let dsdiff = dsdiff_file(&[properties(2, DSD64, b"DSD "), part(b"DSD ", &raw)]);
    let mut cut = open(&dsdiff[..dsdiff.len() - 1001]).unwrap();
    assert_eq!(
        decode(&mut cut, 5000),
        (raw[..raw.len() - 1002].to_vec(), Some(ENDS_EARLY))
    );
}

#[test]
fn what_is_not_played_is_refused() {
    let raw = raw(100, 2);
    let unsupported = |file: &[u8]| matches!(open(file), Err(Error::Unsupported(_)));
    let corrupt = |file: &[u8]| matches!(open(file), Err(Error::Corrupt(_)));
    let good = [u64::from(DSD64), 1, 800];
    assert!(unsupported(&dsf_file(&raw, 2, [3_072_000, 1, 800])));
    assert!(unsupported(&dsf_file(&raw, 2, [0, 1, 800])));
    assert!(unsupported(&dsf_file(&raw, 2, [good[0], 2, 800])));
    let file = dsf_file(&raw, 2, good);
    for (at, value) in [(44, 1), (52, 0), (52, 200), (72, 1)] {
        let mut file = file.clone();
        file[at] = value; // codec, channels, channels, block size
        if at == 72 {
            file[73] = 0;
        }
        assert!(unsupported(&file), "{at}");
    }
    for at in [28, 80] {
        let mut file = file.clone();
        file[at] = b'x';
        assert!(corrupt(&file));
    }
    assert!(corrupt(&file[..60]));
    assert!(corrupt(b"RIFF"));
    assert!(corrupt(b"DS"));

    let sound = part(b"DSD ", &raw);
    let refused = [properties(2, DSD64, b"DST "), sound.clone()];
    assert!(unsupported(&dsdiff_file(&refused)));
    let refused = [properties(2, DSD64, b"DSD "), part(b"DST ", &raw)];
    assert!(unsupported(&dsdiff_file(&refused)));
    assert!(unsupported(&dsdiff_file(&[
        properties(0, DSD64, b"DSD "),
        sound.clone()
    ])));
    assert!(corrupt(&dsdiff_file(&[
        sound,
        properties(2, DSD64, b"DSD ")
    ])));
    assert!(corrupt(&dsdiff_file(&[properties(2, DSD64, b"DSD ")])));
    assert!(corrupt(&dsdiff_file(&[
        part(b"PROP", b"SND "),
        part(b"DSD ", &raw)
    ])));
}

#[test]
fn damaged_headers_do_no_harm() {
    let raw = raw(600, 2);
    let files = [
        dsf_file(&raw, 2, [u64::from(DSD64), 1, 4800]),
        dsdiff_file(&[properties(2, DSD64, b"DSD "), part(b"DSD ", &raw)]),
    ];
    let mut next = numbers(9);
    for round in 0..40_000 {
        let mut damaged = files[round % 2].clone();
        for _ in 0..1 + next() % 4 {
            let values = [next() as u8, 0, 1, 2, 0x7F, 0xFF];
            damaged[next() as usize % 170] = values[next() as usize % values.len()];
        }
        if next().is_multiple_of(4) {
            damaged.truncate(next() as usize % damaged.len());
        }
        if let Ok(mut dsd) = open(&damaged) {
            let _ = decode(&mut dsd, 300);
            let frames = dsd.info().frames.unwrap();
            for target in [u64::from(next()) % frames.max(1), frames.saturating_sub(1)] {
                if dsd.seek(target).is_ok() {
                    let _ = decode(&mut dsd, 300);
                }
            }
        }
    }
}
