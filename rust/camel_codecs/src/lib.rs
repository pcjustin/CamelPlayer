// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#![forbid(unsafe_code)]

mod aac;
mod adpcm;
mod alac;
mod ape;
mod bits;
mod dsd;
pub mod dts;
mod flac;
pub mod headers;
mod input;
pub mod mp3;
mod mp4;
mod pcm;
mod probe;
pub mod tags;
mod trim;

use std::ffi::CStr;

pub use aac::AacPackets;
pub use input::{Input, Source};
pub use pcm::Impulse;
pub use probe::{probe, Refused};
pub use trim::Trimmed;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Format {
    Flac,
    Alac,
    Wav,
    Aiff,
    Mp3,
    Dsd,
    Dts,
    Adpcm,
    Aac,
    Ape,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Error {
    Io,
    Cancelled,
    Unsupported(&'static CStr),
    Corrupt(&'static CStr),
    PastEnd,
}

pub type Result<T> = std::result::Result<T, Error>;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Encoding {
    Integer,
    Float,
    Dsd,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StreamInfo {
    pub sample_rate: u32,
    pub channels: u32,
    pub bits_per_sample: u32,
    pub encoding: Encoding,
    pub frames: Option<u64>,
    pub channel_mask: u32,
    pub md5: Option<[u8; 16]>,
}

pub trait Stream: Send {
    fn info(&self) -> &StreamInfo;

    fn estimated_frames(&self) -> u64 {
        0
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize>;

    fn read_float(&mut self, _out: &mut [f32]) -> Result<usize> {
        Err(Error::Unsupported(c"no float samples"))
    }

    fn seek(&mut self, frame: u64) -> Result<()>;

    fn damage(&self) -> Vec<u64> {
        Vec::new()
    }
}

pub fn open(source: Box<dyn Source>, format: Format) -> Result<Box<dyn Stream>> {
    match format {
        Format::Alac => alac::open(source),
        Format::Flac => Ok(Box::new(flac::Flac::open(source)?)),
        Format::Wav => Ok(Box::new(pcm::Pcm::wave(source)?)),
        Format::Dts => Ok(Box::new(pcm::Pcm::dts_words(source)?)),
        Format::Aiff => pcm::open_aiff(source),
        Format::Adpcm => Ok(Box::new(adpcm::Adpcm::wave(source)?)),
        Format::Dsd => Ok(Box::new(dsd::Dsd::open(source)?)),
        Format::Mp3 => mp3::open(source),
        Format::Ape => Ok(Box::new(ape::Ape::open(source)?)),
        Format::Aac => aac::open(source),
    }
}
