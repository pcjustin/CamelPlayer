// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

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

fn source(bytes: &[u8]) -> Box<dyn Source> {
    Box::new(Bytes(bytes.to_vec()))
}

fn open(bytes: &[u8]) -> Result<Pcm> {
    match bytes.starts_with(b"FORM") {
        true => {
            let mut input = Input::new(source(bytes));
            let sound = aiff(&mut input)?;
            Pcm::new(input, sound)
        }
        false => Pcm::wave(source(bytes)),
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

/// A chunk of a RIFF or an IFF file that says it holds `length` bytes.
fn part(riff: bool, name: &[u8; 4], length: usize, body: &[u8]) -> Vec<u8> {
    let length = length as u32;
    let size = if riff {
        length.to_le_bytes()
    } else {
        length.to_be_bytes()
    };
    let pad = vec![0; body.len() % 2];
    [name, &size[..], body, &pad].concat()
}

fn riff(name: &[u8; 4], body: &[u8]) -> Vec<u8> {
    part(true, name, body.len(), body)
}

fn iff(name: &[u8; 4], body: &[u8]) -> Vec<u8> {
    part(false, name, body.len(), body)
}

fn wave_file(chunks: &[Vec<u8>]) -> Vec<u8> {
    [b"RIFF\0\0\0\0WAVE", &chunks.concat()[..]].concat()
}

fn aiff_file(kind: &[u8; 4], chunks: &[Vec<u8>]) -> Vec<u8> {
    [b"FORM\0\0\0\0", &kind[..], &chunks.concat()].concat()
}

fn format(tag: u16, channels: u16, rate: u32, bits: u16) -> Vec<u8> {
    let frame = channels * bits.div_ceil(8);
    let mut out = [tag, channels].map(u16::to_le_bytes).concat();
    out.extend(
        [rate, rate * u32::from(frame)]
            .map(u32::to_le_bytes)
            .concat(),
    );
    out.extend([frame, bits].map(u16::to_le_bytes).concat());
    out
}

fn extensible(tag: u16, channels: u16, bits: u16, used: u16, mask: u32) -> Vec<u8> {
    let mut out = format(0xFFFE, channels, 48000, bits);
    out.extend([22, used].map(u16::to_le_bytes).concat());
    out.extend(mask.to_le_bytes());
    out.extend(tag.to_le_bytes());
    out.extend(b"\0\0\0\0\x10\0\x80\0\0\xAA\0\x38\x9B\x71");
    riff(b"fmt ", &out)
}

fn plain(channels: u16, bits: u16) -> Vec<u8> {
    riff(b"fmt ", &format(1, channels, 44100, bits))
}

fn common(channels: u16, frames: u32, bits: u16, codec: &[u8]) -> Vec<u8> {
    let mut out = channels.to_be_bytes().to_vec();
    out.extend(frames.to_be_bytes());
    out.extend(bits.to_be_bytes());
    out.extend(b"\x40\x0E\xAC\x44\0\0\0\0\0\0"); // 44100
    out.extend(codec);
    iff(b"COMM", &out)
}

fn sound_of(offset: u32, body: &[u8]) -> Vec<u8> {
    let offset = offset.to_be_bytes();
    iff(b"SSND", &[&offset, &[0; 4], body].concat())
}

/// Samples of `bits` bits and their bytes, the last first when `big`, with `unused` zero bytes below each.
fn samples(count: usize, bits: u32, big: bool, unused: usize) -> (Vec<i32>, Vec<u8>) {
    let mut next = numbers(bits);
    let samples: Vec<i32> = (0..count).map(|_| next() as i32 >> (32 - bits)).collect();
    let bytes = samples.iter().flat_map(|sample| {
        let mut bytes = vec![0; unused];
        bytes.extend(&sample.to_le_bytes()[..bits as usize / 8]);
        if big {
            bytes.reverse();
        }
        bytes
    });
    let bytes = bytes.collect();
    (samples, bytes)
}

fn decode(pcm: &mut Pcm, step: usize) -> (Vec<i32>, Option<Error>) {
    let channels = pcm.info().channels as usize;
    let mut out = vec![0; step * channels];
    let mut all = Vec::new();
    loop {
        match pcm.read(&mut out) {
            Ok(0) => return (all, None),
            Ok(frames) => all.extend(&out[..frames * channels]),
            Err(error) => return (all, Some(error)),
        }
    }
}

fn plays(file: &[u8], bits: u32, expected: &[i32]) {
    let mut pcm = open(file).unwrap();
    let channels = pcm.info().channels as usize;
    assert_eq!(pcm.info().bits_per_sample, bits);
    assert_eq!(pcm.info().frames, Some((expected.len() / channels) as u64));
    assert_eq!(decode(&mut pcm, 1000), (expected.to_vec(), None));
    let frames = expected.len() / channels;
    let mut next = numbers(7);
    for target in [0, frames - 1]
        .into_iter()
        .chain((0..50).map(|_| next() as usize % frames))
    {
        pcm.seek(target as u64).unwrap();
        let mut out = vec![0; 300 * channels];
        let got = pcm.read(&mut out).unwrap();
        assert_eq!(got, 300.min(frames - target));
        assert_eq!(
            out[..got * channels],
            expected[target * channels..][..got * channels]
        );
    }
    assert_eq!(pcm.seek(frames as u64), Err(Error::PastEnd));
}

#[test]
fn every_wave_form_plays() {
    const N: usize = 3 * 2 * 20_000;
    for channels in [1, 2, 3, 6] {
        for bits in [16, 24] {
            let (wanted, bytes) = samples(N, bits, false, 0);
            let data = riff(b"data", &bytes);
            plays(
                &wave_file(&[plain(channels, bits as u16), data.clone()]),
                bits,
                &wanted,
            );
            let list = riff(b"LIST", &[1; 70_001]);
            let file = [list, extensible(1, channels, bits as u16, 0, 0), data];
            plays(&wave_file(&file), bits, &wanted);
            // in 32 bits, from their top
            let (wanted, bytes) = samples(N, bits, false, 4 - bits as usize / 8);
            let file = [
                extensible(1, channels, 32, bits as u16, 0),
                riff(b"data", &bytes),
            ];
            plays(&wave_file(&file), bits, &wanted);
        }
    }
    // Odd depths are told as the whole bytes that hold them.
    let (wanted, bytes) = samples(N, 24, false, 0);
    plays(
        &wave_file(&[plain(2, 20), riff(b"data", &bytes)]),
        24,
        &wanted,
    );
    plays(
        &wave_file(&[extensible(1, 2, 24, 20, 3), riff(b"data", &bytes)]),
        24,
        &wanted,
    );
}

#[test]
fn a_mask_is_told_when_it_names_every_channel() {
    let mask = |channels, mask| {
        let file = wave_file(&[
            extensible(1, channels, 16, 16, mask),
            riff(b"data", &[0; 48]),
        ]);
        open(&file).unwrap().info().channel_mask
    };
    assert_eq!(mask(6, 0x60F), 0x60F);
    assert_eq!(mask(6, 0x3), 0);
}

#[test]
fn rf64_tells_its_length_in_64_bits() {
    let (wanted, bytes) = samples(4000, 16, false, 0);
    let file = |size: u64, field: usize| {
        let sizes = [0, size, 2000].map(u64::to_le_bytes).concat();
        let chunks = [
            riff(b"ds64", &[&sizes[..], &[0; 4]].concat()),
            plain(2, 16),
            part(true, b"data", field, &bytes),
            riff(b"LIST", b"after"),
        ];
        [b"RF64\xFF\xFF\xFF\xFFWAVE", &chunks.concat()[..]].concat()
    };
    plays(&file(8000, 0xFFFF_FFFF), 16, &wanted);
    plays(&file(0, 8000), 16, &wanted);
    let mut short = open(&file(1 << 40, 0xFFFF_FFFF)).unwrap();
    assert_eq!(short.info().frames, Some(1 << 38));
    assert_eq!(decode(&mut short, 999).1, Some(ENDS_EARLY));
    short.seek((1 << 38) - 1).unwrap();
    assert_eq!(decode(&mut short, 999), (vec![], Some(ENDS_EARLY)));
    open(&file(u64::MAX, 0xFFFF_FFFF)).unwrap().seek(1).unwrap();
}

#[test]
fn a_length_past_the_end_is_an_error_unless_it_stands_for_none() {
    let (wanted, bytes) = samples(4000, 16, false, 0);
    let file = |length| wave_file(&[plain(2, 16), part(true, b"data", length, &bytes)]);
    for unknown in [0xFFFF_FFFF, 0x7FFF_FFFF, 0xFFFF_FFDB, 8000 + 44, 8001] {
        plays(&file(unknown), 16, &wanted);
    }
    let mut cut = open(&file(16_000)).unwrap();
    assert_eq!(cut.info().frames, Some(4000));
    assert_eq!(decode(&mut cut, 300), (wanted.clone(), Some(ENDS_EARLY)));
    // Half a frame at the end is not played.
    let odd = wave_file(&[plain(2, 16), riff(b"data", &[&bytes[..], b"abc"].concat())]);
    plays(&odd, 16, &wanted);

    let cut = part(false, b"SSND", 16_008, &[&[0; 8], &bytes[..]].concat());
    let mut cut = open(&aiff_file(b"AIFF", &[common(2, 4000, 16, b""), cut])).unwrap();
    assert_eq!(decode(&mut cut, 300).0.len(), 4000);
    assert_eq!(decode(&mut cut, 300), (vec![], Some(ENDS_EARLY)));
}

#[test]
fn every_aiff_form_plays() {
    for (bits, codec, big) in [
        (16, &b""[..], true),
        (24, b"", true),
        (16, b"NONE\0\0", true),
        (24, b"twos\0\0", true),
        (16, b"sowt\0\0", false),
        (24, b"sowt\0\0", false),
        (24, b"in24\0\0", true),
    ] {
        let kind = if codec.is_empty() { b"AIFF" } else { b"AIFC" };
        let (wanted, bytes) = samples(40_000, bits, big, 0);
        let common = |frames| common(2, frames, bits as u16, codec);
        let tail = iff(b"ANNO", b"behind");
        let files = [
            [common(20_000), sound_of(0, &bytes), tail.clone()],
            [sound_of(0, &bytes), tail.clone(), common(20_000)],
            [
                common(0),
                sound_of(5, &[&[9; 5], &bytes[..]].concat()),
                tail.clone(),
            ],
            [common(50_000), sound_of(0, &bytes), tail],
        ];
        for file in files {
            plays(&aiff_file(kind, &file), bits, &wanted);
        }
        let fewer = aiff_file(kind, &[common(100), sound_of(0, &bytes)]);
        plays(&fewer, bits, &wanted[..200]);
    }
}

#[test]
fn what_is_not_played_is_refused() {
    let data = riff(b"data", &[0; 48]);
    let unsupported = |file: &[u8]| matches!(open(file), Err(Error::Unsupported(_)));
    let corrupt = |file: &[u8]| matches!(open(file), Err(Error::Corrupt(_)));
    for (tag, bits) in [
        (1, 8),
        (1, 32),
        (3, 32),
        (3, 64),
        (2, 4),
        (0x55, 0),
        (1, 40),
        (1, 0),
    ] {
        let fmt = riff(b"fmt ", &format(tag, 2, 44100, bits));
        assert!(
            unsupported(&wave_file(&[fmt, data.clone()])),
            "{tag} {bits}"
        );
    }
    assert!(unsupported(&wave_file(&[
        extensible(1, 2, 32, 32, 3),
        data.clone()
    ])));
    let mut ambisonic = extensible(1, 4, 16, 16, 0);
    *ambisonic.last_mut().unwrap() = 0;
    assert!(unsupported(&wave_file(&[ambisonic, data.clone()])));
    assert!(unsupported(&wave_file(&[plain(2000, 16), data.clone()])));
    for (channels, rate) in [(0, 44100), (2, 0)] {
        let fmt = riff(b"fmt ", &format(1, channels, rate, 16));
        assert!(corrupt(&wave_file(&[fmt, data.clone()])));
    }
    assert!(corrupt(&wave_file(&[data.clone(), plain(2, 16)])));
    assert!(corrupt(&wave_file(&[plain(2, 16)])));
    assert!(corrupt(&wave_file(&[
        plain(2, 16),
        part(true, b"junk", 900, b"ab"),
        data
    ])));
    assert!(corrupt(b"RIFF"));
    assert!(corrupt(b"RIFF\0\0\0\0AVI LIST"));

    let sound = sound_of(0, &[0; 48]);
    for (bits, codec) in [
        (8, &b"NONE\0\0"[..]),
        (32, b"NONE\0\0"),
        (16, b"ima4\0\0"),
        (32, b"fl32\0\0"),
    ] {
        assert!(unsupported(&aiff_file(
            b"AIFC",
            &[common(2, 12, bits, codec), sound.clone()]
        )));
    }
    assert!(corrupt(&aiff_file(
        b"AIFF",
        &[common(0, 12, 16, b""), sound.clone()]
    )));
    assert!(corrupt(&aiff_file(
        b"AIFC",
        &[common(2, 12, 16, b""), sound]
    )));
    assert!(corrupt(&aiff_file(
        b"AIFF",
        &[common(2, 12, 16, b""), sound_of(50, &[0; 48])]
    )));
}

#[test]
fn an_impulse_response_keeps_every_bit() {
    let values = [0.0, 1.0 / 3.0, -1.0, 0.999, 1e-9, 2.5];
    let read = |tag, bits, bytes: Vec<u8>| {
        let fmt = riff(b"fmt ", &format(tag, 1, 96000, bits));
        let mut impulse = Impulse::open(source(&wave_file(&[fmt, riff(b"data", &bytes)]))).unwrap();
        assert_eq!(
            (impulse.info().sample_rate, impulse.info().channels),
            (96000, 1)
        );
        let mut out = vec![9.0; impulse.info().frames.unwrap() as usize + 1];
        let frames = impulse.read(&mut out).unwrap();
        assert_eq!(frames, out.len() - 1);
        out.truncate(frames);
        out
    };
    let doubles = values.iter().flat_map(|v: &f64| v.to_le_bytes()).collect();
    assert_eq!(read(3, 64, doubles), values);
    let floats = values
        .iter()
        .flat_map(|&v| (v as f32).to_le_bytes())
        .collect();
    assert_eq!(read(3, 32, floats), values.map(|v| f64::from(v as f32)));
    for (bytes, full) in [(2, 32768.0), (3, 8_388_608.0), (4, 2_147_483_648.0)] {
        let whole = [0, 1, -1, 12345, -(full as i64), full as i64 - 1];
        let stored = whole
            .iter()
            .flat_map(|v| v.to_le_bytes()[..bytes].to_vec())
            .collect();
        assert_eq!(
            read(1, bytes as u16 * 8, stored),
            whole.map(|v| v as f64 / full)
        );
    }
}

#[test]
fn damaged_headers_do_no_harm() {
    let (_, bytes) = samples(400, 24, false, 0);
    let ds64 = riff(b"ds64", &[0; 28]);
    let mut rf64 = wave_file(&[
        ds64,
        extensible(1, 2, 32, 24, 3),
        part(true, b"data", 0xFFFF_FFFF, &bytes),
    ]);
    rf64[1] = b'F';
    rf64[2..4].copy_from_slice(b"64");
    let files = [
        wave_file(&[plain(2, 24), riff(b"LIST", b"abc"), riff(b"data", &bytes)]),
        rf64,
        aiff_file(
            b"AIFC",
            &[common(2, 200, 24, b"in24\0\0"), sound_of(0, &bytes)],
        ),
    ];
    let mut next = numbers(9);
    for round in 0..60_000 {
        let mut damaged = files[round % files.len()].clone();
        for _ in 0..1 + next() % 4 {
            let values = [next() as u8, 0, 1, 2, 0x7F, 0xFF];
            damaged[next() as usize % 110] = values[next() as usize % values.len()];
        }
        if next().is_multiple_of(4) {
            damaged.truncate(next() as usize % damaged.len());
        }
        if let Ok(mut impulse) = Impulse::open(source(&damaged)) {
            let info = impulse.info();
            assert!(info.frames.unwrap() <= damaged.len() as u64);
            let _ = impulse.read(&mut vec![0.0; info.channels as usize * 10]);
        }
        if let Ok(mut pcm) = open(&damaged) {
            let _ = decode(&mut pcm, 50);
            let frames = pcm.info().frames.unwrap();
            for target in [u64::from(next()) % frames.max(1), frames.saturating_sub(1)] {
                if pcm.seek(target).is_ok() {
                    let _ = decode(&mut pcm, 50);
                }
            }
        }
    }
}

struct Largest(Bytes, std::sync::Arc<std::sync::atomic::AtomicUsize>);

impl Source for Largest {
    fn size(&self) -> u64 {
        self.0.size()
    }
    fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
        self.1
            .fetch_max(out.len(), std::sync::atomic::Ordering::Relaxed);
        self.0.read_at(offset, out)
    }
}

#[test]
fn a_damaged_rate_reads_no_more_than_the_file() {
    let sound = vec![1; 100_000];
    let file = wave_file(&[
        riff(b"fmt ", &format(1, 2, 100_000_000, 16)),
        riff(b"data", &sound),
    ]);
    let size = file.len();
    let largest = std::sync::Arc::default();
    let mut pcm = Pcm::wave(Box::new(Largest(
        Bytes(file),
        std::sync::Arc::clone(&largest),
    )))
    .unwrap();
    assert_eq!(decode(&mut pcm, 1000).0.len(), sound.len() / 2);
    pcm.seek(20_000).unwrap();
    assert_eq!(decode(&mut pcm, 1000).0.len(), sound.len() / 2 - 40_000);
    assert!(largest.load(std::sync::atomic::Ordering::Relaxed) <= size);
}
