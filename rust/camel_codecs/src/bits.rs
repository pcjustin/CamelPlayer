// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

pub struct Bits<'a> {
    pub bytes: &'a [u8],
    pub at: usize,
}

impl Bits<'_> {
    pub fn peek(&self, count: u32) -> u32 {
        (self.window() >> (64 - count)) as u32
    }

    #[inline]
    pub fn window(&self) -> u64 {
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

    pub fn take(&mut self, count: u32) -> u32 {
        if count == 0 {
            return 0;
        }
        let value = self.peek(count);
        self.at += count as usize;
        value
    }
}

#[derive(Clone)]
pub struct Cache<'a> {
    pub bytes: &'a [u8],
    pub bits: u64,
    pub count: u32,
    pub next: usize,
}

impl<'a> Cache<'a> {
    pub fn new(b: &Bits<'a>) -> Self {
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

    #[inline]
    pub fn refill(&mut self) {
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
    pub fn consume(&mut self, count: u32) {
        self.bits <<= count;
        self.count -= count;
    }

    pub fn position(&self) -> usize {
        self.next * 8 - self.count as usize
    }

    #[inline]
    pub fn take(&mut self, count: u32) -> u32 {
        if count == 0 {
            return 0;
        }
        self.refill();
        let value = (self.bits >> (64 - count)) as u32;
        self.consume(count);
        value
    }

    pub fn past_end(&self) -> bool {
        self.position() > self.bytes.len() * 8
    }

    pub fn skip(&mut self, count: usize) {
        let at = self.position() + count;
        *self = Self::new(&Bits {
            bytes: self.bytes,
            at,
        });
    }
}
