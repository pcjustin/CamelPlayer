// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! MPEG-1, MPEG-2 and MPEG-2.5 Layer III, written from the Fraunhofer IIS document "MPEG-Layer3 Bitstream Syntax and
//! Decoding" (its tables in `tables.rs`) and, for the formulas it lost, K. Lagerström's thesis "Design and
//! Implementation of an MPEG-1 Layer III Audio Decoder" (Chalmers, 2001).

mod stream;
mod tables;
#[cfg(test)]
mod tests;

use crate::{Error, Result};
use std::f64::consts::PI;
use std::sync::OnceLock;
use tables::*;

pub use stream::open;

const DAMAGED: Error = Error::Corrupt(c"the MP3 frame is damaged");

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Version {
    Mpeg1,
    Mpeg2,
    Mpeg25,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Header {
    pub version: Version,
    pub crc: bool,
    /// kbit/s; 0 for free format.
    pub bitrate: u32,
    pub sample_rate: u32,
    /// Into the band tables: 44.1, 48, 32 kHz, then MPEG-2's and MPEG-2.5's.
    rate_index: usize,
    pub padding: bool,
    pub mode: u32,
    pub mode_extension: u32,
}

const BITRATES: [[u32; 15]; 2] = [
    [
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320,
    ],
    [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160],
];
const RATES: [u32; 9] = [44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000];

impl Header {
    /// A Layer III frame header, or `None`.
    pub fn parse(b: [u8; 4]) -> Option<Self> {
        let word = u32::from_be_bytes(b);
        if word >> 21 != 0x7ff || (word >> 17) & 3 != 1 {
            return None;
        }
        let version = match (word >> 19) & 3 {
            0 => Version::Mpeg25,
            2 => Version::Mpeg2,
            3 => Version::Mpeg1,
            _ => return None,
        };
        let bitrate_index = (word >> 12) & 15;
        let rate = (word >> 10) & 3;
        if bitrate_index == 15 || rate == 3 {
            return None;
        }
        let rate_index = match version {
            Version::Mpeg1 => 0,
            Version::Mpeg2 => 3,
            Version::Mpeg25 => 6,
        } + rate as usize;
        Some(Self {
            version,
            crc: (word >> 16) & 1 == 0,
            bitrate: BITRATES[usize::from(version != Version::Mpeg1)][bitrate_index as usize],
            sample_rate: RATES[rate_index],
            rate_index,
            padding: (word >> 9) & 1 == 1,
            mode: (word >> 6) & 3,
            mode_extension: (word >> 4) & 3,
        })
    }

    pub fn channels(&self) -> usize {
        if self.mode == 3 {
            1
        } else {
            2
        }
    }

    fn granules(&self) -> usize {
        if self.version == Version::Mpeg1 {
            2
        } else {
            1
        }
    }

    /// Samples per channel.
    pub fn samples(&self) -> usize {
        self.granules() * 576
    }

    /// The frame's bytes; 0 for free format, whose length only the next frame tells.
    pub fn length(&self) -> usize {
        let slots = if self.version == Version::Mpeg1 {
            144_000
        } else {
            72_000
        };
        (slots * self.bitrate / self.sample_rate) as usize + usize::from(self.padding)
    }

    /// Header, CRC and side information.
    pub fn static_bytes(&self) -> usize {
        let side = match (self.version == Version::Mpeg1, self.channels()) {
            (true, 1) => 17,
            (true, _) => 32,
            (false, 1) => 9,
            (false, _) => 17,
        };
        4 + if self.crc { 2 } else { 0 } + side
    }
}

struct Bits<'a> {
    bytes: &'a [u8],
    at: usize,
}

impl Bits<'_> {
    fn peek(&self, count: u32) -> u32 {
        let byte = self.at / 8;
        if let Some(word) = self.bytes.get(byte..byte + 8) {
            let word = u64::from_be_bytes(word.try_into().unwrap_or_default());
            return ((word << (self.at % 8)) >> (64 - count)) as u32;
        }
        let mut word = [0u8; 8];
        let rest = self.bytes.get(byte..).unwrap_or_default();
        let have = rest.len().min(8);
        word[..have].copy_from_slice(&rest[..have]);
        ((u64::from_be_bytes(word) << (self.at % 8)) >> (64 - count)) as u32
    }

    fn take(&mut self, count: u32) -> u32 {
        if count == 0 {
            return 0;
        }
        let value = self.peek(count);
        self.at += count as usize;
        value
    }
}

const FIRST_BITS: u32 = 10;

/// A code book by a table of its next FIRST_BITS bits, the longer codes by a search: (value, length).
struct Book {
    first: Vec<(u16, u8)>,
    long: Vec<(u32, u8, u16)>,
}

impl Book {
    fn new(codes: impl Iterator<Item = (u16, u8, u32)>) -> Self {
        let mut first = vec![(0, 0); 1 << FIRST_BITS];
        let mut long = Vec::new();
        for (value, length, code) in codes {
            if u32::from(length) <= FIRST_BITS {
                let shift = FIRST_BITS - u32::from(length);
                let from = (code as usize) << shift;
                first[from..from + (1 << shift)].fill((value, length));
            } else {
                long.push((code, length, value));
            }
        }
        Self { first, long }
    }

    #[inline]
    fn decode(&self, b: &mut Bits) -> Result<u16> {
        let (value, length) = self.first[b.peek(FIRST_BITS) as usize];
        if length != 0 {
            b.at += usize::from(length);
            return Ok(value);
        }
        let ahead = b.peek(24);
        for &(code, length, value) in &self.long {
            if ahead >> (24 - u32::from(length)) == code {
                b.at += usize::from(length);
                return Ok(value);
            }
        }
        Err(DAMAGED)
    }
}

struct Books {
    pairs: Vec<Option<Book>>,
    quads: [Book; 2],
}

fn books() -> &'static Books {
    static BOOKS: OnceLock<Books> = OnceLock::new();
    BOOKS.get_or_init(|| Books {
        pairs: BIG_VALUES
            .iter()
            .map(|&(pairs, _)| {
                (!pairs.is_empty()).then(|| {
                    Book::new(pairs.iter().map(|&(x, y, length, code)| {
                        (u16::from(x) << 4 | u16::from(y), length, code)
                    }))
                })
            })
            .collect(),
        quads: [&QUADS_A, &QUADS_B].map(|q| {
            Book::new(
                q.iter()
                    .map(|&(v, length, code)| (u16::from(v), length, code)),
            )
        }),
    })
}

/// |i|^(4/3) for every value a pair can code.
fn power43() -> &'static [f64] {
    static TABLE: OnceLock<Vec<f64>> = OnceLock::new();
    TABLE.get_or_init(|| (0..8207).map(|i| f64::from(i).powf(4.0 / 3.0)).collect())
}

#[derive(Default, Clone, Copy)]
struct Granule {
    part2_3_length: usize,
    big_values: usize,
    global_gain: i32,
    scalefac_compress: u32,
    block_type: u32,
    mixed: bool,
    table_select: [usize; 3],
    subblock_gain: [i32; 3],
    region0_count: usize,
    region1_count: usize,
    preflag: bool,
    scalefac_scale: bool,
    count1_table: usize,
}

impl Granule {
    fn short(&self) -> bool {
        self.block_type == 2
    }
}

struct Side {
    main_data_begin: usize,
    scfsi: [[bool; 4]; 2],
    granules: [[Granule; 2]; 2],
}

fn side_info(b: &mut Bits, h: &Header) -> Result<Side> {
    let mpeg1 = h.version == Version::Mpeg1;
    let channels = h.channels();
    let mut side = Side {
        main_data_begin: b.take(if mpeg1 { 9 } else { 8 }) as usize,
        scfsi: [[false; 4]; 2],
        granules: [[Granule::default(); 2]; 2],
    };
    b.take(match (mpeg1, channels) {
        (true, 1) => 5,
        (true, _) => 3,
        (false, 1) => 1,
        (false, _) => 2,
    });
    if mpeg1 {
        for scfsi in &mut side.scfsi[..channels] {
            for band in scfsi {
                *band = b.take(1) == 1;
            }
        }
    }
    for granule in &mut side.granules[..h.granules()] {
        for g in &mut granule[..channels] {
            g.part2_3_length = b.take(12) as usize;
            g.big_values = b.take(9) as usize;
            g.global_gain = b.take(8) as i32;
            g.scalefac_compress = b.take(if mpeg1 { 4 } else { 9 });
            if b.take(1) == 1 {
                g.block_type = b.take(2);
                g.mixed = b.take(1) == 1;
                for t in &mut g.table_select[..2] {
                    *t = b.take(5) as usize;
                }
                for gain in &mut g.subblock_gain {
                    *gain = b.take(3) as i32;
                }
                if g.block_type == 0 || g.big_values > 288 {
                    return Err(DAMAGED);
                }
                g.region0_count = if g.short() && !g.mixed { 8 } else { 7 };
                g.region1_count = 20 - g.region0_count;
            } else {
                for t in &mut g.table_select {
                    *t = b.take(5) as usize;
                }
                g.region0_count = b.take(4) as usize;
                g.region1_count = b.take(3) as usize;
            }
            if mpeg1 {
                g.preflag = b.take(1) == 1;
            }
            g.scalefac_scale = b.take(1) == 1;
            g.count1_table = b.take(1) as usize;
            if g.big_values > 288 {
                return Err(DAMAGED);
            }
        }
    }
    Ok(side)
}

/// A granule/channel's scale factors: long bands, then short bands by window; and, for MPEG-2's intensity stereo,
/// the largest value each could take.
#[derive(Clone, Copy)]
struct Scales {
    long: [i32; 22],
    short: [[i32; 3]; 13],
    long_max: [i32; 22],
    short_max: [[i32; 3]; 13],
    intensity_scale: bool,
}

impl Default for Scales {
    fn default() -> Self {
        Self {
            long: [0; 22],
            short: [[0; 3]; 13],
            long_max: [-1; 22],
            short_max: [[-1; 3]; 13],
            intensity_scale: false,
        }
    }
}

const SLEN: [(u32, u32); 16] = [
    (0, 0),
    (0, 1),
    (0, 2),
    (0, 3),
    (3, 0),
    (1, 1),
    (1, 2),
    (1, 3),
    (2, 1),
    (2, 2),
    (2, 3),
    (3, 1),
    (3, 2),
    (3, 3),
    (4, 2),
    (4, 3),
];

/// MPEG-1's scale factors; `previous` holds granule 0's for the bands scfsi shares.
fn scales_mpeg1(
    b: &mut Bits,
    g: &Granule,
    scfsi: &[bool; 4],
    granule: usize,
    previous: &Scales,
) -> Scales {
    let (slen1, slen2) = SLEN[g.scalefac_compress as usize];
    let mut s = Scales::default();
    if g.short() {
        let long_bands = if g.mixed { 8 } else { 0 };
        for sf in &mut s.long[..long_bands] {
            *sf = b.take(slen1) as i32;
        }
        let first = if g.mixed { 3 } else { 0 };
        for (sfb, windows) in s.short.iter_mut().enumerate().take(12).skip(first) {
            let bits = if sfb < 6 { slen1 } else { slen2 };
            for sf in windows {
                *sf = b.take(bits) as i32;
            }
        }
    } else {
        for (group, bands) in [(0, 0..6), (1, 6..11), (2, 11..16), (3, 16..21)] {
            let bits = if group < 2 { slen1 } else { slen2 };
            for sfb in bands {
                s.long[sfb] = if granule == 1 && scfsi[group] {
                    previous.long[sfb]
                } else {
                    b.take(bits) as i32
                };
            }
        }
    }
    s
}

const PARTITIONS: [[[usize; 4]; 3]; 6] = [
    [[6, 5, 5, 5], [9, 9, 9, 9], [6, 9, 9, 9]],
    [[6, 5, 7, 3], [9, 9, 12, 6], [6, 9, 12, 6]],
    [[11, 10, 0, 0], [18, 18, 0, 0], [15, 18, 0, 0]],
    [[7, 7, 7, 0], [12, 12, 12, 0], [6, 15, 12, 0]],
    [[6, 6, 6, 3], [12, 9, 9, 6], [6, 12, 9, 6]],
    [[8, 8, 5, 0], [15, 12, 9, 0], [6, 18, 9, 0]],
];

/// MPEG-2's scale factors, in four partitions; returns them and preflag.
fn scales_mpeg2(b: &mut Bits, g: &Granule, intensity_channel: bool) -> (Scales, bool) {
    let c = g.scalefac_compress;
    let (case, slen, preflag, intensity_scale) = if !intensity_channel {
        match c {
            0..400 => (
                0,
                [(c >> 4) / 5, (c >> 4) % 5, (c % 16) >> 2, c % 4],
                false,
                false,
            ),
            400..500 => {
                let c = c - 400;
                (1, [(c >> 2) / 5, (c >> 2) % 5, c % 4, 0], false, false)
            }
            _ => {
                let c = c - 500;
                (2, [c / 3, c % 3, 0, 0], true, false)
            }
        }
    } else {
        let i = c >> 1;
        let scale = c % 2 == 1;
        match i {
            0..180 => (3, [i / 36, (i % 36) / 6, (i % 36) % 6, 0], false, scale),
            180..244 => {
                let i = i - 180;
                (4, [(i % 64) >> 4, (i % 16) >> 2, i % 4, 0], false, scale)
            }
            _ => {
                let i = i - 244;
                (5, [i / 3, i % 3, 0, 0], false, scale)
            }
        }
    };
    let kind = match (g.short(), g.mixed) {
        (false, _) => 0,
        (true, false) => 1,
        (true, true) => 2,
    };
    let mut values = Vec::with_capacity(40);
    for (&count, &bits) in PARTITIONS[case][kind].iter().zip(&slen) {
        for _ in 0..count {
            values.push((b.take(bits) as i32, (1i32 << bits) - 1));
        }
    }
    let mut s = Scales {
        intensity_scale,
        ..Scales::default()
    };
    let mut next = values.into_iter();
    if g.short() {
        let long_bands = if g.mixed { 6 } else { 0 };
        for sfb in 0..long_bands {
            (s.long[sfb], s.long_max[sfb]) = next.next().unwrap_or((0, 0));
        }
        for sfb in if g.mixed { 3 } else { 0 }..12 {
            for w in 0..3 {
                (s.short[sfb][w], s.short_max[sfb][w]) = next.next().unwrap_or((0, 0));
            }
        }
    } else {
        for sfb in 0..21 {
            (s.long[sfb], s.long_max[sfb]) = next.next().unwrap_or((0, 0));
        }
    }
    (s, preflag)
}

/// The Huffman-coded values of a granule/channel up to `end`; returns the lines after the last one coded.
fn huffman(
    b: &mut Bits,
    g: &Granule,
    end: usize,
    rate_index: usize,
    is: &mut [i32; 576],
) -> Result<usize> {
    let books = books();
    let long = &LONG_BANDS[rate_index];
    let big = g.big_values * 2;
    let (region1, region2) = if g.short() && !g.mixed {
        (3 * usize::from(SHORT_BANDS[rate_index][3]), 576)
    } else if g.block_type != 0 {
        (usize::from(long[8]), 576)
    } else {
        let r1 = usize::from(long[(g.region0_count + 1).min(22)]);
        let r2 = usize::from(long[(g.region0_count + g.region1_count + 2).min(22)]);
        (r1, r2)
    };
    let mut i = 0;
    for (region, stop) in [(0, region1), (1, region2), (2, big)] {
        let stop = stop.min(big);
        let table = g.table_select[region];
        let linbits = BIG_VALUES[table].1;
        let book = match &books.pairs[table] {
            None if table == 0 => {
                i = i.max(stop);
                continue;
            }
            None => return Err(DAMAGED),
            Some(book) => book,
        };
        while i < stop {
            let v = book.decode(b)?;
            // Escapes and signs, at most 2 × 14 bits, from one read.
            let bits = b.peek(32);
            let mut used = 0;
            for (n, v) in [i32::from(v >> 4), i32::from(v & 15)]
                .into_iter()
                .enumerate()
            {
                let mut v = v;
                if v == 15 && linbits > 0 {
                    v += (bits << used >> (32 - linbits)) as i32;
                    used += linbits;
                }
                let coded = u32::from(v != 0);
                let negative = (bits << used >> 31) as i32 & coded as i32;
                is[i + n] = (v ^ -negative) + negative;
                used += coded;
            }
            b.at += used as usize;
            i += 2;
        }
    }
    let book = &books.quads[g.count1_table];
    while b.at < end && i + 4 <= 576 {
        let v = book.decode(b)?;
        let bits = b.peek(4);
        let mut used = 0;
        let mut quad = [0i32; 4];
        for (n, q) in quad.iter_mut().enumerate() {
            let coded = u32::from(v >> (3 - n) & 1);
            *q = coded as i32 * (1 - 2 * (bits << used >> 3 & 1) as i32);
            used += coded as usize;
        }
        b.at += used;
        if b.at > end {
            break;
        }
        is[i..i + 4].copy_from_slice(&quad);
        i += 4;
    }
    if b.at > end && i <= big {
        return Err(DAMAGED);
    }
    b.at = end;
    Ok(i)
}

/// Lines `start..end` of the spectrum are in short window `w` of band `sfb`, or a long band.
#[derive(Clone, Copy)]
enum Band {
    Long(usize),
    Short(usize, usize),
}

/// The bands of a granule in the order of its lines before reordering, with their lines.
fn bands(g: &Granule, rate_index: usize) -> Vec<(Band, usize, usize)> {
    let long = &LONG_BANDS[rate_index];
    let short = &SHORT_BANDS[rate_index];
    let mut out = Vec::with_capacity(39);
    let (long_bands, first_short) = match (g.short(), g.mixed) {
        (false, _) => (22, 13),
        (true, false) => (0, 0),
        (true, true) => (if rate_index < 3 { 8 } else { 6 }, 3),
    };
    for sfb in 0..long_bands {
        out.push((
            Band::Long(sfb),
            usize::from(long[sfb]),
            usize::from(long[sfb + 1]),
        ));
    }
    for sfb in first_short..13 {
        let (start, width) = (
            usize::from(short[sfb]),
            usize::from(short[sfb + 1] - short[sfb]),
        );
        for w in 0..3 {
            let from = 3 * start + w * width;
            out.push((Band::Short(sfb, w), from, from + width));
        }
    }
    out
}

fn requantize(
    g: &Granule,
    s: &Scales,
    preflag: bool,
    rate_index: usize,
    is: &[i32; 576],
    xr: &mut [f64; 576],
) {
    let pow43 = power43();
    let multiplier = if g.scalefac_scale { 1.0 } else { 0.5 };
    for (band, start, end) in bands(g, rate_index) {
        let exponent = match band {
            Band::Long(sfb) => {
                let pre = if preflag && sfb < 22 {
                    i32::from(PRETAB[sfb])
                } else {
                    0
                };
                0.25 * f64::from(g.global_gain - 210) - multiplier * f64::from(s.long[sfb] + pre)
            }
            Band::Short(sfb, w) => {
                0.25 * f64::from(g.global_gain - 210 - 8 * g.subblock_gain[w])
                    - multiplier * f64::from(s.short[sfb][w])
            }
        };
        let gain = exponent.exp2();
        for i in start..end {
            let v = is[i];
            let magnitude = pow43[v.unsigned_abs().min(8206) as usize] * gain;
            xr[i] = if v < 0 { -magnitude } else { magnitude };
        }
    }
}

/// Intensity stereo's (left, right) factors for a band's position, `None` where the position is illegal.
fn intensity(h: &Header, position: i32, max: i32, intensity_scale: bool) -> Option<(f64, f64)> {
    if h.version == Version::Mpeg1 {
        if position == 7 {
            return None;
        }
        if position == 6 {
            return Some((1.0, 0.0));
        }
        let ratio = (f64::from(position) * PI / 12.0).tan();
        Some((ratio / (1.0 + ratio), 1.0 / (1.0 + ratio)))
    } else {
        if position == max {
            return None;
        }
        let x = if intensity_scale { 1.0 } else { 2.0 };
        Some(if position == 0 {
            (1.0, 1.0)
        } else if position % 2 == 1 {
            ((-f64::from(position + 1) / (4.0 * x)).exp2(), 1.0)
        } else {
            (1.0, (-f64::from(position) / (4.0 * x)).exp2())
        })
    }
}

fn stereo(h: &Header, g: &Granule, right: &Scales, xr: &mut [[f64; 576]; 2]) {
    let ms = h.mode_extension & 2 != 0;
    let intensity_on = h.mode_extension & 1 != 0;
    let mut coded = [false; 576];
    if intensity_on {
        let all = bands(g, h.rate_index);
        let nonzero = |b: &(Band, usize, usize)| xr[1][b.1..b.2].iter().any(|&v| v != 0.0);
        // A band is intensity coded above the last band of its window, or of the long part, that has a value.
        let mut above = [true; 4]; // the long part, then each window
        let mut is_band = vec![false; all.len()];
        for (n, band) in all.iter().enumerate().rev() {
            let slot = match band.0 {
                Band::Long(_) => 0,
                Band::Short(_, w) => 1 + w,
            };
            if nonzero(band) {
                above[slot] = false;
                if slot > 0 {
                    above[0] = false;
                }
            }
            is_band[n] = above[slot];
        }
        for (n, &(band, start, end)) in all.iter().enumerate() {
            if !is_band[n] {
                continue;
            }
            let (position, max) = match band {
                Band::Long(sfb) => {
                    let sfb = if sfb == 21 { 20 } else { sfb };
                    (right.long[sfb], right.long_max[sfb])
                }
                Band::Short(sfb, w) => {
                    let sfb = if sfb == 12 { 11 } else { sfb };
                    (right.short[sfb][w], right.short_max[sfb][w])
                }
            };
            if let Some((kl, kr)) = intensity(h, position, max, right.intensity_scale) {
                for i in start..end {
                    let v = xr[0][i];
                    xr[0][i] = v * kl;
                    xr[1][i] = v * kr;
                    coded[i] = true;
                }
            }
        }
    }
    if ms {
        for i in 0..576 {
            if !coded[i] {
                let (m, s) = (xr[0][i], xr[1][i]);
                xr[0][i] = (m + s) * std::f64::consts::FRAC_1_SQRT_2;
                xr[1][i] = (m - s) * std::f64::consts::FRAC_1_SQRT_2;
            }
        }
    }
}

fn reorder(g: &Granule, rate_index: usize, xr: &mut [f64; 576]) {
    let short = &SHORT_BANDS[rate_index];
    let mut out = *xr;
    for sfb in if g.mixed { 3 } else { 0 }..13 {
        let (start, width) = (
            usize::from(short[sfb]),
            usize::from(short[sfb + 1] - short[sfb]),
        );
        for w in 0..3 {
            for j in 0..width {
                out[3 * start + 3 * j + w] = xr[3 * start + w * width + j];
            }
        }
    }
    *xr = out;
}

fn alias(g: &Granule, rate_index: usize, xr: &mut [f64; 576]) {
    let subbands = match (g.short(), g.mixed) {
        (false, _) => 32,
        (true, false) => return,
        (true, true) => {
            usize::from(LONG_BANDS[rate_index][if rate_index < 3 { 8 } else { 6 }]) / 18
        }
    };
    for sb in 1..subbands {
        for (i, &c) in ALIAS.iter().enumerate() {
            let norm = (1.0 + c * c).sqrt();
            let (cs, ca) = (1.0 / norm, c / norm);
            let (lower, upper) = (xr[18 * sb - 1 - i], xr[18 * sb + i]);
            xr[18 * sb - 1 - i] = lower * cs - upper * ca;
            xr[18 * sb + i] = upper * cs + lower * ca;
        }
    }
}

/// Granule `gr`'s spectrum, read from the main data `b`, stereo processed.
fn spectrum(
    h: &Header,
    side: &Side,
    gr: usize,
    b: &mut Bits,
    scales: &mut [[Scales; 2]; 2],
    xr: &mut [[f64; 576]; 2],
) -> Result<()> {
    for ch in 0..h.channels() {
        let g = &side.granules[gr][ch];
        let end = b.at + g.part2_3_length;
        if end > b.bytes.len() * 8 {
            return Err(DAMAGED);
        }
        let (s, preflag) = if h.version == Version::Mpeg1 {
            let previous = scales[0][ch];
            (
                scales_mpeg1(b, g, &side.scfsi[ch], gr, &previous),
                g.preflag,
            )
        } else {
            scales_mpeg2(b, g, ch == 1 && h.mode == 1 && h.mode_extension & 1 != 0)
        };
        if b.at > end {
            return Err(DAMAGED);
        }
        scales[gr][ch] = s;
        let mut is = [0i32; 576];
        huffman(b, g, end, h.rate_index, &mut is)?;
        requantize(g, &s, preflag, h.rate_index, &is, &mut xr[ch]);
    }
    if h.channels() == 2 && h.mode == 1 {
        let (left, right) = (&side.granules[gr][0], &side.granules[gr][1]);
        if left.block_type != right.block_type || left.mixed != right.mixed {
            return Err(DAMAGED);
        }
        stereo(h, right, &scales[gr][1], xr);
    }
    Ok(())
}

struct Transforms {
    long: [[f64; 18]; 36],
    short: [[f64; 6]; 12],
    windows: [[f64; 36]; 4],
    short_window: [f64; 12],
    matrix: [[f64; 32]; 64],
    /// cos(π/72 (2n+1)(2k+1)) by k, then n.
    dct4: [[f64; 18]; 18],
    /// 1 / (2 cos((2k+1)π/2N)) for N = 32, 16, 8, 4, 2, one after another.
    lee: [f64; 62],
}

fn transforms() -> &'static Transforms {
    static T: OnceLock<Transforms> = OnceLock::new();
    T.get_or_init(|| {
        let mut t = Transforms {
            long: [[0.0; 18]; 36],
            short: [[0.0; 6]; 12],
            windows: [[0.0; 36]; 4],
            short_window: [0.0; 12],
            matrix: [[0.0; 32]; 64],
            dct4: [[0.0; 18]; 18],
            lee: [0.0; 62],
        };
        for (k, row) in t.dct4.iter_mut().enumerate() {
            for (n, c) in row.iter_mut().enumerate() {
                *c = (PI / 72.0 * (2 * n + 1) as f64 * (2 * k + 1) as f64).cos();
            }
        }
        let mut at = 0;
        for n in [32, 16, 8, 4, 2] {
            for k in 0..n / 2 {
                t.lee[at + k] = 0.5 / (PI * (2 * k + 1) as f64 / (2 * n) as f64).cos();
            }
            at += n / 2;
        }
        for (i, row) in t.long.iter_mut().enumerate() {
            for (k, c) in row.iter_mut().enumerate() {
                *c = (PI / 72.0 * (2 * i + 1 + 18) as f64 * (2 * k + 1) as f64).cos();
            }
        }
        for (i, row) in t.short.iter_mut().enumerate() {
            for (k, c) in row.iter_mut().enumerate() {
                *c = (PI / 24.0 * (2 * i + 1 + 6) as f64 * (2 * k + 1) as f64).cos();
            }
        }
        let long = |i: usize| (PI / 36.0 * (i as f64 + 0.5)).sin();
        let short = |i: usize| (PI / 12.0 * (i as f64 + 0.5)).sin();
        for i in 0..36 {
            t.windows[0][i] = long(i);
            t.windows[1][i] = match i {
                0..18 => long(i),
                18..24 => 1.0,
                24..30 => short(i - 18),
                _ => 0.0,
            };
            t.windows[3][i] = match i {
                0..6 => 0.0,
                6..12 => short(i - 6),
                12..18 => 1.0,
                _ => long(i),
            };
        }
        for (i, w) in t.short_window.iter_mut().enumerate() {
            *w = short(i);
        }
        for (i, row) in t.matrix.iter_mut().enumerate() {
            for (k, c) in row.iter_mut().enumerate() {
                *c = (((16 + i) * (2 * k + 1)) as f64 * PI / 64.0).cos();
            }
        }
        t
    })
}

/// X_n = Σ x_k cos(π n (2k+1) / 2N), by B. G. Lee's halving into two DCTs of N/2; `lee` holds its factors for N and
/// then for every half.
#[inline(always)]
fn dct2<const N: usize, const H: usize>(
    x: &mut [f64; N],
    lee: &[f64],
    half: fn(&mut [f64; H], &[f64]),
) {
    let mut even = [0.0; H];
    let mut odd = [0.0; H];
    for k in 0..H {
        let (a, b) = (x[k], x[N - 1 - k]);
        even[k] = a + b;
        odd[k] = (a - b) * lee[k];
    }
    half(&mut even, &lee[H..]);
    half(&mut odd, &lee[H..]);
    for m in 0..H {
        x[2 * m] = even[m];
        x[2 * m + 1] = odd[m] + if m + 1 < H { odd[m + 1] } else { 0.0 };
    }
}

fn dct2_1(_: &mut [f64; 1], _: &[f64]) {}
fn dct2_2(x: &mut [f64; 2], lee: &[f64]) {
    dct2(x, lee, dct2_1);
}
fn dct2_4(x: &mut [f64; 4], lee: &[f64]) {
    dct2(x, lee, dct2_2);
}
fn dct2_8(x: &mut [f64; 8], lee: &[f64]) {
    dct2(x, lee, dct2_4);
}
fn dct2_16(x: &mut [f64; 16], lee: &[f64]) {
    dct2(x, lee, dct2_8);
}
fn dct2_32(x: &mut [f64; 32], lee: &[f64]) {
    dct2(x, lee, dct2_16);
}

/// One channel's state from granule to granule.
#[derive(Clone)]
struct Channel {
    overlap: [[f64; 18]; 32],
    /// V as a ring: V_n is `v[(at + n) % 1024]`.
    v: [f64; 1024],
    at: usize,
    /// The formulas as written, for the reference decode.
    direct: bool,
}

impl Default for Channel {
    fn default() -> Self {
        Self {
            overlap: [[0.0; 18]; 32],
            v: [0.0; 1024],
            at: 0,
            direct: false,
        }
    }
}

impl Channel {
    /// The IMDCT, windowing and overlap of one granule; `out` gets 18 samples of each subband.
    fn imdct(
        &mut self,
        g: &Granule,
        rate_index: usize,
        xr: &[f64; 576],
        out: &mut [[f64; 18]; 32],
    ) {
        let t = transforms();
        let long_subbands = match (g.short(), g.mixed) {
            (false, _) => 32,
            (true, false) => 0,
            (true, true) => {
                usize::from(LONG_BANDS[rate_index][if rate_index < 3 { 8 } else { 6 }]) / 18
            }
        };
        for sb in 0..32 {
            let x = &xr[18 * sb..18 * sb + 18];
            let mut y = [0.0; 36];
            if !self.direct && x.iter().all(|&v| v == 0.0) {
            } else if sb < long_subbands {
                let window = &t.windows[if g.short() { 0 } else { g.block_type as usize }];
                if self.direct {
                    for (i, yi) in y.iter_mut().enumerate() {
                        let sum: f64 = x.iter().zip(&t.long[i]).map(|(a, c)| a * c).sum();
                        *yi = sum * window[i];
                    }
                } else {
                    // The 36-point IMDCT is an 18-point DCT-IV, Z, read from its 9th value on with its symmetries.
                    let mut z = [0.0; 18];
                    for (&xk, row) in x.iter().zip(&t.dct4) {
                        for (zn, &c) in z.iter_mut().zip(row) {
                            *zn = xk.mul_add(c, *zn);
                        }
                    }
                    for (i, yi) in y.iter_mut().enumerate() {
                        let v = match i + 9 {
                            n @ 0..18 => z[n],
                            n @ 18..36 => -z[35 - n],
                            n => -z[n - 36],
                        };
                        *yi = v * window[i];
                    }
                }
            } else {
                for w in 0..3 {
                    for i in 0..12 {
                        let sum: f64 = (0..6).map(|k| x[3 * k + w] * t.short[i][k]).sum();
                        y[6 + 6 * w + i] += sum * t.short_window[i];
                    }
                }
            }
            for i in 0..18 {
                out[sb][i] = y[i] + self.overlap[sb][i];
                self.overlap[sb][i] = y[18 + i];
            }
            if sb % 2 == 1 {
                for i in (1..18).step_by(2) {
                    out[sb][i] = -out[sb][i];
                }
            }
        }
    }

    /// 32 samples from one sample of each subband.
    fn synthesize(&mut self, s: &[f64; 32], out: &mut [f64; 32]) {
        let t = transforms();
        self.at = (self.at + 1024 - 64) % 1024;
        let new = &mut self.v[self.at..self.at + 64];
        if self.direct {
            for (i, v) in new.iter_mut().enumerate() {
                *v = s.iter().zip(&t.matrix[i]).map(|(a, c)| a * c).sum();
            }
        } else {
            // V_i = X_(16+i) of the 32-point DCT-II, where X_32 = 0, X_(64-n) = -X_n and X_(64+n) = -X_n.
            let mut x = *s;
            dct2_32(&mut x, &t.lee);
            for (i, v) in new.iter_mut().enumerate() {
                *v = match 16 + i {
                    n @ 16..32 => x[n],
                    32 => 0.0,
                    n @ 33..64 => -x[64 - n],
                    n => -x[n - 64],
                };
            }
        }
        // U_(64i+j) = V_(128i+j) and U_(64i+32+j) = V_(128i+96+j); out_j = Σ U_(32i+j) D_(32i+j).
        *out = [0.0; 32];
        for i in 0..8 {
            let a = &self.v[(self.at + 128 * i) % 1024..][..32];
            let b = &self.v[(self.at + 128 * i + 96) % 1024..][..32];
            let (da, db) = SYNTHESIS_WINDOW[64 * i..64 * i + 64].split_at(32);
            for j in 0..32 {
                out[j] = b[j].mul_add(db[j], a[j].mul_add(da[j], out[j]));
            }
        }
    }
}

/// One stream's decoding state: the bit reservoir, the overlap and the synthesis filter.
#[derive(Default)]
pub struct Decoder {
    reservoir: Vec<u8>,
    channels: [Channel; 2],
}

/// The most main data a frame can point back to.
const RESERVOIR: usize = 511;

impl Decoder {
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    /// The reference decode: every transform by its formula in 64-bit float, against which decoders' accuracy is
    /// measured (RC-R03).
    #[must_use]
    pub fn reference() -> Self {
        let mut decoder = Self::default();
        for channel in &mut decoder.channels {
            channel.direct = true;
        }
        decoder
    }

    pub fn reset(&mut self) {
        let direct = self.channels[0].direct;
        self.reservoir.clear();
        self.channels = Default::default();
        for channel in &mut self.channels {
            channel.direct = direct;
        }
    }

    /// Takes a frame's main data into the reservoir without decoding it, as before the first frame decoded after a
    /// seek.
    pub fn prime(&mut self, frame: &[u8]) {
        if let Some(h) = frame.first_chunk().and_then(|&b| Header::parse(b)) {
            let at = h.static_bytes().min(frame.len());
            self.keep(&frame[at..]);
        }
    }

    fn keep(&mut self, data: &[u8]) {
        self.reservoir.extend_from_slice(data);
        let over = self.reservoir.len().saturating_sub(RESERVOIR);
        self.reservoir.drain(..over);
    }

    /// Decodes the frame `frame` holds exactly and appends its interleaved samples, full scale ±1. A frame whose main
    /// data begins before the reservoir plays as silence.
    pub fn decode(&mut self, frame: &[u8], out: &mut Vec<f32>) -> Result<Header> {
        let h = frame
            .first_chunk()
            .and_then(|&b| Header::parse(b))
            .ok_or(DAMAGED)?;
        let at = h.static_bytes();
        if frame.len() < at {
            return Err(DAMAGED);
        }
        // A frame whose side information or main data does not decode plays as silence, as one whose main data
        // begins before the reservoir does, and the filters run on.
        let side = side_info(
            &mut Bits {
                bytes: &frame[4 + if h.crc { 2 } else { 0 }..at],
                at: 0,
            },
            &h,
        )
        .ok();
        let data = &frame[at..];
        let available = self.reservoir.len();
        let begin = side
            .as_ref()
            .map_or(usize::MAX, |side| side.main_data_begin);
        let missing = begin > available;
        let mut main = Vec::with_capacity(data.len() + if missing { 0 } else { begin });
        if !missing {
            main.extend_from_slice(&self.reservoir[available - begin..]);
        }
        main.extend_from_slice(data);
        self.keep(data);
        let side = side.unwrap_or(Side {
            main_data_begin: 0,
            scfsi: [[false; 4]; 2],
            granules: [[Granule::default(); 2]; 2],
        });

        let channels = h.channels();
        let mut b = Bits {
            bytes: &main,
            at: 0,
        };
        let mut scales = [[Scales::default(); 2]; 2];
        let mut pcm = vec![[0.0f64; 32]; 18 * h.granules()];
        let start = out.len();
        out.resize(start + h.samples() * channels, 0.0);
        for gr in 0..h.granules() {
            let mut xr = [[0.0f64; 576]; 2];
            b.at = side.granules[..gr]
                .iter()
                .flat_map(|g| &g[..channels])
                .map(|g| g.part2_3_length)
                .sum();
            if !missing && spectrum(&h, &side, gr, &mut b, &mut scales, &mut xr).is_err() {
                xr = [[0.0; 576]; 2];
            }
            for ch in 0..channels {
                let g = &side.granules[gr][ch];
                if g.short() {
                    reorder(g, h.rate_index, &mut xr[ch]);
                }
                alias(g, h.rate_index, &mut xr[ch]);
                let mut subbands = [[0.0; 18]; 32];
                self.channels[ch].imdct(g, h.rate_index, &xr[ch], &mut subbands);
                for t in 0..18 {
                    let s: [f64; 32] = std::array::from_fn(|sb| subbands[sb][t]);
                    self.channels[ch].synthesize(&s, &mut pcm[18 * gr + t]);
                }
                for (n, block) in pcm[18 * gr..18 * gr + 18].iter().enumerate() {
                    for (j, &v) in block.iter().enumerate() {
                        out[start + ((gr * 18 + n) * 32 + j) * channels + ch] = v as f32;
                    }
                }
            }
        }
        Ok(h)
    }
}
