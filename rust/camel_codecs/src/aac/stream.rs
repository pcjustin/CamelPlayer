// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::decoder::Decoder;
use super::{AacPackets, Highs, ENDS_EARLY};
use crate::{Encoding, Error, Result, Source, Stream, StreamInfo};

const LARGEST_PACKET: usize = 8192;
const HIGHEST_EXTENDED_RATE: u32 = 24_000;
const OPENING_PACKETS: u32 = 64;
const HIGHS_DELAY: usize = 962;
const HIGHS_WARM_UP: u32 = 3;
const STEREO_WARM_UP: u32 = 12;
const PACKETS_TO_SETTLE: [u32; 4] = [16, 64, 256, 1024];
const PACKETS_WITH_A_HEADER: u32 = 64;
const CHECK_BITS: usize = 16;
const REFUSED_BY_PACKETS: u32 = 2;

pub fn open(source: Box<dyn Source>) -> Result<Box<dyn Stream>> {
    Ok(Box::new(Aac::open(source)?))
}

struct Aac {
    packets: AacPackets,
    info: StreamInfo,
    decoder: Decoder,
    packet: Vec<u8>,
    decoded: Vec<f32>,
    whole: usize,
    delay: usize,
    taken: usize,
    next: u32,
    damaged: Vec<u32>,
    reader: PacketReader,
}

#[derive(Default)]
struct PacketReader {
    last: Option<(u32, usize)>,
}

impl PacketReader {
    fn read(
        &mut self,
        packets: &mut AacPackets,
        decoder: &mut Decoder,
        packet: &mut [u8],
        number: u32,
    ) -> Result<bool> {
        let size = packets.read(number, packet)?;
        if size == 0 {
            return Ok(false);
        }
        let place = packets.place_in_its_frame(number);
        let follows = place.packets_before > 0
            && self
                .last
                .is_some_and(|(before, _)| before.checked_add(1) == Some(number));
        let (mut bit, first) = match self.last.take() {
            Some((_, bit)) if follows => (bit, number),
            _ => (0, number - place.packets_before),
        };
        for number in first..=number {
            bit = decoder.read_from(&packet[..size], bit, number)?;
            if place.checked {
                bit += CHECK_BITS;
            }
        }
        self.last = Some((number, bit));
        Ok(true)
    }
}

impl Aac {
    fn open(source: Box<dyn Source>) -> Result<Self> {
        let mut packets = AacPackets::open(source)?;
        let mut packet = vec![0; LARGEST_PACKET];
        let mut decoder = Decoder::new(packets.sample_rate(), packets.speakers());
        let mut channels = packets.channels();
        let mut delay = 0;
        let mut reader = PacketReader::default();
        let mut refusal = None;
        for number in 0..REFUSED_BY_PACKETS {
            match reader.read(&mut packets, &mut decoder, &mut packet, number) {
                Err(error @ Error::Unsupported(_)) => refusal = Some(error),
                Ok(false) => break,
                _ => {
                    refusal = None;
                    break;
                }
            }
        }
        if let Some(error) = refusal {
            return Err(error);
        }
        match find_highs(&mut packets, &mut decoder, &mut packet, &mut reader)? {
            Highs::Untold => decoder.stay_plain(),
            found => {
                if packets.highs_at_the_cores_rate() {
                    decoder.keep_the_cores_rate();
                    delay = HIGHS_DELAY / 2;
                } else {
                    packets.doubled = true;
                    delay = HIGHS_DELAY;
                }
                if found == Highs::ToldWithStereo {
                    decoder.widen();
                    channels = 2;
                }
            }
        }
        let whole = packets.packet_frames() as usize;
        let info = StreamInfo {
            sample_rate: packets.sample_rate(),
            channels,
            bits_per_sample: 0,
            encoding: Encoding::Float,
            frames: packets.frames(),
            channel_mask: packets.speakers().mask,
            md5: None,
        };
        Ok(Self {
            delay,
            packets,
            info,
            decoder,
            packet,
            decoded: vec![0.0; whole * channels as usize],
            whole,
            taken: whole,
            next: 0,
            damaged: Vec::new(),
            reader,
        })
    }

    fn read_packet(&mut self, number: u32) -> Result<bool> {
        self.reader.read(
            &mut self.packets,
            &mut self.decoder,
            &mut self.packet,
            number,
        )
    }

    fn decode(&mut self) -> Result<bool> {
        let number = self.next;
        let sound = match self.read_packet(number) {
            Ok(false) if !self.is_tail(number) => return Ok(false),
            Ok(found) => {
                if !found {
                    self.decoder.read_silence();
                }
                self.decoder.sound(&mut self.decoded)
            }
            Err(error) => Err(error),
        };
        match sound {
            Err(error) if stops(error) => return Err(error),
            Err(_) => {
                self.decoder.reset();
                self.decoded.fill(0.0);
                if let Err(at) = self.damaged.binary_search(&number) {
                    self.damaged.insert(at, number);
                }
            }
            Ok(()) => {}
        }
        self.next += 1;
        self.taken = if number == 0 { self.delay } else { 0 };
        Ok(true)
    }

    fn is_tail(&self, number: u32) -> bool {
        let count = self
            .packets
            .frames()
            .map(|all| all.div_ceil(self.whole as u64));
        self.delay > 0 && count == Some(u64::from(number))
    }

    fn decoded_frames(&self) -> usize {
        let before = u64::from(self.next.saturating_sub(1)) * self.whole as u64;
        let left = self
            .packets
            .frames()
            .map(|all| (all + self.delay as u64).saturating_sub(before));
        left.map_or(self.whole, |left| left.min(self.whole as u64) as usize)
    }

    fn settle(&mut self, before: u32) -> Result<()> {
        if self.delay == 0 {
            return Ok(());
        }
        for count in PACKETS_TO_SETTLE {
            self.decoder.forget();
            for number in before.saturating_sub(count)..before {
                match self.read_packet(number) {
                    Err(error) if stops(error) => return Err(error),
                    _ => {}
                }
            }
            let told = self.decoder.told() || count >= PACKETS_WITH_A_HEADER;
            if told && self.decoder.settled() || count >= before {
                break;
            }
        }
        Ok(())
    }
}

fn stops(error: Error) -> bool {
    matches!(error, Error::Io | Error::Cancelled) || error == ENDS_EARLY
}

fn find_highs(
    packets: &mut AacPackets,
    decoder: &mut Decoder,
    packet: &mut [u8],
    reader: &mut PacketReader,
) -> Result<Highs> {
    let mut found = packets.told.highs;
    if found == Highs::Untold && packets.sample_rate() > HIGHEST_EXTENDED_RATE {
        return Ok(found);
    }
    let mono = packets.channels() == 1;
    decoder.extend(packets.sample_rate());
    for number in 0..OPENING_PACKETS {
        if let Ok(false) = reader.read(packets, decoder, packet, number) {
            break;
        }
        if decoder.extended() && found == Highs::Untold {
            found = Highs::Told;
        }
        if mono && decoder.has_picture() {
            found = Highs::ToldWithStereo;
        }
        let whole = !mono || found == Highs::ToldWithStereo;
        if whole && decoder.extended() && decoder.has_headers() {
            break;
        }
    }
    decoder.forget();
    Ok(match found {
        Highs::ToldWithStereo if !mono => Highs::Told,
        found => found,
    })
}

impl Stream for Aac {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn estimated_frames(&self) -> u64 {
        self.packets.estimated_frames()
    }

    fn read(&mut self, _out: &mut [i32]) -> Result<usize> {
        Err(Error::Unsupported(c"AAC decodes to float samples"))
    }

    fn read_float(&mut self, out: &mut [f32]) -> Result<usize> {
        let channels = self.info.channels as usize;
        let wanted = out.len() / channels;
        let mut filled = 0;
        while filled < wanted {
            let ready = self.decoded_frames();
            if self.taken >= ready {
                match self.decode() {
                    Ok(true) => continue,
                    Ok(false) => break,
                    Err(error) if filled == 0 => return Err(error),
                    Err(_) => break,
                }
            }
            let count = (ready - self.taken).min(wanted - filled);
            out[filled * channels..][..count * channels]
                .copy_from_slice(&self.decoded[self.taken * channels..][..count * channels]);
            self.taken += count;
            filled += count;
        }
        Ok(filled)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        let raw = frame.saturating_add(self.delay as u64);
        let packet = u32::try_from(raw / self.whole as u64).map_err(|_| Error::PastEnd)?;
        if self.info.frames.is_some_and(|all| frame >= all) {
            return Err(Error::PastEnd);
        }
        self.decoder.reset();
        let warm_up = match self.delay {
            0 => 1,
            _ if self.decoder.widened() => STEREO_WARM_UP,
            _ => HIGHS_WARM_UP,
        };
        self.next = packet.saturating_sub(warm_up);
        self.settle(self.next)?;
        while self.next <= packet {
            if !self.decode()? {
                return Err(Error::PastEnd);
            }
        }
        self.taken = (raw % self.whole as u64) as usize;
        Ok(())
    }

    fn damage(&self) -> Vec<u64> {
        let follows = |n: usize| n > 0 && self.damaged[n] == self.damaged[n - 1] + 1;
        (0..self.damaged.len())
            .filter(|&n| !follows(n))
            .map(|n| u64::from(self.damaged[n]) * self.whole as u64)
            .map(|raw| raw.saturating_sub(self.delay as u64))
            .collect()
    }
}
