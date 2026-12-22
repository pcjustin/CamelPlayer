// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! CamelPlayer's own decoders, written from public specifications (docs/Plan.md §3.1, Rust codec set). Every format
//! opens through `open` and plays through `Stream`, reading its file through a `Source`.
#![forbid(unsafe_code)]

mod aac;
mod adpcm;
mod alac;
mod dsd;
pub mod dts;
mod flac;
mod input;
pub mod mp3;
mod mp4;
mod pcm;
mod probe;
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
    /// Known to `probe` and `packets` only: the system decodes it.
    Aac,
}

/// What went wrong, with a detail for the log.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Error {
    /// The source could not be read.
    Io,
    /// The source was told to stop.
    Cancelled,
    /// A valid stream of a kind not played.
    Unsupported(&'static CStr),
    /// Damaged data.
    Corrupt(&'static CStr),
    /// A seek past the last frame.
    PastEnd,
}

pub type Result<T> = std::result::Result<T, Error>;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Encoding {
    /// Integer samples, right-aligned to the source's depth.
    Integer,
    /// Lossy: `read_float` gives the samples, full scale ±1.
    Float,
    /// Raw DSD: a frame is a byte per channel, its oldest sample in the top bit.
    Dsd,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StreamInfo {
    /// Frames a second; for DSD the bit rate / 8.
    pub sample_rate: u32,
    pub channels: u32,
    /// The source's depth: 1 for DSD, 0 for a lossy stream.
    pub bits_per_sample: u32,
    pub encoding: Encoding,
    /// The exact length without encoder delay and padding, if the file tells it.
    pub frames: Option<u64>,
    /// WAVE speaker positions of the channels, in their order; 0 for the default of their number.
    pub channel_mask: u32,
    /// FLAC's checksum of the decoded audio.
    pub md5: Option<[u8; 16]>,
}

/// An open file, decoded from its first frame on.
pub trait Stream: Send {
    fn info(&self) -> &StreamInfo;

    /// Fills `out` with interleaved samples and returns the frames written, 0 at the end of the stream only. `out`
    /// holds whole frames.
    fn read(&mut self, out: &mut [i32]) -> Result<usize>;

    /// The same for an `Encoding::Float` stream, which has no integer samples.
    fn read_float(&mut self, _out: &mut [f32]) -> Result<usize> {
        Err(Error::Unsupported(c"no float samples"))
    }

    /// The next read starts exactly at `frame`, with the samples a decode from the start has there.
    fn seek(&mut self, frame: u64) -> Result<()>;

    /// The first frame of each stretch of damaged audio given as silence so far, rising.
    fn damage(&self) -> Vec<u64> {
        Vec::new()
    }
}

/// Opens a file whose format is known.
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
        _ => Err(Error::Unsupported(
            c"the set does not decode this format yet",
        )),
    }
}
