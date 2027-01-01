// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

mod bands;
mod books;
mod decoder;
mod extension;
mod extension_tables;
mod filterbank;
mod highs;
mod qmf;
mod stereo;
mod stream;
mod tables;

use crate::bits::Bits;
use crate::mp4::{Packets, Track};
use crate::probe::{sound_config, Refused};
use crate::{Error, Input, Result, Source};

pub use stream::open;

const PACKET_FRAMES: u32 = 1024;
const ADTS_HEADER: usize = 7;
const RATES: [u32; 13] = [
    96_000, 88_200, 64_000, 48_000, 44_100, 32_000, 24_000, 22_050, 16_000, 12_000, 11_025, 8_000,
    7_350,
];
const MOST_CHANNELS: usize = 8;
const ADTS_LOW_COMPLEXITY: u8 = 1;
const HIGHS_TOLD_AFTER: u32 = 0x2B7;
const HIGHS_KIND: u32 = 5;
const HIGHS_TOLD_AFTER_BITS: usize = 11 + 5 + 1 + 4;
const PROGRAM: u32 = 5;
const LARGEST_PROGRAM: usize = 64;
const COUPLED: Error = Error::Unsupported(c"AAC with coupled channels");
const TOO_MANY_CHANNELS: Error = Error::Unsupported(c"AAC of more channels than eight");
const ENDS_EARLY: Error = Error::Corrupt(c"the file ends early");
const DAMAGED_CONFIG: Error = Error::Corrupt(c"a damaged AAC configuration");

pub struct AacPackets {
    input: Input,
    layout: Layout,
    config: Vec<u8>,
    told: Config,
    doubled: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Highs {
    Untold,
    Told,
    ToldWithStereo,
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct Config {
    sample_rate: u32,
    speakers: Speakers,
    highs: Highs,
    highs_at_the_cores_rate: bool,
}

pub const SINGLE: u32 = 0;
pub const PAIR: u32 = 1;
pub const BASS: u32 = 3;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct NamedElement {
    pub kind: u32,
    pub tag: u32,
    pub first_channel: usize,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Speakers {
    pub places: Vec<usize>,
    pub mask: u32,
    pub named: Vec<NamedElement>,
}

impl Speakers {
    fn usual(configuration: u32) -> Option<Self> {
        let (places, mask): (&[usize], u32) = match configuration {
            1 => (&[0], 0),
            2 => (&[0, 1], 0),
            3 => (&[2, 0, 1], 0x7),
            4 => (&[2, 0, 1, 3], 0x107),
            5 => (&[2, 0, 1, 3, 4], 0x37),
            6 => (&[2, 0, 1, 4, 5, 3], 0x3F),
            7 => (&[2, 6, 7, 0, 1, 4, 5, 3], 0xFF),
            11 => (&[2, 0, 1, 4, 5, 6, 3], 0x13F),
            12 => (&[2, 0, 1, 6, 7, 4, 5, 3], 0x63F),
            14 => (&[2, 0, 1, 4, 5, 3, 6, 7], 0x503F),
            _ => return None,
        };
        Some(Self {
            places: places.to_vec(),
            mask,
            named: Vec::new(),
        })
    }

    fn told_in_the_stream(b: &mut Bits) -> Result<Self> {
        const FRONT_PAIRS: [&[[u32; 2]]; 3] = [&[], &[[0x1, 0x2]], &[[0x40, 0x80], [0x1, 0x2]]];
        const SIDE_PAIRS: &[[u32; 2]] = &[[0x200, 0x400]];
        const BACK_PAIRS: &[[u32; 2]] = &[[0x10, 0x20]];
        b.take(4 + 2 + 4);
        let counts = [b.take(4), b.take(4), b.take(4)];
        let bass = b.take(2);
        let data = b.take(3);
        let coupled = b.take(4);
        for mixdown in [4, 4, 3] {
            if b.take(1) == 1 {
                b.take(mixdown);
            }
        }
        if coupled > 0 {
            return Err(COUPLED);
        }
        let groups = counts.map(|count| {
            (0..count)
                .map(|_| (b.take(1) == 1, b.take(4)))
                .collect::<Vec<_>>()
        });
        let front_pairs = groups[0].iter().filter(|(pair, _)| *pair).count();
        let speakers: [(&[u32], &[[u32; 2]]); 3] = [
            (&[0x4], FRONT_PAIRS.get(front_pairs).copied().unwrap_or(&[])),
            (&[], SIDE_PAIRS),
            (&[0x100], BACK_PAIRS),
        ];
        let mut named = Vec::new();
        let mut heard_from = Vec::new();
        for (group, (singles, pairs)) in groups.iter().zip(speakers) {
            let (mut singles, mut pairs) = (singles.iter(), pairs.iter());
            for &(pair, tag) in group {
                named.push(NamedElement {
                    kind: if pair { PAIR } else { SINGLE },
                    tag,
                    first_channel: heard_from.len(),
                });
                if pair {
                    let [left, right] = pairs.next().copied().unwrap_or_default();
                    heard_from.extend([left, right]);
                } else {
                    heard_from.push(singles.next().copied().unwrap_or_default());
                }
            }
        }
        for nth in 0..bass {
            named.push(NamedElement {
                kind: BASS,
                tag: b.take(4),
                first_channel: heard_from.len(),
            });
            heard_from.push(if nth == 0 { 0x8 } else { 0 });
        }
        b.take(4 * data);
        b.at = b.at.next_multiple_of(8);
        b.at += 8 * (1 + b.peek(8) as usize);
        let channels = heard_from.len();
        if channels == 0 {
            return Err(DAMAGED_CONFIG);
        }
        if channels > MOST_CHANNELS {
            return Err(TOO_MANY_CHANNELS);
        }
        let mask = heard_from.iter().fold(0, |mask, speaker| mask | speaker);
        let known =
            channels > 2 && !heard_from.contains(&0) && mask.count_ones() == channels as u32;
        let place = |at: usize| match known {
            true => (mask & (heard_from[at] - 1)).count_ones() as usize,
            false => at,
        };
        Ok(Self {
            places: (0..channels).map(place).collect(),
            mask: if known { mask } else { 0 },
            named,
        })
    }

    pub fn channels(&self) -> u32 {
        self.places.len() as u32
    }
}

enum Layout {
    Movie { packets: Packets, time_scale: u32 },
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
        let told = read_config(&config)?;
        if track.packets.count() == 0 {
            return Err(Error::Unsupported(
                c"a movie without a table of its packets",
            ));
        }
        Ok(Self {
            input,
            layout: Layout::Movie {
                packets: track.packets,
                time_scale: track.time_scale,
            },
            config,
            told,
            doubled: false,
        })
    }

    fn open_adts(mut input: Input) -> Result<Self> {
        input.seek(0);
        input.skip_id3_tags()?;
        let mut adts = Adts::open(&mut input)?;
        let [_, _, third, fourth] = adts.kind;
        if third >> 6 != ADTS_LOW_COMPLEXITY {
            return Err(Error::Unsupported(c"AAC Main, SSR or LTP"));
        }
        let rate = third >> 2 & 15;
        let channels = (third & 1) << 2 | fourth >> 6;
        let config = vec![2 << 3 | rate >> 1, (rate & 1) << 7 | channels << 3];
        let told = match channels {
            0 => Config {
                sample_rate: *RATES.get(usize::from(rate)).ok_or(DAMAGED_CONFIG)?,
                speakers: adts.speakers_told_first(&mut input)?,
                highs: Highs::Untold,
                highs_at_the_cores_rate: false,
            },
            _ => read_config(&config)?,
        };
        adts.reach(&mut input, Adts::MEASURED)?;
        Ok(Self {
            input,
            layout: Layout::Adts(adts),
            config,
            told,
            doubled: false,
        })
    }

    pub fn config(&self) -> &[u8] {
        &self.config
    }

    pub fn sample_rate(&self) -> u32 {
        self.told.sample_rate << u32::from(self.doubled)
    }

    pub fn channels(&self) -> u32 {
        self.told.speakers.channels()
    }

    pub fn speakers(&self) -> &Speakers {
        &self.told.speakers
    }

    pub fn highs_at_the_cores_rate(&self) -> bool {
        self.told.highs_at_the_cores_rate
    }

    fn packet_frames(&self) -> u64 {
        u64::from(PACKET_FRAMES) << u32::from(self.doubled)
    }

    pub fn frames(&self) -> Option<u64> {
        let whole = self.packet_frames();
        match &self.layout {
            Layout::Movie {
                packets,
                time_scale,
            } => {
                let count = packets.count();
                let last = u64::from(packets.frames_of(count - 1)) * u64::from(self.sample_rate())
                    / u64::from(*time_scale);
                let cut = if (1..whole).contains(&last) {
                    whole - last
                } else {
                    0
                };
                Some(u64::from(count) * whole - cut)
            }
            Layout::Adts(adts) if adts.ended => Some(adts.packets.len() as u64 * whole),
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
                packets as u64 * self.packet_frames()
            }
            (Layout::Movie { .. }, None) => 0,
        }
    }

    pub fn read(&mut self, packet: u32, out: &mut [u8]) -> Result<usize> {
        let (offset, size) = match &mut self.layout {
            Layout::Movie { packets, .. } if packet >= packets.count() => return Ok(0),
            Layout::Movie { packets, .. } => packets.find(packet),
            Layout::Adts(adts) => {
                adts.reach(&mut self.input, packet as usize)?;
                match adts.packets.get(packet as usize) {
                    Some(found) => (found.at, found.size),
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

    pub fn place_in_its_frame(&self, packet: u32) -> PlaceInFrame {
        match &self.layout {
            Layout::Adts(adts) => adts
                .packets
                .get(packet as usize)
                .map_or(PlaceInFrame::ALONE, |found| found.place),
            Layout::Movie { .. } => PlaceInFrame::ALONE,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PlaceInFrame {
    pub packets_before: u32,
    pub checked: bool,
}

impl PlaceInFrame {
    const ALONE: Self = Self {
        packets_before: 0,
        checked: false,
    };
}

#[derive(Clone, Copy)]
struct AdtsPacket {
    at: u64,
    size: u32,
    place: PlaceInFrame,
}

fn read_config(config: &[u8]) -> Result<Config> {
    let mut b = Bits {
        bytes: config,
        at: 0,
    };
    let read_rate = |b: &mut Bits| match b.take(4) {
        15 => Ok(b.take(24)),
        index => RATES.get(index as usize).copied().ok_or(DAMAGED_CONFIG),
    };
    let mut highs = match b.take(5) {
        5 => Highs::Told,
        29 => Highs::ToldWithStereo,
        _ => Highs::Untold,
    };
    let sample_rate = read_rate(&mut b)?;
    let configuration = b.take(4);
    if sample_rate == 0 {
        return Err(DAMAGED_CONFIG);
    }
    let mut highs_at_the_cores_rate = false;
    if highs != Highs::Untold {
        let highs_rate = read_rate(&mut b)?;
        highs_at_the_cores_rate = highs_rate == sample_rate;
        if !highs_at_the_cores_rate && highs_rate != sample_rate.saturating_mul(2) {
            return Err(Error::Unsupported(
                c"HE-AAC at neither its core's rate nor twice it",
            ));
        }
        if b.take(5) != 2 {
            return Err(Error::Unsupported(c"HE-AAC over another core than AAC-LC"));
        }
    }
    if b.take(1) == 1 {
        return Err(Error::Unsupported(c"AAC packets of 960 frames"));
    }
    if b.take(1) == 1 {
        b.take(14);
    }
    b.take(1);
    let speakers = match configuration {
        0 => Speakers::told_in_the_stream(&mut b)?,
        13 => return Err(TOO_MANY_CHANNELS),
        usual => Speakers::usual(usual).ok_or(DAMAGED_CONFIG)?,
    };
    let told_after = highs == Highs::Untold
        && b.at + HIGHS_TOLD_AFTER_BITS <= 8 * config.len()
        && b.take(11) == HIGHS_TOLD_AFTER
        && b.take(5) == HIGHS_KIND
        && b.take(1) == 1;
    if told_after && read_rate(&mut b)? == sample_rate {
        highs = Highs::Told;
        highs_at_the_cores_rate = true;
    }
    Ok(Config {
        sample_rate,
        speakers,
        highs,
        highs_at_the_cores_rate,
    })
}

struct Adts {
    kind: [u8; 4],
    start: u64,
    next: u64,
    packets: Vec<AdtsPacket>,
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
        Ok(found)
    }

    fn speakers_told_first(&mut self, input: &mut Input) -> Result<Speakers> {
        self.reach(input, 0)?;
        let first = self.packets.first().ok_or(ENDS_EARLY)?;
        let mut program = vec![0; LARGEST_PROGRAM.min(first.size as usize)];
        input.seek(first.at);
        input.read(&mut program)?;
        let mut b = Bits {
            bytes: &program,
            at: 0,
        };
        if b.take(3) != PROGRAM {
            return Err(Error::Unsupported(
                c"AAC that tells its channels after its first packet",
            ));
        }
        Speakers::told_in_the_stream(&mut b)
    }

    fn frame(&self, header: &[u8]) -> Option<(usize, usize, u32)> {
        let header = header.first_chunk::<ADTS_HEADER>()?;
        let same = header[0] == 0xFF
            && header[1] & 0xF6 == 0xF0
            && header[2] & 0xFD == self.kind[2] & 0xFD
            && header[3] & 0xC0 == self.kind[3] & 0xC0;
        let more_packets = u32::from(header[6] & 3);
        let overhead = if header[1] & 1 == 1 {
            ADTS_HEADER
        } else {
            ADTS_HEADER + 2 + 2 * more_packets as usize
        };
        let length = usize::from(header[3] & 3) << 11
            | usize::from(header[4]) << 3
            | usize::from(header[5] >> 5);
        (same && length > overhead).then_some((overhead, length, more_packets))
    }

    fn reach(&mut self, input: &mut Input, packet: usize) -> Result<()> {
        while !self.ended && self.packets.len() <= packet {
            input.seek(self.next);
            let found = self.frame(input.peek(ADTS_HEADER)?);
            let Some((overhead, length, more_packets)) = found else {
                match self.resync(input)? {
                    Some(at) => {
                        let lost = self.lost(input, at)?;
                        let nothing = AdtsPacket {
                            at,
                            size: 0,
                            place: PlaceInFrame::ALONE,
                        };
                        self.packets.extend(std::iter::repeat_n(nothing, lost));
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
            let checked = more_packets > 0 && overhead > ADTS_HEADER;
            self.packets
                .extend((0..=more_packets).map(|packets_before| AdtsPacket {
                    at: self.next + overhead as u64,
                    size: (length - overhead) as u32,
                    place: PlaceInFrame {
                        packets_before,
                        checked,
                    },
                }));
            self.next += length as u64;
        }
        Ok(())
    }

    fn lost(&self, input: &mut Input, at: u64) -> Result<usize> {
        input.seek(self.next);
        let bytes = input.peek(8)?;
        if [b"ID3".as_slice(), b"TAG", b"APETAGEX"]
            .iter()
            .any(|tag| bytes.starts_with(tag))
        {
            return Ok(0);
        }
        let found = self.packets.iter().rev().filter(|packet| packet.size > 0);
        let (count, sum) = found
            .take(Self::MEASURED)
            .fold((0, 0), |(count, sum), packet| {
                let frame = u64::from(packet.size) + ADTS_HEADER as u64;
                let first = packet.place.packets_before == 0;
                (count + 1, sum + if first { frame } else { 0 })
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
                self.frame(&bytes[at..]).is_some_and(|(_, length, _)| {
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
