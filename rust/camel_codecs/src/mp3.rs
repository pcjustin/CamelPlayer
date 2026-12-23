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
use std::f64::consts::{FRAC_1_SQRT_2, PI};
use std::sync::OnceLock;
use tables::*;

pub use stream::open;

#[cfg(target_arch = "aarch64")]
#[inline(always)]
fn fma(a: f32, b: f32, c: f32) -> f32 {
    a.mul_add(b, c)
}
#[cfg(not(target_arch = "aarch64"))]
#[inline(always)]
fn fma(a: f32, b: f32, c: f32) -> f32 {
    a * b + c
}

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
        (self.window() >> (64 - count)) as u32
    }

    /// The next 64 bits, of which at least 57 are the stream's.
    #[inline]
    fn window(&self) -> u64 {
        let byte = self.at / 8;
        let word = match self.bytes.get(byte..byte + 8) {
            Some(word) => u64::from_be_bytes(word.try_into().unwrap_or_default()),
            None => {
                let mut word = [0u8; 8];
                let rest = self.bytes.get(byte..).unwrap_or_default();
                word[..rest.len().min(8)].copy_from_slice(&rest[..rest.len().min(8)]);
                u64::from_be_bytes(word)
            }
        };
        word << (self.at % 8)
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

/// The bits ahead kept in a register: after `refill`, at least 56 of them.
struct Cache<'a> {
    bytes: &'a [u8],
    bits: u64,
    count: u32,
    next: usize,
}

impl<'a> Cache<'a> {
    fn new(b: &Bits<'a>) -> Self {
        let mut cache = Self {
            bytes: b.bytes,
            bits: 0,
            count: 0,
            next: b.at / 8,
        };
        cache.refill();
        cache.consume((b.at % 8) as u32);
        cache
    }

    /// Tops the register up with whole bytes, without a branch.
    #[inline]
    fn refill(&mut self) {
        let word = match self.bytes.get(self.next..self.next + 8) {
            Some(word) => u64::from_be_bytes(word.try_into().unwrap_or_default()),
            None => Bits {
                bytes: self.bytes,
                at: self.next * 8,
            }
            .window(),
        };
        self.bits |= word >> self.count;
        self.next += ((63 - self.count) >> 3) as usize;
        self.count |= 56;
    }

    #[inline]
    fn consume(&mut self, count: u32) {
        self.bits <<= count;
        self.count -= count;
    }

    fn position(&self) -> usize {
        self.next * 8 - self.count as usize
    }
}

const FIRST_BITS: u32 = 10;

/// A code book by a table of its next FIRST_BITS bits, the longer codes by a search; built as the program compiles.
#[derive(Clone, Copy)]
struct Book {
    /// (x << 4 | y, code length), or a length of 0 for a longer code.
    first: [(u8, u8); 1 << FIRST_BITS],
    /// The pair with its signs and the bits it takes, when the next FIRST_BITS bits hold them and no escape; else 0
    /// bits.
    whole: [([i8; 2], u8); 1 << FIRST_BITS],
    /// (code, length, value) of the longer codes.
    long: [(u32, u8, u8); 256],
    longs: usize,
}

impl Book {
    const fn new(codes: Pairs) -> Self {
        let mut book = Self {
            first: [(0, 0); 1 << FIRST_BITS],
            whole: [([0; 2], 0); 1 << FIRST_BITS],
            long: [(0, 0, 0); 256],
            longs: 0,
        };
        let mut n = 0;
        while n < codes.len() {
            let (x, y, length, code) = codes[n];
            if length as u32 <= FIRST_BITS {
                let shift = FIRST_BITS - length as u32;
                let mut k = 0;
                while k < 1 << shift {
                    book.first[((code as usize) << shift) + k] = (x << 4 | y, length);
                    k += 1;
                }
            } else {
                book.long[book.longs] = (code, length, x << 4 | y);
                book.longs += 1;
            }
            n += 1;
        }
        let mut w = 0;
        while w < 1 << FIRST_BITS {
            let (v, length) = book.first[w];
            let (x, y) = (v >> 4, v & 15);
            let window = (w as u64) << (64 - FIRST_BITS);
            let mut used = length as u32;
            let mut pair = [0i8; 2];
            let mut k = 0;
            while k < 2 {
                let v = if k == 0 { x } else { y } as i8;
                if v != 0 {
                    pair[k] = if window << used >> 63 == 1 { -v } else { v };
                    used += 1;
                }
                k += 1;
            }
            if length != 0 && x != 15 && y != 15 && used <= FIRST_BITS {
                book.whole[w] = (pair, used as u8);
            }
            w += 1;
        }
        book
    }

    /// The value whose code starts `window`, and the code's length.
    #[inline]
    fn lookup(&self, window: u64) -> Result<(u8, u32)> {
        let (value, length) = self.first[(window >> (64 - FIRST_BITS)) as usize];
        if length != 0 {
            return Ok((value, u32::from(length)));
        }
        let ahead = (window >> 40) as u32;
        for &(code, length, value) in &self.long[..self.longs] {
            if ahead >> (24 - u32::from(length)) == code {
                return Ok((value, u32::from(length)));
            }
        }
        Err(DAMAGED)
    }
}

/// The big_values tables with codes; 16 to 23 and 24 to 31 share theirs, differing in linbits alone.
const BOOK_TABLES: [usize; 15] = [1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16, 24];

static BOOKS: [Book; 15] = {
    let mut books = [Book::new(&[]); 15];
    let mut n = 0;
    while n < 15 {
        books[n] = Book::new(BIG_VALUES[BOOK_TABLES[n]].0);
        n += 1;
    }
    books
};

/// The book of big_values table `table`, if it has codes.
fn pair_book(table: usize) -> Option<&'static Book> {
    let n = match table {
        16..24 => 13,
        24.. => 14,
        _ => BOOK_TABLES.iter().position(|&t| t == table)?,
    };
    BOOKS.get(n)
}

/// The count1 books by their next 10 bits, which hold a code and its signs: the quad and the bits it takes.
static QUADS: [[([i8; 4], u8); 1024]; 2] = [quads(&QUADS_A), quads(&QUADS_B)];

const fn quads(codes: &[(u8, u8, u32); 16]) -> [([i8; 4], u8); 1024] {
    let mut out = [([0; 4], 0); 1024];
    let mut n = 0;
    while n < 16 {
        let (v, length, code) = codes[n];
        let shift = 10 - length as u32;
        let mut k = 0;
        while k < 1 << shift {
            let window = ((((code as usize) << shift) + k) as u64) << 54;
            let mut used = length as u32;
            let mut quad = [0i8; 4];
            let mut q = 0;
            while q < 4 {
                if v >> (3 - q) & 1 == 1 {
                    quad[q] = if window << used >> 63 == 1 { -1 } else { 1 };
                    used += 1;
                }
                q += 1;
            }
            out[((code as usize) << shift) + k] = (quad, used as u8);
            k += 1;
        }
        n += 1;
    }
    out
}

/// i^(4/3) for the values a code gives without an escape, and somewhat beyond.
fn power43() -> &'static [f64; 256] {
    static TABLE: OnceLock<[f64; 256]> = OnceLock::new();
    TABLE.get_or_init(|| std::array::from_fn(|i| (i as f64).powf(4.0 / 3.0)))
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
/// The pair whose code starts `window`, escapes and signs read, and the bits it takes.
#[inline(always)]
fn pair(book: &Book, window: u64, linbits: u32) -> Result<([i32; 2], u32)> {
    let (pair, used) = book.whole[(window >> (64 - FIRST_BITS)) as usize];
    if used != 0 {
        return Ok((pair.map(i32::from), u32::from(used)));
    }
    let (v, mut used) = book.lookup(window)?;
    let mut pair = [i32::from(v >> 4), i32::from(v & 15)];
    for v in &mut pair {
        if *v == 15 && linbits > 0 {
            *v += (window << used >> (64 - linbits)) as i32;
            used += linbits;
        }
        let coded = u32::from(*v != 0);
        let negative = (window << used >> 63) as i32 & coded as i32;
        *v = (*v ^ -negative) + negative;
        used += coded;
    }
    Ok((pair, used))
}

fn huffman(
    b: &mut Bits,
    g: &Granule,
    end: usize,
    rate_index: usize,
    is: &mut [i32; 576],
) -> Result<usize> {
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
    let mut cache = Cache::new(b);
    for (region, stop) in [(0, region1), (1, region2), (2, big)] {
        let stop = stop.min(big);
        let table = g.table_select[region];
        let linbits = BIG_VALUES[table].1;
        let book = match pair_book(table) {
            None if table == 0 => {
                if stop > i {
                    is[i..stop].fill(0);
                    i = stop;
                }
                continue;
            }
            None => return Err(DAMAGED),
            Some(book) => book,
        };
        while i < stop && linbits == 0 {
            // Two codes of up to 19 bits and their signs: within one refill.
            cache.refill();
            for _ in 0..2 {
                let (pair, used) = pair(book, cache.bits, 0)?;
                is[i..i + 2].copy_from_slice(&pair);
                cache.consume(used);
                i += 2;
                if i >= stop {
                    break;
                }
            }
        }
        while i < stop {
            // A code of up to 19 bits, then escapes and signs of up to 2 × 14: within one refill.
            cache.refill();
            let (pair, used) = pair(book, cache.bits, linbits)?;
            is[i..i + 2].copy_from_slice(&pair);
            cache.consume(used);
            i += 2;
        }
    }
    if cache.position() > end {
        return Err(DAMAGED);
    }
    // A quad that runs past the end is stuffing.
    let quads = &QUADS[g.count1_table];
    'quads: while cache.position() < end && i + 4 <= 576 {
        // Five quads of up to 10 bits: within one refill.
        cache.refill();
        for _ in 0..5 {
            let (quad, used) = quads[(cache.bits >> 54) as usize];
            cache.consume(u32::from(used));
            if cache.position() > end {
                break 'quads;
            }
            for (is, q) in is[i..i + 4].iter_mut().zip(quad) {
                *is = i32::from(q);
            }
            i += 4;
            if cache.position() == end || i + 4 > 576 {
                break;
            }
        }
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
fn bands(g: &Granule, rate_index: usize) -> impl Iterator<Item = (Band, usize, usize)> {
    let long = &LONG_BANDS[rate_index];
    let short = &SHORT_BANDS[rate_index];
    let (long_bands, first_short) = match (g.short(), g.mixed) {
        (false, _) => (22, 13),
        (true, false) => (0, 0),
        (true, true) => (if rate_index < 3 { 8 } else { 6 }, 3),
    };
    let longs = (0..long_bands).map(|sfb| {
        (
            Band::Long(sfb),
            usize::from(long[sfb]),
            usize::from(long[sfb + 1]),
        )
    });
    let shorts = (first_short..13).flat_map(|sfb| {
        let (start, width) = (
            usize::from(short[sfb]),
            usize::from(short[sfb + 1] - short[sfb]),
        );
        (0..3).map(move |w| {
            (
                Band::Short(sfb, w),
                3 * start + w * width,
                3 * start + (w + 1) * width,
            )
        })
    });
    longs.chain(shorts)
}

fn requantize(
    g: &Granule,
    s: &Scales,
    preflag: bool,
    rate_index: usize,
    is: &[i32; 576],
    coded: usize,
    xr: &mut [f64; 576],
) {
    let pow43 = power43();
    // Gains in quarter powers of two: 2^(q/4).
    let step = if g.scalefac_scale { 4 } else { 2 };
    for (band, start, end) in bands(g, rate_index) {
        if start >= coded {
            break;
        }
        let exponent = match band {
            Band::Long(sfb) => {
                let pre = if preflag && sfb < 22 {
                    i32::from(PRETAB[sfb])
                } else {
                    0
                };
                g.global_gain - 210 - step * (s.long[sfb] + pre)
            }
            Band::Short(sfb, w) => {
                g.global_gain - 210 - 8 * g.subblock_gain[w] - step * s.short[sfb][w]
            }
        };
        const QUARTERS: [f64; 4] = [
            1.0,
            1.189_207_115_002_721,
            std::f64::consts::SQRT_2,
            1.681_792_830_507_429,
        ];
        let gain = QUARTERS[(exponent & 3) as usize]
            * f64::from_bits(((1023 + (exponent >> 2)) as u64) << 52);
        for i in start..end.min(coded) {
            let v = is[i];
            let v_abs = v.unsigned_abs().min(8206);
            let magnitude = match pow43.get(v_abs as usize) {
                Some(&power) => power,
                None => f64::from(v_abs).powf(4.0 / 3.0),
            } * gain;
            xr[i] = if v < 0 { -magnitude } else { magnitude };
        }
    }
    xr[coded..].fill(0.0);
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
    if !intensity_on {
        if ms {
            let [left, right] = xr;
            for (l, r) in left.iter_mut().zip(right.iter_mut()) {
                (*l, *r) = ((*l + *r) * FRAC_1_SQRT_2, (*l - *r) * FRAC_1_SQRT_2);
            }
        }
        return;
    }
    let mut coded = [false; 576];
    {
        let mut all = [(Band::Long(0), 0, 0); 39];
        let mut count = 0;
        for (slot, band) in all.iter_mut().zip(bands(g, h.rate_index)) {
            *slot = band;
            count += 1;
        }
        let all = &all[..count];
        let nonzero = |b: &(Band, usize, usize)| xr[1][b.1..b.2].iter().any(|&v| v != 0.0);
        // A band is intensity coded above the last band of its window, or of the long part, that has a value.
        let mut above = [true; 4]; // the long part, then each window
        let mut is_band = [false; 39];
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
                xr[0][i] = (m + s) * FRAC_1_SQRT_2;
                xr[1][i] = (m - s) * FRAC_1_SQRT_2;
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
    is: &mut [i32; 576],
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
        let coded = huffman(b, g, end, h.rate_index, is)?;
        requantize(g, &s, preflag, h.rate_index, is, coded, &mut xr[ch]);
    }
    if h.channels() == 2 && h.mode == 1 && h.mode_extension != 0 {
        let (left, right) = (&side.granules[gr][0], &side.granules[gr][1]);
        if left.block_type != right.block_type || left.mixed != right.mixed {
            return Err(DAMAGED);
        }
        stereo(h, right, &scales[gr][1], xr);
    }
    Ok(())
}

struct Transforms {
    short: [[f64; 6]; 12],
    windows: [[f64; 36]; 4],
    short_window: [f64; 12],
    /// The fast transforms' tables, in 32-bit float: the windows,
    windows32: [[f32; 36]; 4],
    /// cos(π/72 (2n+1)(2k+1)) by k, then n,
    dct4: [[f32; 20]; 18],
    /// 1 / (2 cos((2k+1)π/2N)) for N = 32, 16, 8, 4, 2, one after another,
    lee: [f32; 62],
    /// and the synthesis window.
    synthesis: [f32; 512],
}

fn transforms() -> &'static Transforms {
    static T: OnceLock<Transforms> = OnceLock::new();
    T.get_or_init(|| {
        let mut t = Transforms {
            short: [[0.0; 6]; 12],
            windows: [[0.0; 36]; 4],
            short_window: [0.0; 12],
            windows32: [[0.0; 36]; 4],
            dct4: [[0.0; 20]; 18],
            lee: [0.0; 62],
            synthesis: SYNTHESIS_WINDOW.map(|v| v as f32),
        };
        for (k, row) in t.dct4.iter_mut().enumerate() {
            for (n, c) in row[..18].iter_mut().enumerate() {
                *c = (PI / 72.0 * (2 * n + 1) as f64 * (2 * k + 1) as f64).cos() as f32;
            }
        }
        let mut at = 0;
        for n in [32, 16, 8, 4, 2] {
            for k in 0..n / 2 {
                t.lee[at + k] = (0.5 / (PI * (2 * k + 1) as f64 / (2 * n) as f64).cos()) as f32;
            }
            at += n / 2;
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
        t.windows32 = t.windows.map(|w| w.map(|v| v as f32));
        t
    })
}

/// A subband's 18 samples of a granule, oldest first.
/// A subband's 18 samples, and two more that pad it to whole vectors.
type Slots = [f32; 20];

/// X_n = Σ x_k cos(π n (2k+1) / 2N) for each of the 18 time slots at once, by B. G. Lee's halving into two DCTs of
/// N/2; `lee` holds its factors for N and then for every half.
#[inline(always)]
fn dct2<const N: usize, const H: usize>(
    x: &mut [Slots; N],
    lee: &[f32],
    half: fn(&mut [Slots; H], &[f32]),
) {
    let mut even: [Slots; H] =
        std::array::from_fn(|k| std::array::from_fn(|t| x[k][t] + x[N - 1 - k][t]));
    let mut odd: [Slots; H] =
        std::array::from_fn(|k| std::array::from_fn(|t| (x[k][t] - x[N - 1 - k][t]) * lee[k]));
    half(&mut even, &lee[H..]);
    half(&mut odd, &lee[H..]);
    for m in 0..H {
        x[2 * m] = even[m];
        for t in 0..20 {
            x[2 * m + 1][t] = odd[m][t] + if m + 1 < H { odd[m + 1][t] } else { 0.0 };
        }
    }
}

fn dct2_4(x: &mut [Slots; 4], lee: &[f32]) {
    // Lee's halving written out: the 2-point DCTs of the sums and of the weighted differences.
    let [x0, x1, x2, x3] = x;
    for (((x0, x1), x2), x3) in x0.iter_mut().zip(x1).zip(x2).zip(x3) {
        let (even0, even1) = (*x0 + *x3, *x1 + *x2);
        let (odd0, odd1) = ((*x0 - *x3) * lee[0], (*x1 - *x2) * lee[1]);
        let last = (odd0 - odd1) * lee[2];
        *x0 = even0 + even1;
        *x1 = odd0 + odd1 + last;
        *x2 = (even0 - even1) * lee[2];
        *x3 = last;
    }
}
fn dct2_8(x: &mut [Slots; 8], lee: &[f32]) {
    dct2(x, lee, dct2_4);
}
fn dct2_16(x: &mut [Slots; 16], lee: &[f32]) {
    dct2(x, lee, dct2_8);
}
fn dct2_32(x: &mut [Slots; 32], lee: &[f32]) {
    dct2(x, lee, dct2_16);
}

/// How many of a granule's subbands are long blocks.
fn long_subbands(g: &Granule, rate_index: usize) -> usize {
    match (g.short(), g.mixed) {
        (false, _) => 32,
        (true, false) => 0,
        (true, true) => {
            usize::from(LONG_BANDS[rate_index][if rate_index < 3 { 8 } else { 6 }]) / 18
        }
    }
}

/// The three short IMDCTs of a subband, windowed and overlapped within its 36 samples.
fn short_imdct(x: &[f64], y: &mut [f64; 36]) {
    let t = transforms();
    for w in 0..3 {
        for i in 0..12 {
            let sum: f64 = (0..6).map(|k| x[3 * k + w] * t.short[i][k]).sum();
            y[6 + 6 * w + i] += sum * t.short_window[i];
        }
    }
}

/// One channel's state from granule to granule: the fast transforms', in 32-bit float, or the reference decode's.
#[derive(Clone)]
struct Channel {
    overlap: [[f32; 18]; 32],
    /// V as a ring: V_n is `v[(at + n) % 1024]`.
    v: [f32; 1024],
    at: usize,
    reference: Option<Box<Reference>>,
}

impl Default for Channel {
    fn default() -> Self {
        Self {
            overlap: [[0.0; 18]; 32],
            v: [0.0; 1024],
            at: 0,
            reference: None,
        }
    }
}

impl Channel {
    /// A granule's 18 × 32 samples from its spectrum.
    fn granule(
        &mut self,
        g: &Granule,
        rate_index: usize,
        xr: &[f64; 576],
        out: &mut [[f32; 32]; 18],
    ) {
        if let Some(reference) = &mut self.reference {
            reference.granule(g, rate_index, xr, out);
            return;
        }
        let mut subbands = [[0.0; 20]; 32];
        self.imdct(g, rate_index, xr, &mut subbands);
        self.synthesize(&mut subbands, out);
    }

    /// The IMDCT, windowing and overlap of one granule; `out` gets 18 samples of each subband.
    fn imdct(&mut self, g: &Granule, rate_index: usize, xr: &[f64; 576], out: &mut [Slots; 32]) {
        let t = transforms();
        let long_subbands = long_subbands(g, rate_index);
        let coded = xr.iter().rposition(|&v| v != 0.0).map_or(0, |n| n / 18 + 1);
        // The 36-point IMDCT is an 18-point DCT-IV, Z, read from its 9th value on with its symmetries; four subbands
        // at a time share the reads of its matrix, whose rows are padded to whole vectors.
        for sb in (0..long_subbands.min(coded)).step_by(4) {
            let x = &xr[18 * sb..][..72];
            let z: &mut [[f32; 20]; 4] = (&mut out[sb..sb + 4])
                .try_into()
                .unwrap_or_else(|_| unreachable!());
            for (k, row) in t.dct4.iter().enumerate() {
                for (s, z) in z.iter_mut().enumerate() {
                    let x = x[18 * s + k] as f32;
                    for (z, &c) in z.iter_mut().zip(row) {
                        *z = fma(x, c, *z);
                    }
                }
            }
        }
        let window = &t.windows32[if g.short() { 0 } else { g.block_type as usize }];
        for (sb, out) in out.iter_mut().enumerate() {
            let mut y = [0.0f32; 36];
            if sb >= coded {
            } else if sb < long_subbands {
                // y_i = Z_(i+9), where Z_(35-n) = -Z_n and Z_(36+n) = -Z_n.
                let z = *out;
                let (head, rest) = y.split_at_mut(9);
                let (middle, tail) = rest.split_at_mut(18);
                for ((y, &z), &w) in head.iter_mut().zip(&z[9..]).zip(&window[..9]) {
                    *y = z * w;
                }
                for ((y, &z), &w) in middle
                    .iter_mut()
                    .zip(z[..18].iter().rev())
                    .zip(&window[9..27])
                {
                    *y = -z * w;
                }
                for ((y, &z), &w) in tail.iter_mut().zip(&z[..9]).zip(&window[27..]) {
                    *y = -z * w;
                }
            } else {
                let mut short = [0.0; 36];
                short_imdct(&xr[18 * sb..18 * sb + 18], &mut short);
                y = short.map(|v| v as f32);
            }
            let sign = if sb % 2 == 1 { -1.0 } else { 1.0 };
            let mut slots = [0.0; 20];
            for (i, (s, overlap)) in slots.iter_mut().zip(&self.overlap[sb]).enumerate() {
                *s = (y[i] + overlap) * if i % 2 == 1 { sign } else { 1.0 };
            }
            self.overlap[sb].copy_from_slice(&y[18..]);
            *out = slots;
        }
    }

    /// A granule's 18 × 32 samples from its 18 samples of each subband.
    fn synthesize(&mut self, subbands: &mut [Slots; 32], out: &mut [[f32; 32]; 18]) {
        let t = transforms();
        dct2_32(subbands, &t.lee);
        let by_slot: [[f32; 32]; 18] =
            std::array::from_fn(|slot| std::array::from_fn(|sb| subbands[sb][slot]));
        for (x, out) in by_slot.iter().zip(out) {
            self.at = (self.at + 1024 - 64) % 1024;
            // V_i = X_(16+i) of the 32-point DCT-II, where X_32 = 0, X_(64-n) = -X_n and X_(64+n) = -X_n.
            let new = &mut self.v[self.at..self.at + 64];
            new[..16].copy_from_slice(&x[16..]);
            new[16] = 0.0;
            for (v, &x) in new[17..48].iter_mut().zip(x[1..].iter().rev()) {
                *v = -x;
            }
            for (v, &x) in new[48..].iter_mut().zip(&x[..16]) {
                *v = -x;
            }
            // U_(64i+j) = V_(128i+j) and U_(64i+32+j) = V_(128i+96+j); out_j = Σ U_(32i+j) D_(32i+j).
            let mut sum = [0.0f32; 32];
            for i in 0..8 {
                let a: &[f32; 32] = self.v[(self.at + 128 * i) % 1024..][..32]
                    .try_into()
                    .unwrap_or(&[0.0; 32]);
                let b: &[f32; 32] = self.v[(self.at + 128 * i + 96) % 1024..][..32]
                    .try_into()
                    .unwrap_or(&[0.0; 32]);
                let d: &[f32; 64] = t.synthesis[64 * i..][..64].try_into().unwrap_or(&[0.0; 64]);
                for j in 0..32 {
                    sum[j] = fma(b[j], d[32 + j], fma(a[j], d[j], sum[j]));
                }
            }
            *out = sum;
        }
    }
}

/// The long IMDCT's and the synthesis matrixing's cosines, which the reference decode alone reads.
struct Formulas {
    long: [[f64; 18]; 36],
    matrix: [[f64; 32]; 64],
}

fn formulas() -> &'static Formulas {
    static F: OnceLock<Formulas> = OnceLock::new();
    F.get_or_init(|| {
        let mut t = Formulas {
            long: [[0.0; 18]; 36],
            matrix: [[0.0; 32]; 64],
        };
        for (i, row) in t.long.iter_mut().enumerate() {
            for (k, c) in row.iter_mut().enumerate() {
                *c = (PI / 72.0 * (2 * i + 1 + 18) as f64 * (2 * k + 1) as f64).cos();
            }
        }
        for (i, row) in t.matrix.iter_mut().enumerate() {
            for (k, c) in row.iter_mut().enumerate() {
                *c = (((16 + i) * (2 * k + 1)) as f64 * PI / 64.0).cos();
            }
        }
        t
    })
}

/// The reference decode's state: every transform by its formula in 64-bit float.
#[derive(Clone)]
struct Reference {
    overlap: [[f64; 18]; 32],
    v: [f64; 1024],
    at: usize,
}

impl Default for Reference {
    fn default() -> Self {
        Self {
            overlap: [[0.0; 18]; 32],
            v: [0.0; 1024],
            at: 0,
        }
    }
}

impl Reference {
    fn granule(
        &mut self,
        g: &Granule,
        rate_index: usize,
        xr: &[f64; 576],
        out: &mut [[f32; 32]; 18],
    ) {
        let (t, f) = (transforms(), formulas());
        let long_subbands = long_subbands(g, rate_index);
        let window = &t.windows[if g.short() { 0 } else { g.block_type as usize }];
        let mut subbands = [[0.0; 18]; 32];
        for sb in 0..32 {
            let x = &xr[18 * sb..18 * sb + 18];
            let mut y = [0.0; 36];
            if sb < long_subbands {
                for (i, yi) in y.iter_mut().enumerate() {
                    let sum: f64 = x.iter().zip(&f.long[i]).map(|(a, c)| a * c).sum();
                    *yi = sum * window[i];
                }
            } else {
                short_imdct(x, &mut y);
            }
            for i in 0..18 {
                subbands[sb][i] = y[i] + self.overlap[sb][i];
                self.overlap[sb][i] = y[18 + i];
                if sb % 2 == 1 && i % 2 == 1 {
                    subbands[sb][i] = -subbands[sb][i];
                }
            }
        }
        for (slot, out) in out.iter_mut().enumerate() {
            self.at = (self.at + 1024 - 64) % 1024;
            for (i, v) in self.v[self.at..self.at + 64].iter_mut().enumerate() {
                *v = subbands
                    .iter()
                    .zip(&f.matrix[i])
                    .map(|(a, c)| a[slot] * c)
                    .sum();
            }
            for (j, out) in out.iter_mut().enumerate() {
                let mut sum = 0.0;
                for i in 0..8 {
                    sum += self.v[(self.at + 128 * i + j) % 1024] * SYNTHESIS_WINDOW[64 * i + j];
                    sum += self.v[(self.at + 128 * i + 96 + j) % 1024]
                        * SYNTHESIS_WINDOW[64 * i + 32 + j];
                }
                *out = sum as f32;
            }
        }
    }
}

/// One stream's decoding state: the bit reservoir, the overlap and the synthesis filter.
#[derive(Default)]
pub struct Decoder {
    reservoir: Vec<u8>,
    channels: [Channel; 2],
    scratch: Scratch,
    /// The last frame decoded did so in part or not at all, and plays as silence where it did not.
    pub damaged: bool,
}

/// A frame's work space, kept so it need not be allocated or cleared.
struct Scratch {
    main: Vec<u8>,
    xr: [[f64; 576]; 2],
    is: [i32; 576],
    pcm: [[[f32; 32]; 18]; 2],
}

impl Default for Scratch {
    fn default() -> Self {
        Self {
            main: Vec::new(),
            xr: [[0.0; 576]; 2],
            is: [0; 576],
            pcm: [[[0.0; 32]; 18]; 2],
        }
    }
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
            channel.reference = Some(Box::default());
        }
        decoder
    }

    pub fn reset(&mut self) {
        *self = if self.channels[0].reference.is_some() {
            Self::reference()
        } else {
            Self::new()
        };
    }

    /// Takes a frame's main data into the reservoir without decoding it, as before the first frame decoded after a
    /// seek.
    pub fn prime(&mut self, frame: &[u8]) {
        if let Some(h) = frame.first_chunk().and_then(|&b| Header::parse(b)) {
            let at = h.static_bytes().min(frame.len());
            self.keep(&frame[at..]);
        }
    }

    fn forget_main_data(&mut self) {
        self.reservoir.clear();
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
        self.damaged = side.is_none();
        let data = &frame[at..];
        let available = self.reservoir.len();
        let begin = side
            .as_ref()
            .map_or(usize::MAX, |side| side.main_data_begin);
        let missing = begin > available;
        let mut main = std::mem::take(&mut self.scratch.main);
        main.clear();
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
        out.reserve(h.samples() * channels);
        let Scratch { xr, is, pcm, .. } = &mut self.scratch;
        for gr in 0..h.granules() {
            b.at = side.granules[..gr]
                .iter()
                .flat_map(|g| &g[..channels])
                .map(|g| g.part2_3_length)
                .sum();
            if missing || spectrum(&h, &side, gr, &mut b, &mut scales, xr, is).is_err() {
                self.damaged |= !missing;
                *xr = [[0.0; 576]; 2];
            }
            for ch in 0..channels {
                let g = &side.granules[gr][ch];
                if g.short() {
                    reorder(g, h.rate_index, &mut xr[ch]);
                }
                alias(g, h.rate_index, &mut xr[ch]);
                self.channels[ch].granule(g, h.rate_index, &xr[ch], &mut pcm[ch]);
            }
            let (left, right) = (pcm[0].as_flattened(), pcm[1].as_flattened());
            if channels == 1 {
                out.extend_from_slice(left);
            } else {
                out.extend(left.iter().zip(right).flat_map(|(&l, &r)| [l, r]));
            }
        }
        self.scratch.main = main;
        Ok(h)
    }
}
