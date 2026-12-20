// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::ENDS_EARLY;
use crate::{Error, Result};

/// Bits from the highest of each byte on. Behind the last byte come zeros, and `ran_out` tells that some were read.
pub struct Bits<'a> {
    bytes: &'a [u8],
    /// The byte the next refill starts at.
    next: usize,
    /// The next bits from the top down. Below `count` of them are more that are right but not counted.
    cache: u64,
    count: u32,
}

impl<'a> Bits<'a> {
    pub fn new(bytes: &'a [u8]) -> Self {
        Self {
            bytes,
            next: 0,
            cache: 0,
            count: 0,
        }
    }

    pub fn ran_out(&self) -> bool {
        self.next * 8 - self.count as usize > self.bytes.len() * 8
    }

    /// The bytes read, the last perhaps in part.
    pub fn bytes_taken(&self) -> usize {
        self.next - self.count as usize / 8
    }

    /// Fills the cache to 56 bits at least.
    #[inline(always)]
    fn refill(&mut self) -> Result<()> {
        let word = match self.bytes.get(self.next..) {
            Some([a, b, c, d, e, f, g, h, ..]) => {
                u64::from_be_bytes([*a, *b, *c, *d, *e, *f, *g, *h])
            }
            _ => last_word(self.bytes, self.next)?,
        };
        self.cache |= word >> self.count;
        self.next += (63 - self.count as usize) / 8;
        self.count |= 56;
        Ok(())
    }

    /// `bits` is 32 at most, as in the other reads.
    #[inline(always)]
    pub fn take(&mut self, bits: u32) -> Result<u32> {
        if self.count < bits {
            self.refill()?;
        }
        let value = (self.cache >> 32 >> (32 - bits)) as u32;
        self.drop_bits(bits);
        Ok(value)
    }

    #[inline(always)]
    pub fn take_signed(&mut self, bits: u32) -> Result<i32> {
        let value = self.take(bits)?;
        Ok((value << (32 - bits)) as i32 >> (32 - bits))
    }

    #[inline(always)]
    fn drop_bits(&mut self, bits: u32) {
        self.cache <<= bits;
        self.count -= bits;
    }

    pub fn take_all_signed(&mut self, bits: u32, out: &mut [i32]) -> Result<()> {
        // Each place is known beforehand, so no value waits for the one before it.
        let first = self.next * 8 - self.count as usize;
        let mut done = 0;
        for value in out.iter_mut() {
            let at = first + done * bits as usize;
            let Some(word) = self.bytes.get(at / 8..at / 8 + 8) else {
                break;
            };
            let word = u64::from_be_bytes([
                word[0], word[1], word[2], word[3], word[4], word[5], word[6], word[7],
            ]);
            *value = ((word << (at % 8)) as i64 >> (64 - bits)) as i32;
            done += 1;
        }
        self.go_to(first + done * bits as usize);
        for value in &mut out[done..] {
            *value = self.take_signed(bits)?;
        }
        Ok(())
    }

    fn go_to(&mut self, bit: usize) {
        self.next = bit / 8;
        self.cache = 0;
        self.count = 0;
        let part = bit as u32 % 8;
        if part > 0 {
            let byte = self.bytes.get(self.next).copied().unwrap_or(0);
            self.cache = u64::from(byte) << 56 << part;
            self.count = 8 - part;
            self.next += 1;
        }
    }

    /// The zeros before the next one, which is read too.
    pub fn unary(&mut self) -> Result<u32> {
        let mut zeros = 0;
        loop {
            self.refill()?;
            let more = self.cache.leading_zeros();
            if more < self.count {
                self.drop_bits(more + 1);
                return Ok(zeros + more);
            }
            zeros += self.count;
            self.cache = 0; // a shift by `count` leaves nothing right
            self.count = 0;
        }
    }

    /// Residuals in Rice code (RFC 9639 §9.2.7.2), `parameter` 30 at most.
    pub fn rice(&mut self, parameter: u32, out: &mut [i32]) -> Result<()> {
        // As many as a full cache mostly holds, each taking about two bits more than the parameter.
        match 56 / (parameter + 3) {
            0..=2 => self.rice_by::<2>(parameter, out),
            3 => self.rice_by::<3>(parameter, out),
            4 => self.rice_by::<4>(parameter, out),
            5 => self.rice_by::<5>(parameter, out),
            6 | 7 => self.rice_by::<6>(parameter, out),
            _ => self.rice_by::<8>(parameter, out),
        }
    }

    fn rice_by<const N: usize>(&mut self, parameter: u32, out: &mut [i32]) -> Result<()> {
        // A local copy stays in registers.
        let mut bits = Bits { ..*self };
        let (groups, rest) = out.as_chunks_mut::<N>();
        for group in groups {
            bits.refill()?;
            for value in group {
                *value = bits.rice_one(parameter)?;
            }
        }
        for value in rest {
            bits.refill()?;
            *value = bits.rice_one(parameter)?;
        }
        *self = bits;
        Ok(())
    }

    #[inline(always)]
    fn rice_one(&mut self, parameter: u32) -> Result<i32> {
        let zeros = self.cache.leading_zeros();
        let length = zeros + 1 + parameter;
        if length > self.count {
            // Lent instead of `self`, which would leave the registers for it.
            let mut lent = Bits { ..*self };
            let value = lent.rice_long(parameter);
            *self = lent;
            return value;
        }
        // The one that ends the zeros, then the low bits.
        let low = (self.cache << zeros) >> (63 - parameter);
        self.drop_bits(length);
        Ok(unfold(
            (zeros << parameter)
                .wrapping_add(low as u32)
                .wrapping_sub(1 << parameter),
        ))
    }

    #[cold]
    #[inline(never)]
    fn rice_long(&mut self, parameter: u32) -> Result<i32> {
        let high = self.unary()?;
        let low = self.take(parameter)?;
        if high > u32::MAX >> parameter {
            return Err(Error::Corrupt(c"a residual is out of range"));
        }
        Ok(unfold(high << parameter | low))
    }
}

#[cold]
fn last_word(bytes: &[u8], at: usize) -> Result<u64> {
    if at > bytes.len() + 8 {
        return Err(ENDS_EARLY);
    }
    let mut word = [0; 8];
    let rest = bytes.get(at..).unwrap_or(&[]);
    word[..rest.len()].copy_from_slice(rest);
    Ok(u64::from_be_bytes(word))
}

#[inline(always)]
fn unfold(value: u32) -> i32 {
    (value >> 1) as i32 ^ -((value & 1) as i32)
}
