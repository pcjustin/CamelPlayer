// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use crate::mp4::{Packets, Track};
use crate::probe::{sound_config, Refused};
use crate::{Error, Input, Result, Source};

const PACKET_FRAMES: u32 = 1024;
const ADTS_HEADER: usize = 7;
const RATES: [u32; 13] = [
    96_000, 88_200, 64_000, 48_000, 44_100, 32_000, 24_000, 22_050, 16_000, 12_000, 11_025, 8_000,
    7_350,
];
const ENDS_EARLY: Error = Error::Corrupt(c"the file ends early");
const DAMAGED_CONFIG: Error = Error::Corrupt(c"a damaged AAC configuration");

pub struct AacPackets {
    input: Input,
    layout: Layout,
    config: Vec<u8>,
    sample_rate: u32,
    channels: u32,
}

enum Layout {
    Movie { packets: Packets, frames: u64 },
    Adts(Adts),
}

impl AacPackets {
    pub fn open(source: Box<dyn Source>) -> Result<Self> {
        let mut input = Input::new(source);
        let mut head = [0; 8];
        input.read(&mut head)?;
        if head.ends_with(b"ftyp") {
            Self::open_movie(input)
        } else {
            Self::open_adts(input)
        }
    }

    fn open_movie(mut input: Input) -> Result<Self> {
        let track = Track::open(&mut input, b"mp4a")?;
        let config =
            sound_config(&mut input, track.description).map_err(|refused| match refused {
                Refused::Read(error) => error,
                Refused::Unsupported(_) => Error::Unsupported(c"no AAC-LC configuration"),
            })?;
        let (sample_rate, channels) = read_config(&config)?;
        let count = track.packets.count();
        if count == 0 {
            return Err(Error::Unsupported(
                c"a movie without a table of its packets",
            ));
        }
        let last = u64::from(track.packets.frames_of(count - 1)) * u64::from(sample_rate)
            / u64::from(track.time_scale);
        let whole = u64::from(PACKET_FRAMES);
        let cut = if (1..whole).contains(&last) {
            whole - last
        } else {
            0
        };
        Ok(Self {
            input,
            layout: Layout::Movie {
                frames: u64::from(count) * whole - cut,
                packets: track.packets,
            },
            config,
            sample_rate,
            channels,
        })
    }

    fn open_adts(mut input: Input) -> Result<Self> {
        input.seek(0);
        input.skip_id3_tags()?;
        let mut adts = Adts::open(&mut input)?;
        let [_, _, third, fourth] = adts.kind;
        let rate = third >> 2 & 15;
        let channels = (third & 1) << 2 | fourth >> 6;
        let config = vec![2 << 3 | rate >> 1, (rate & 1) << 7 | channels << 3];
        let (sample_rate, channels) = read_config(&config)?;
        adts.reach(&mut input, Adts::MEASURED)?;
        Ok(Self {
            input,
            layout: Layout::Adts(adts),
            config,
            sample_rate,
            channels,
        })
    }

    pub fn config(&self) -> &[u8] {
        &self.config
    }

    pub fn sample_rate(&self) -> u32 {
        self.sample_rate
    }

    pub fn channels(&self) -> u32 {
        self.channels
    }

    pub fn frames(&self) -> Option<u64> {
        match &self.layout {
            Layout::Movie { frames, .. } => Some(*frames),
            Layout::Adts(adts) if adts.ended => {
                Some(adts.packets.len() as u64 * u64::from(PACKET_FRAMES))
            }
            Layout::Adts(_) => None,
        }
    }

    pub fn estimated_frames(&self) -> u64 {
        match (&self.layout, self.frames()) {
            (_, Some(frames)) => frames,
            (Layout::Adts(adts), None) => {
                let measured = adts.next - adts.start;
                let bytes = u128::from(self.input.size() - adts.start);
                let packets = bytes * adts.packets.len() as u128 / u128::from(measured.max(1));
                packets as u64 * u64::from(PACKET_FRAMES)
            }
            (Layout::Movie { frames, .. }, None) => *frames,
        }
    }

    pub fn read(&mut self, packet: u32, out: &mut [u8]) -> Result<usize> {
        let (offset, size) = match &mut self.layout {
            Layout::Movie { packets, .. } if packet >= packets.count() => return Ok(0),
            Layout::Movie { packets, .. } => packets.find(packet),
            Layout::Adts(adts) => {
                adts.reach(&mut self.input, packet as usize)?;
                match adts.packets.get(packet as usize) {
                    Some(&found) => found,
                    None => return Ok(0),
                }
            }
        };
        let out = out
            .get_mut(..size as usize)
            .filter(|out| !out.is_empty())
            .ok_or(Error::Corrupt(c"a damaged AAC packet"))?;
        self.input.seek(offset);
        if self.input.read(out)? < out.len() {
            return Err(ENDS_EARLY);
        }
        Ok(out.len())
    }
}

fn read_config(config: &[u8]) -> Result<(u32, u32)> {
    let mut bits = [0; 8];
    let known = config.len().min(bits.len());
    bits[..known].copy_from_slice(&config[..known]);
    let bits = u64::from_be_bytes(bits);
    let take = |from: u32, count: u32| (bits << from >> (64 - count)) as u32;
    let (rate, after) = match take(5, 4) {
        15 => (take(9, 24), 33),
        index => (*RATES.get(index as usize).ok_or(DAMAGED_CONFIG)?, 9),
    };
    let channels = match take(after, 4) {
        0 => return Err(Error::Unsupported(c"AAC channels told in the stream")),
        channels @ 1..=6 => channels,
        7 => 8,
        _ => return Err(Error::Unsupported(c"AAC of more channels than six")),
    };
    if rate == 0 {
        return Err(DAMAGED_CONFIG);
    }
    if take(after + 4, 1) == 1 {
        return Err(Error::Unsupported(c"AAC packets of 960 frames"));
    }
    Ok((rate, channels))
}

struct Adts {
    kind: [u8; 4],
    start: u64,
    next: u64,
    packets: Vec<(u64, u32)>,
    ended: bool,
}

impl Adts {
    const MEASURED: usize = 64;
    const SEARCHED: usize = 64 * 1024;
    const MOST_LOST: u64 = 1 << 16;

    fn open(input: &mut Input) -> Result<Self> {
        let start = input.position();
        let head = input.peek(ADTS_HEADER)?;
        let kind = *head.first_chunk::<4>().ok_or(ENDS_EARLY)?;
        let found = Self {
            kind,
            start,
            next: start,
            packets: Vec::new(),
            ended: false,
        };
        if found.frame(head).is_none() {
            return Err(Error::Corrupt(c"no ADTS frame at the start"));
        }
        if head.get(6).is_none_or(|last| last & 3 != 0) {
            return Err(Error::Unsupported(c"ADTS frames of several packets"));
        }
        Ok(found)
    }

    fn frame(&self, header: &[u8]) -> Option<(usize, usize)> {
        let header = header.first_chunk::<ADTS_HEADER>()?;
        let same = header[0] == 0xFF
            && header[1] & 0xF6 == 0xF0
            && header[2] & 0xFD == self.kind[2] & 0xFD
            && header[3] & 0xC0 == self.kind[3] & 0xC0;
        let overhead = if header[1] & 1 == 1 {
            ADTS_HEADER
        } else {
            ADTS_HEADER + 2
        };
        let length = usize::from(header[3] & 3) << 11
            | usize::from(header[4]) << 3
            | usize::from(header[5] >> 5);
        (same && length > overhead).then_some((overhead, length))
    }

    fn reach(&mut self, input: &mut Input, packet: usize) -> Result<()> {
        while !self.ended && self.packets.len() <= packet {
            input.seek(self.next);
            let found = self.frame(input.peek(ADTS_HEADER)?);
            let Some((overhead, length)) = found else {
                match self.resync(input)? {
                    Some(at) => {
                        let lost = self.lost(input, at)?;
                        self.packets.extend(std::iter::repeat_n((at, 0), lost));
                        self.next = at;
                    }
                    None => self.ended = true,
                }
                continue;
            };
            if input.size() - self.next < length as u64 {
                self.ended = true;
                continue;
            }
            let bytes = (length - overhead) as u32;
            self.packets.push((self.next + overhead as u64, bytes));
            self.next += length as u64;
        }
        Ok(())
    }

    /// How many packets the bytes from `next` to `at` were, by the length of those before them; none if they are tags.
    fn lost(&self, input: &mut Input, at: u64) -> Result<usize> {
        input.seek(self.next);
        let bytes = input.peek(8)?;
        if [b"ID3".as_slice(), b"TAG", b"APETAGEX"]
            .iter()
            .any(|tag| bytes.starts_with(tag))
        {
            return Ok(0);
        }
        let sizes = self.packets.iter().rev().map(|&(_, size)| u64::from(size));
        let (count, sum) = sizes
            .filter(|&size| size > 0)
            .take(Self::MEASURED)
            .fold((0, 0), |(count, sum), size| {
                (count + 1, sum + size + ADTS_HEADER as u64)
            });
        let lost = ((at - self.next) * count + sum / 2).checked_div(sum);
        Ok(lost.unwrap_or(0).min(Self::MOST_LOST) as usize)
    }

    fn resync(&self, input: &mut Input) -> Result<Option<u64>> {
        let mut from = self.next + 1;
        while from < input.size() {
            input.seek(from);
            let bytes = input.peek(Self::SEARCHED)?;
            let confirmed = (0..bytes.len()).find(|&at| {
                self.frame(&bytes[at..]).is_some_and(|(_, length)| {
                    bytes
                        .get(at + length..)
                        .is_some_and(|next| self.frame(next).is_some())
                })
            });
            if let Some(at) = confirmed {
                return Ok(Some(from + at as u64));
            }
            from += (Self::SEARCHED / 2) as u64;
        }
        Ok(None)
    }
}

#[cfg(test)]
mod tests;
