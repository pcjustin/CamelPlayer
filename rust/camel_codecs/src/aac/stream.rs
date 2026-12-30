// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::decoder::{Decoder, FRAMES};
use super::{AacPackets, ENDS_EARLY};
use crate::{Encoding, Error, Result, Source, Stream, StreamInfo};

const LARGEST_PACKET: usize = 8192;
const HIGHEST_EXTENDED_RATE: u32 = 24_000;
const OPENING_PACKETS: u32 = 64;
const WAVE_MASKS: [u32; 9] = [0, 0x4, 0x3, 0x7, 0x107, 0x37, 0x3F, 0, 0xFF];

pub fn open(source: Box<dyn Source>) -> Result<Box<dyn Stream>> {
    Ok(Box::new(Aac::open(source)?))
}

struct Aac {
    packets: AacPackets,
    info: StreamInfo,
    decoder: Decoder,
    packet: Vec<u8>,
    decoded: Vec<f32>,
    taken: usize,
    next: u32,
    damaged: Vec<u32>,
}

impl Aac {
    fn open(source: Box<dyn Source>) -> Result<Self> {
        let packets = AacPackets::open(source)?;
        let (sample_rate, channels) = (packets.sample_rate(), packets.channels());
        let info = StreamInfo {
            sample_rate,
            channels,
            bits_per_sample: 0,
            encoding: Encoding::Float,
            frames: packets.frames(),
            channel_mask: if channels > 2 {
                WAVE_MASKS[channels as usize]
            } else {
                0
            },
            md5: None,
        };
        let mut stream = Self {
            packets,
            info,
            decoder: Decoder::new(sample_rate, channels),
            packet: vec![0; LARGEST_PACKET],
            decoded: vec![0.0; FRAMES * channels as usize],
            taken: FRAMES,
            next: 0,
            damaged: Vec::new(),
        };
        if sample_rate <= HIGHEST_EXTENDED_RATE {
            stream.refuse_extended()?;
        }
        Ok(stream)
    }

    fn refuse_extended(&mut self) -> Result<()> {
        for number in 0..OPENING_PACKETS {
            match self.packets.read(number, &mut self.packet) {
                Ok(0) => break,
                Ok(size) => {
                    let _ = self.decoder.read(&self.packet[..size], number);
                }
                Err(_) => continue,
            }
            if self.decoder.extended() {
                return Err(Error::Unsupported(c"HE-AAC is not supported"));
            }
        }
        Ok(())
    }

    fn decode(&mut self) -> Result<bool> {
        let number = self.next;
        let sound = match self.packets.read(number, &mut self.packet) {
            Ok(0) => return Ok(false),
            Ok(size) => self
                .decoder
                .read(&self.packet[..size], number)
                .and_then(|()| self.decoder.sound(&mut self.decoded)),
            Err(error) => Err(error),
        };
        match sound {
            Err(error) if matches!(error, Error::Io | Error::Cancelled) || error == ENDS_EARLY => {
                return Err(error)
            }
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
        self.taken = 0;
        Ok(true)
    }

    fn decoded_frames(&self) -> usize {
        let before = u64::from(self.next.saturating_sub(1)) * FRAMES as u64;
        let left = self.info.frames.map(|all| all.saturating_sub(before));
        left.map_or(FRAMES, |left| left.min(FRAMES as u64) as usize)
    }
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
        let packet = u32::try_from(frame / FRAMES as u64).map_err(|_| Error::PastEnd)?;
        if self.info.frames.is_some_and(|all| frame >= all) {
            return Err(Error::PastEnd);
        }
        self.decoder.reset();
        self.next = packet.saturating_sub(1);
        while self.next <= packet {
            if !self.decode()? {
                return Err(Error::PastEnd);
            }
        }
        self.taken = (frame % FRAMES as u64) as usize;
        Ok(())
    }

    fn damage(&self) -> Vec<u64> {
        let follows = |n: usize| n > 0 && self.damaged[n] == self.damaged[n - 1] + 1;
        (0..self.damaged.len())
            .filter(|&n| !follows(n))
            .map(|n| u64::from(self.damaged[n]) * FRAMES as u64)
            .collect()
    }
}
