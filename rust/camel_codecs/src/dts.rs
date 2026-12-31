// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

mod tables;
#[cfg(test)]
mod tests;

use crate::{Error, Result};
use std::array::from_fn;
use std::sync::OnceLock;
use tables::*;

pub const CUT: Error = Error::Corrupt(c"the DTS frame is cut short");
const DAMAGED: Error = Error::Corrupt(c"the DTS frame is damaged");
pub const NO_SYNC: Error = Error::Corrupt(c"no DTS frame starts here");

const SUBBANDS: usize = 32;
const HISTORY: usize = 4;
const BLOCKS: usize = 16;
const HEADER_BYTES: usize = 24;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Packing {
    Big16,
    Little16,
    Big14,
    Little14,
}

const LEFT: u32 = 0x1;
const RIGHT: u32 = 0x2;
const CENTER: u32 = 0x4;
const LFE: u32 = 0x8;
const BACK_LEFT: u32 = 0x10;
const BACK_RIGHT: u32 = 0x20;
const BACK_CENTER: u32 = 0x100;

fn arrangement(amode: u32) -> Option<&'static [u32]> {
    Some(match amode {
        0 => &[CENTER],
        1..=4 => &[LEFT, RIGHT],
        5 => &[CENTER, LEFT, RIGHT],
        6 => &[LEFT, RIGHT, BACK_CENTER],
        7 => &[CENTER, LEFT, RIGHT, BACK_CENTER],
        8 => &[LEFT, RIGHT, BACK_LEFT, BACK_RIGHT],
        9 => &[CENTER, LEFT, RIGHT, BACK_LEFT, BACK_RIGHT],
        _ => return None,
    })
}

pub fn find_sync(bytes: &[u8], start: usize) -> Option<(usize, Packing)> {
    let mut at = start + (start & 1);
    while at + 6 <= bytes.len() {
        if let Some(packing) = packing_of(&bytes[at..]) {
            return Some((at, packing));
        }
        at += 2;
    }
    None
}

fn packing_of(b: &[u8]) -> Option<Packing> {
    match b {
        [0x7f, 0xfe, 0x80, 0x01, ..] => Some(Packing::Big16),
        [0xfe, 0x7f, 0x01, 0x80, ..] => Some(Packing::Little16),
        [0x1f, 0xff, 0xe8, 0x00, 0x07, x, ..] if x & 0xf0 == 0xf0 => Some(Packing::Big14),
        [0xff, 0x1f, 0x00, 0xe8, x, 0x07, ..] if x & 0xf0 == 0xf0 => Some(Packing::Little14),
        _ => None,
    }
}

fn unpacked(container: &[u8], packing: Packing) -> Vec<u8> {
    let words = container.as_chunks::<2>().0.iter();
    match packing {
        Packing::Big16 => container[..container.len() & !1].to_vec(),
        Packing::Little16 => words.flat_map(|w| [w[1], w[0]]).collect(),
        Packing::Big14 | Packing::Little14 => {
            let mut out = Vec::with_capacity(container.len());
            let word = |w: &[u8; 2]| {
                u64::from(if packing == Packing::Big14 {
                    u16::from_be_bytes(*w)
                } else {
                    u16::from_le_bytes(*w)
                }) & 0x3fff
            };
            let (fours, rest) = words.as_slice().as_chunks::<4>();
            for four in fours {
                let bits = four.iter().fold(0, |bits, w| bits << 14 | word(w));
                out.extend_from_slice(&bits.to_be_bytes()[1..]);
            }
            let (mut acc, mut held) = (0u64, 0);
            for w in rest {
                acc = acc << 14 | word(w);
                held += 14;
                while held >= 8 {
                    held -= 8;
                    out.push((acc >> held) as u8);
                }
            }
            out
        }
    }
}

fn container_bytes(size: usize, packing: Packing) -> usize {
    match packing {
        Packing::Big16 | Packing::Little16 => size,
        Packing::Big14 | Packing::Little14 => (size * 8).div_ceil(14) * 2,
    }
}

struct Bits<'a> {
    bytes: &'a [u8],
    at: usize,
}

#[cold]
fn last_word(bytes: &[u8], from: usize) -> [u8; 8] {
    let mut word = [0; 8];
    let left = &bytes[from.min(bytes.len())..];
    word[..left.len()].copy_from_slice(left);
    word
}

impl Bits<'_> {
    fn peek(&self, count: u32) -> u32 {
        let byte = self.at / 8;
        let word = match self.bytes.get(byte..).and_then(<[u8]>::first_chunk) {
            Some(&word) => word,
            None => last_word(self.bytes, byte),
        };
        ((u64::from_be_bytes(word) << (self.at % 8)) >> (64 - count)) as u32
    }

    fn skip(&mut self, count: u32) -> Result<()> {
        self.at += count as usize;
        if self.at > self.bytes.len() * 8 {
            return Err(CUT);
        }
        Ok(())
    }

    fn take(&mut self, count: u32) -> Result<u32> {
        if count == 0 {
            return Ok(0);
        }
        let value = self.peek(count);
        self.skip(count)?;
        Ok(value)
    }

    fn signed(&mut self, count: u32) -> Result<i32> {
        let value = self.take(count)?;
        Ok((value << (32 - count)) as i32 >> (32 - count))
    }

    fn huffman(&mut self, book: &Huffman) -> Result<i32> {
        let (value, length) = book.first[self.peek(FIRST_BITS) as usize];
        if length != 0 {
            self.skip(u32::from(length))?;
            return Ok(i32::from(value));
        }
        let ahead = self.peek(16);
        for &(code, length, value) in &book.long {
            if ahead >> (16 - u32::from(length)) == u32::from(code) {
                self.skip(u32::from(length))?;
                return Ok(i32::from(value));
            }
        }
        Err(DAMAGED)
    }
}

const FIRST_BITS: u32 = 10;

struct Huffman {
    first: Vec<(i16, u8)>,
    long: Vec<(u16, u8, i16)>,
}

impl Huffman {
    fn new(book: Book) -> Self {
        let mut first = vec![(0, 0); 1 << FIRST_BITS];
        let mut long = Vec::new();
        for &(value, length, code) in book {
            if u32::from(length) <= FIRST_BITS {
                let shift = FIRST_BITS - u32::from(length);
                let from = usize::from(code) << shift;
                first[from..from + (1 << shift)].fill((value, length));
            } else {
                long.push((code, length, value));
            }
        }
        Self { first, long }
    }
}

struct Books {
    tmode: Vec<Huffman>,
    abits: Vec<Huffman>,
    scales: Vec<Huffman>,
    audio: Vec<Huffman>,
}

fn books() -> &'static Books {
    static BOOKS: OnceLock<Books> = OnceLock::new();
    BOOKS.get_or_init(|| {
        let all = |books: &[Book]| books.iter().map(|&b| Huffman::new(b)).collect();
        Books {
            tmode: all(&TMODE_BOOKS),
            abits: all(&ABITS_BOOKS),
            scales: all(&SCALES_BOOKS),
            audio: all(&AUDIO_BOOKS),
        }
    })
}

const LEVELS: [u32; 10] = [3, 5, 7, 9, 13, 17, 25, 33, 65, 129];
const BOOK_COUNT: [u32; 10] = [1, 3, 3, 3, 3, 7, 7, 7, 7, 7];
const FIRST_BOOK: [usize; 10] = [0, 1, 4, 7, 10, 13, 20, 27, 34, 41];
const BLOCK_BITS: [u32; 7] = [7, 10, 12, 13, 15, 17, 19];
const ADJUSTMENT: [f64; 4] = [1.0, 1.125, 1.25, 1.4375];

pub struct FrameInfo {
    pub container_bytes: usize,
    pub sample_rate: u32,
}

struct Header {
    packing: Packing,
    size: usize,
    blocks: usize,
    amode: u32,
    sample_rate: u32,
    lossless: bool,
    dynamic_range: bool,
    aspf: bool,
    lfe: u32,
    history: bool,
    perfect: bool,
    crc: bool,
    front_sum: bool,
    surround_sum: bool,
    bits: usize,
}

const SAMPLE_RATES: [u32; 16] = [
    0, 8000, 16000, 32000, 0, 0, 11025, 22050, 44100, 0, 0, 12000, 24000, 48000, 0, 0,
];

fn header(bytes: &[u8]) -> Result<Header> {
    let packing = packing_of(bytes).ok_or(NO_SYNC)?;
    let head = unpacked(&bytes[..bytes.len().min(HEADER_BYTES)], packing);
    let mut b = Bits {
        bytes: &head,
        at: 32,
    };
    let _frame_type = b.take(1)?;
    let _short = b.take(5)?;
    let crc = b.take(1)? == 1;
    let blocks = b.take(7)? as usize + 1;
    let size = b.take(14)? as usize + 1;
    let amode = b.take(6)?;
    let sample_rate = SAMPLE_RATES[b.take(4)? as usize];
    let rate = b.take(5)?;
    b.skip(1)?;
    let dynamic_range = b.take(1)? == 1;
    b.skip(6)?;
    b.skip(1)?;
    let aspf = b.take(1)? == 1;
    let lfe = b.take(2)?;
    let history = b.take(1)? == 1;
    if crc {
        b.skip(16)?;
    }
    let perfect = b.take(1)? == 1;
    b.skip(4 + 2 + 3)?;
    let front_sum = b.take(1)? == 1;
    let surround_sum = b.take(1)? == 1;
    b.skip(4)?;
    if blocks < 6 || size < 96 || sample_rate == 0 || lfe == 3 || arrangement(amode).is_none() {
        return Err(Error::Unsupported(
            c"a DTS frame of this kind is not decoded",
        ));
    }
    Ok(Header {
        packing,
        size,
        blocks,
        amode,
        sample_rate,
        lossless: rate == 0x1f,
        dynamic_range,
        aspf,
        lfe,
        history,
        perfect,
        crc,
        front_sum: front_sum || amode == 3,
        surround_sum,
        bits: b.at,
    })
}

pub fn frame_info(bytes: &[u8]) -> Result<FrameInfo> {
    let h = header(bytes)?;
    Ok(FrameInfo {
        container_bytes: container_bytes(h.size, h.packing),
        sample_rate: h.sample_rate,
    })
}

pub struct Decoded {
    pub samples: Vec<f32>,
    pub channels: u32,
    pub channel_mask: u32,
    pub frames: u32,
    pub sample_rate: u32,
}

#[derive(Clone)]
struct Channel {
    history: [[f64; HISTORY]; SUBBANDS],
    x: [[f64; 32]; BLOCKS],
    newest: usize,
    z: [f64; 64],
}

#[derive(Clone)]
struct State {
    channels: Vec<Channel>,
    lfe: [f64; 8],
}

impl State {
    fn new(channels: usize) -> Self {
        Self {
            channels: vec![
                Channel {
                    history: [[0.0; HISTORY]; SUBBANDS],
                    x: [[0.0; 32]; BLOCKS],
                    newest: 0,
                    z: [0.0; 64],
                };
                channels
            ],
            lfe: [0.0; 8],
        }
    }
}

#[derive(Default)]
pub struct Decoder {
    state: Option<State>,
    subband: Box<[[[f64; 32]; SUBBANDS]; 5]>,
}

struct Coding {
    subframes: usize,
    channels: usize,
    subbands: [usize; 5],
    vq_start: [usize; 5],
    joint: [usize; 5],
    tmode_book: [usize; 5],
    scale_book: [usize; 5],
    abits_book: [usize; 5],
    sel: [[u32; 10]; 5],
    adjust: [[f64; 10]; 5],
}

fn coding(b: &mut Bits, h: &Header) -> Result<Coding> {
    let subframes = b.take(4)? as usize + 1;
    let channels = b.take(3)? as usize + 1;
    if channels > 5 {
        return Err(DAMAGED);
    }
    let mut c = Coding {
        subframes,
        channels,
        subbands: [0; 5],
        vq_start: [0; 5],
        joint: [0; 5],
        tmode_book: [0; 5],
        scale_book: [0; 5],
        abits_book: [0; 5],
        sel: [[0; 10]; 5],
        adjust: [[1.0; 10]; 5],
    };
    for v in &mut c.subbands[..channels] {
        *v = b.take(5)? as usize + 2;
    }
    for v in &mut c.vq_start[..channels] {
        *v = b.take(5)? as usize + 1;
    }
    for v in &mut c.joint[..channels] {
        *v = b.take(3)? as usize;
    }
    for v in &mut c.tmode_book[..channels] {
        *v = b.take(2)? as usize;
    }
    for v in &mut c.scale_book[..channels] {
        *v = b.take(3)? as usize;
    }
    for v in &mut c.abits_book[..channels] {
        *v = b.take(3)? as usize;
    }
    for (n, bits) in [1, 2, 2, 2, 2, 3, 3, 3, 3, 3].into_iter().enumerate() {
        for sel in &mut c.sel[..channels] {
            sel[n] = b.take(bits)?;
        }
    }
    for (n, &count) in BOOK_COUNT.iter().enumerate() {
        for ch in 0..channels {
            if c.sel[ch][n] < count {
                c.adjust[ch][n] = ADJUSTMENT[b.take(2)? as usize];
            }
        }
    }
    if h.crc {
        b.skip(16)?;
    }
    for ch in 0..channels {
        let joined = c.joint[ch];
        if c.subbands[ch] > SUBBANDS
            || c.scale_book[ch] == 7
            || c.abits_book[ch] == 7
            || joined > channels
            || joined == ch + 1
        {
            return Err(DAMAGED);
        }
    }
    Ok(c)
}

fn scale_index(b: &mut Bits, book: usize, sum: &mut i32) -> Result<i32> {
    match book {
        0..=4 => *sum += b.huffman(&books().scales[book])?,
        5 => *sum = b.take(6)? as i32,
        _ => *sum = b.take(7)? as i32,
    }
    Ok(*sum)
}

fn scale_of(book: usize, index: i32) -> Result<f64> {
    let table: &[u32] = if book == 6 { &SCALE_7BIT } else { &SCALE_6BIT };
    usize::try_from(index)
        .ok()
        .and_then(|i| table.get(i))
        .map(|&s| f64::from(s))
        .ok_or(DAMAGED)
}

impl Decoder {
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    pub fn reset(&mut self) {
        self.state = None;
    }

    pub fn decode(&mut self, bytes: &[u8]) -> Result<Decoded> {
        let h = header(bytes)?;
        let container = container_bytes(h.size, h.packing);
        if bytes.len() < container {
            return Err(CUT);
        }
        let frame = unpacked(&bytes[..container], h.packing);
        let mut b = Bits {
            bytes: &frame[..h.size.min(frame.len())],
            at: h.bits,
        };
        let c = coding(&mut b, &h)?;
        let order = arrangement(h.amode).ok_or(DAMAGED)?;
        if order.len() != c.channels {
            return Err(Error::Unsupported(
                c"a DTS frame of this kind is not decoded",
            ));
        }
        let mut state = match &self.state {
            Some(state) if state.channels.len() == c.channels => state.clone(),
            _ => State::new(c.channels),
        };
        if !h.history {
            for channel in &mut state.channels {
                channel.history = [[0.0; HISTORY]; SUBBANDS];
            }
        }
        let mut pcm: Vec<Vec<f64>> = vec![Vec::with_capacity(h.blocks * 32); c.channels];
        let mut lfe = Vec::new();
        for _ in 0..c.subframes {
            subframe(
                &mut b,
                &h,
                &c,
                &mut state,
                &mut self.subband,
                &mut pcm,
                &mut lfe,
            )?;
        }
        let frames = pcm[0].len();
        if frames != h.blocks * 32 {
            return Err(DAMAGED);
        }
        let mut planes: Vec<(u32, &[f64])> = order
            .iter()
            .copied()
            .zip(pcm.iter().map(Vec::as_slice))
            .collect();
        if h.lfe != 0 {
            planes.push((LFE, &lfe));
        }
        planes.sort_by_key(|&(speaker, _)| speaker);
        let mut samples = Vec::with_capacity(frames * planes.len());
        for i in 0..frames {
            samples.extend(
                planes
                    .iter()
                    .map(|(_, plane)| (plane[i] * OUTPUT_SCALE) as f32),
            );
        }
        self.state = Some(state);
        Ok(Decoded {
            samples,
            channels: planes.len() as u32,
            channel_mask: planes.iter().map(|&(speaker, _)| speaker).sum(),
            frames: frames as u32,
            sample_rate: h.sample_rate,
        })
    }
}

const QMF_GAIN: f64 = 128.0 * std::f64::consts::SQRT_2;

const OUTPUT_SCALE: f64 = 1.0 / 8_388_608.0;

fn subframe(
    b: &mut Bits,
    h: &Header,
    c: &Coding,
    state: &mut State,
    subband: &mut [[[f64; 32]; SUBBANDS]; 5],
    pcm: &mut [Vec<f64>],
    lfe_out: &mut Vec<f64>,
) -> Result<()> {
    let books = books();
    let subsubframes = b.take(2)? as usize + 1;
    if b.take(3)? != 0 {
        return Err(Error::Unsupported(
            c"a DTS termination frame is not decoded",
        ));
    }
    let n_ch = c.channels;
    let mut pmode = [[false; SUBBANDS]; 5];
    let mut coeffs = [[[0.0f64; HISTORY]; SUBBANDS]; 5];
    for (ch, modes) in pmode.iter_mut().enumerate().take(n_ch) {
        for mode in &mut modes[..c.subbands[ch]] {
            *mode = b.take(1)? == 1;
        }
    }
    for ch in 0..n_ch {
        for n in 0..c.subbands[ch] {
            if pmode[ch][n] {
                let vector = ADPCM_VQ[b.take(12)? as usize];
                coeffs[ch][n] = vector.map(|v| f64::from(v) / 8192.0);
            }
        }
    }
    let mut abits = [[0usize; SUBBANDS]; 5];
    for (ch, bits) in abits.iter_mut().enumerate().take(n_ch) {
        for a in &mut bits[..c.vq_start[ch].min(SUBBANDS)] {
            *a = match c.abits_book[ch] {
                book @ 0..=4 => b.huffman(&books.abits[book])? as usize,
                5 => b.take(4)? as usize,
                _ => b.take(5)? as usize,
            };
            if *a > 26 {
                return Err(DAMAGED);
            }
        }
    }
    let mut tmode = [[0usize; SUBBANDS]; 5];
    if subsubframes > 1 {
        for ch in 0..n_ch {
            for n in 0..c.vq_start[ch].min(SUBBANDS) {
                if abits[ch][n] > 0 {
                    tmode[ch][n] = b.huffman(&books.tmode[c.tmode_book[ch]])? as usize;
                }
            }
        }
    }
    let mut scales = [[[0.0f64; 2]; SUBBANDS]; 5];
    for ch in 0..n_ch {
        let book = c.scale_book[ch];
        let mut sum = 0;
        for n in 0..c.vq_start[ch].min(SUBBANDS) {
            if abits[ch][n] > 0 {
                scales[ch][n][0] = scale_of(book, scale_index(b, book, &mut sum)?)?;
                if tmode[ch][n] > 0 {
                    scales[ch][n][1] = scale_of(book, scale_index(b, book, &mut sum)?)?;
                }
            }
        }
        for scale in scales[ch]
            .iter_mut()
            .take(c.subbands[ch])
            .skip(c.vq_start[ch])
        {
            scale[0] = scale_of(book, scale_index(b, book, &mut sum)?)?;
        }
    }
    let mut joint_book = [0usize; 5];
    for (book, &joint) in joint_book.iter_mut().zip(&c.joint).take(n_ch) {
        if joint > 0 {
            *book = b.take(3)? as usize;
            if *book == 7 {
                return Err(DAMAGED);
            }
        }
    }
    let mut joint_scales = [[0.0f64; SUBBANDS]; 5];
    for ch in 0..n_ch {
        if c.joint[ch] > 0 {
            let source = c.joint[ch] - 1;
            let book = joint_book[ch];
            for scale in joint_scales[ch]
                .iter_mut()
                .take(c.subbands[source])
                .skip(c.subbands[ch])
            {
                let mut sum = 0;
                let index = scale_index(b, book, &mut sum)? + 64;
                *scale = usize::try_from(index)
                    .ok()
                    .and_then(|i| JOINT_SCALE.get(i))
                    .map(|&s| f64::from(s))
                    .ok_or(DAMAGED)?;
            }
        }
    }
    if h.dynamic_range {
        b.skip(8)?;
    }
    if h.crc {
        b.skip(16)?;
    }

    let samples = subsubframes * 8;
    for ch in 0..n_ch {
        let written = c.vq_start[ch].min(SUBBANDS).max(c.subbands[ch]);
        for band in &mut subband[ch][written..] {
            band[..samples].fill(0.0);
        }
        for n in c.vq_start[ch]..c.subbands[ch] {
            let vector = &HIGH_FREQUENCY_VQ[b.take(10)? as usize];
            let scale = scales[ch][n][0] / 16.0;
            for m in 0..samples {
                subband[ch][n][m] = f64::from(vector[m]) * scale;
            }
        }
    }
    if h.lfe > 0 {
        let count = 2 * h.lfe as usize * subsubframes;
        let mut decimated = [0i32; 16];
        for value in &mut decimated[..count] {
            *value = b.signed(8)?;
        }
        let index = b.take(8)? as usize;
        let scale = f64::from(*SCALE_7BIT.get(index).ok_or(DAMAGED)?) * 0.035;
        let (factor, fir) = if h.lfe == 1 {
            (128, &LFE_128)
        } else {
            (64, &LFE_64)
        };
        for &value in &decimated[..count] {
            state.lfe.copy_within(0..7, 1);
            state.lfe[0] = f64::from(value) * scale;
            let mut sums = [-0.0; 128];
            let sums = &mut sums[..factor];
            for (held, taps) in state.lfe.iter().zip(fir.chunks_exact(factor)) {
                for (sum, tap) in sums.iter_mut().zip(taps) {
                    *sum += held * tap;
                }
            }
            lfe_out.extend_from_slice(sums);
        }
    }

    let step: &[u32; 27] = if h.lossless {
        &STEP_LOSSLESS
    } else {
        &STEP_LOSSY
    };
    for s in 0..subsubframes {
        for ch in 0..n_ch {
            for n in 0..c.vq_start[ch].min(SUBBANDS) {
                let a = abits[ch][n];
                let mut audio = [0i32; 8];
                let mut adjust = 1.0;
                if a > 0 {
                    let group = a - 1;
                    let sel = if group < 10 {
                        c.sel[ch][group]
                    } else {
                        u32::MAX
                    };
                    if group < 10 && sel < BOOK_COUNT[group] {
                        let book = &books.audio[FIRST_BOOK[group] + sel as usize];
                        for v in &mut audio {
                            *v = b.huffman(book)?;
                        }
                        adjust = c.adjust[ch][group];
                    } else if group < 7 {
                        if sel != BOOK_COUNT[group] {
                            return Err(DAMAGED);
                        }
                        let levels = LEVELS[group];
                        for block in audio.as_chunks_mut::<4>().0 {
                            let mut code = b.take(BLOCK_BITS[group])?;
                            for v in block {
                                *v = (code % levels) as i32 - (levels / 2) as i32;
                                code /= levels;
                            }
                            if code != 0 {
                                return Err(DAMAGED);
                            }
                        }
                    } else {
                        if group < 10 && sel != BOOK_COUNT[group] {
                            return Err(DAMAGED);
                        }
                        for v in &mut audio {
                            *v = b.signed(a as u32 - 3)?;
                        }
                    }
                }
                let step = f64::from(step[a]) / 4_194_304.0 * adjust;
                let transient = if tmode[ch][n] == 0 {
                    subsubframes
                } else {
                    tmode[ch][n]
                };
                let scale = step * scales[ch][n][usize::from(s >= transient)];
                let out = &mut subband[ch][n][s * 8..s * 8 + 8];
                for (o, &v) in out.iter_mut().zip(&audio) {
                    *o = f64::from(v) * scale;
                }
                if pmode[ch][n] {
                    let history = &state.channels[ch].history[n];
                    let k = &coeffs[ch][n];
                    for m in 0..8 {
                        let i = s * 8 + m;
                        let mut predicted = 0.0;
                        for (j, &kj) in k.iter().enumerate() {
                            predicted += kj
                                * if i > j {
                                    subband[ch][n][i - j - 1]
                                } else {
                                    history[HISTORY - 1 - (j - i)]
                                };
                        }
                        subband[ch][n][i] += predicted;
                    }
                }
            }
        }
        if (s == subsubframes - 1 || h.aspf) && b.take(16)? != 0xffff {
            return Err(DAMAGED);
        }
    }

    for (channel, bands) in state.channels.iter_mut().zip(subband.iter()).take(n_ch) {
        for (history, band) in channel.history.iter_mut().zip(bands) {
            history.copy_from_slice(&band[samples - HISTORY..samples]);
        }
    }
    let mut active = c.subbands;
    for ch in 0..n_ch {
        if c.joint[ch] > 0 {
            let source = c.joint[ch] - 1;
            for n in c.subbands[ch]..c.subbands[source] {
                let (scale, from) = (joint_scales[ch][n], subband[source][n]);
                for (to, &x) in subband[ch][n][..samples].iter_mut().zip(&from) {
                    *to = scale * x;
                }
            }
            active[ch] = active[ch].max(c.subbands[source]);
        }
    }
    if h.front_sum {
        let (l, r) = front_pair(h.amode);
        sum_difference(subband, &mut active, l, r, samples);
    }
    if h.surround_sum && n_ch >= 4 {
        sum_difference(subband, &mut active, n_ch - 2, n_ch - 1, samples);
    }
    let prototype = if h.perfect { &QMF_PERFECT } else { &QMF_LOSSY };
    for ch in 0..n_ch {
        let channel = &mut state.channels[ch];
        for m in 0..samples {
            let mut input = [0.0f64; SUBBANDS];
            for (x, band) in input.iter_mut().zip(&subband[ch]).take(active[ch]) {
                *x = band[m];
            }
            synthesize(channel, &input, prototype, &mut pcm[ch]);
        }
    }
    Ok(())
}

fn sum_difference(
    subband: &mut [[[f64; 32]; SUBBANDS]; 5],
    active: &mut [usize; 5],
    a: usize,
    b: usize,
    samples: usize,
) {
    if let Ok([first, second]) = subband.get_disjoint_mut([a, b]) {
        for (xs, ys) in first.iter_mut().zip(second.iter_mut()) {
            for (x, y) in xs[..samples].iter_mut().zip(&mut ys[..samples]) {
                (*x, *y) = (*x + *y, *x - *y);
            }
        }
    }
    let wider = active[a].max(active[b]);
    (active[a], active[b]) = (wider, wider);
}

fn front_pair(amode: u32) -> (usize, usize) {
    match amode {
        5 | 7 | 9 => (1, 2),
        _ => (0, 1),
    }
}

struct Modulation {
    pairs: [[f64; 16]; 16],
    singles: [[f64; 16]; 16],
    sums: [f64; 16],
    differences: [f64; 16],
}

fn modulation() -> &'static Modulation {
    static TABLE: OnceLock<Modulation> = OnceLock::new();
    TABLE.get_or_init(|| {
        use std::f64::consts::PI;
        let odd = |n: usize| f64::from((2 * n + 1) as u32);
        let quarter = |k: usize| odd(k) * PI / 128.0;
        Modulation {
            pairs: from_fn(|i| from_fn(|k| (odd(i) * odd(k) * PI / 64.0).cos())),
            singles: from_fn(|i| from_fn(|k| (f64::from(i as u32) * odd(k) * PI / 32.0).cos())),
            sums: from_fn(|k| 0.25 / (2.0 * quarter(k).cos())),
            differences: from_fn(|k| -0.25 / (2.0 * quarter(k).sin())),
        }
    })
}

fn synthesize(
    channel: &mut Channel,
    input: &[f64; SUBBANDS],
    prototype: &[f64; 512],
    out: &mut Vec<f64>,
) {
    let table = modulation();
    let (mut a, mut b) = ([0.0; 16], [0.0; 16]);
    for i in 0..16 {
        let pair = input[2 * i] + input[2 * i + 1];
        let single = if i > 0 {
            input[2 * i] + input[2 * i - 1]
        } else {
            input[0]
        };
        for k in 0..16 {
            a[k] += pair * table.pairs[i][k];
            b[k] += single * table.singles[i][k];
        }
    }
    channel.newest = (channel.newest + BLOCKS - 1) % BLOCKS;
    let new = &mut channel.x[channel.newest];
    for k in 0..16 {
        new[k] = table.sums[k] * (a[k] + b[k]);
        new[31 - k] = table.differences[k] * (a[k] - b[k]);
    }
    let (rising, falling) = channel.z.split_at_mut(32);
    for (pair, taps) in prototype.as_chunks::<64>().0.iter().enumerate() {
        let x = &channel.x[(channel.newest + 2 * pair) % BLOCKS];
        let mut back = *x;
        back.reverse();
        for i in 0..32 {
            rising[i] += taps[i] * (x[i] - back[i]);
            falling[i] += taps[32 + i] * (-x[i] - back[i]);
        }
    }
    out.extend(rising.iter().map(|v| v * QMF_GAIN));
    rising.copy_from_slice(falling);
    falling.fill(0.0);
}
