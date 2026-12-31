// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Monkey's Audio License Agreement (3 clause BSD)
//
// Copyright 2000-2027 Matthew T. Ashland. All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
// 1) Redistributions of source code must retain the above copyright notice,
// this list of conditions and the following disclaimer.
// 2) Redistributions in binary form must reproduce the above copyright
// notice, this list of conditions and the following disclaimer in the
// documentation and/or other materials provided with the distribution.
// 3) Neither the name of the copyright holder nor the names of its
// contributors may be used to endorse or promote products derived from this
// software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE FOR
// ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
// SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
// CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
// LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
// OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
// DAMAGE.
//
// Changed by CamelPlayer: written anew in Rust after the Monkey's Audio SDK 13.74.

use super::DAMAGED;
use crate::Result;
use std::hint::select_unpredictable;

const BOTTOM: u32 = 1 << 23;
const SYMBOLS: usize = 64;
const ESCAPE: u32 = SYMBOLS as u32 - 1;
const PAST_END: usize = 8;

const WIDTHS_3930: &[u32] = &[
    14824, 13400, 11124, 8507, 6139, 4177, 2755, 1756, 1104, 677, 415, 248, 150, 89, 54, 31, 19,
    11, 7, 4, 2,
];
const WIDTHS_3990: &[u32] = &[
    19578, 16582, 12257, 7906, 4576, 2366, 1170, 536, 261, 119, 65, 31, 19, 10, 6, 3, 3, 2,
];

pub struct Model {
    pub totals: [u32; SYMBOLS + 1],
    first: [u8; 256],
}

impl Model {
    pub fn new(version: u16) -> Self {
        let widths = if version >= 3990 {
            WIDTHS_3990
        } else {
            WIDTHS_3930
        };
        let mut totals = [0; SYMBOLS + 1];
        for symbol in 0..SYMBOLS {
            totals[symbol + 1] = totals[symbol] + widths.get(symbol).unwrap_or(&1);
        }
        let holds = |start: u32| totals.iter().rposition(|&total| total <= start);
        Self {
            first: std::array::from_fn(|top| holds((top as u32) << 8).unwrap_or(0) as u8),
            totals,
        }
    }
}

#[derive(Debug, Clone, Copy)]
pub struct State {
    pub k: u32,
    pub sum: u32,
}

impl Default for State {
    fn default() -> Self {
        Self {
            k: 10,
            sum: 16 << 10,
        }
    }
}

impl State {
    pub fn signed(&mut self, value: i64) -> i32 {
        let settled = self.sum.wrapping_add(16) >> 5;
        self.sum = self
            .sum
            .wrapping_add(((value + 1) / 2) as u32)
            .wrapping_sub(settled);
        if value & 1 != 0 {
            ((value >> 1) + 1) as i32
        } else {
            -(value >> 1) as i32
        }
    }

    pub fn follow_sum(&mut self) {
        if self.k > 0 && self.sum < 16 << self.k {
            self.k -= 1;
        } else if self.k < 27 && self.sum >= 32 << self.k {
            self.k += 1;
        }
    }
}

pub struct Range<'a> {
    model: &'a Model,
    bytes: &'a [u8],
    at: usize,
    buffer: u32,
    low: u32,
    range: u32,
}

#[derive(Debug, Clone, Copy)]
pub struct Place {
    at: usize,
    buffer: u32,
    low: u32,
    range: u32,
}

impl Place {
    pub fn start(bytes: &[u8]) -> Result<Self> {
        let buffer = u32::from(*bytes.get(1).ok_or(DAMAGED)?);
        Ok(Self {
            at: 2,
            buffer,
            low: buffer >> 1,
            range: 1 << 7,
        })
    }
}

impl<'a> Range<'a> {
    pub fn at(model: &'a Model, bytes: &'a [u8], place: Place) -> Self {
        Self {
            model,
            bytes,
            at: place.at,
            buffer: place.buffer,
            low: place.low,
            range: place.range,
        }
    }

    pub fn place(&self) -> Place {
        Place {
            at: self.at,
            buffer: self.buffer,
            low: self.low,
            range: self.range,
        }
    }

    #[inline(always)]
    fn normalize(&mut self) -> Result<()> {
        while self.range <= BOTTOM {
            let byte = match self.bytes.get(self.at) {
                Some(&byte) => byte,
                None if self.at < self.bytes.len() + PAST_END && self.range > 0 => 0,
                None => return Err(DAMAGED),
            };
            self.at += 1;
            self.buffer = self.buffer << 8 | u32::from(byte);
            self.low = self.low << 8 | self.buffer >> 1 & 0xFF;
            self.range <<= 8;
        }
        Ok(())
    }

    #[inline(always)]
    fn normalize_evenly(&mut self) -> Result<()> {
        if let Some(&byte) = self.bytes.get(self.at) {
            let one = self.range <= BOTTOM;
            let buffer = self.buffer << 8 | u32::from(byte);
            self.range = select_unpredictable(one, self.range << 8, self.range);
            self.low = select_unpredictable(one, self.low << 8 | buffer >> 1 & 0xFF, self.low);
            self.buffer = select_unpredictable(one, buffer, self.buffer);
            self.at += usize::from(one);
        }
        self.normalize()
    }

    #[inline(always)]
    fn symbol(&mut self) -> Result<u32> {
        self.normalize()?;
        self.range >>= 16;
        let total = self.low / self.range;
        let first = self.model.first.get((total >> 8) as usize).ok_or(DAMAGED)?;
        let mut symbol = usize::from(*first);
        while self.model.totals[symbol + 1] <= total {
            symbol += 1;
        }
        let start = self.model.totals[symbol];
        self.low -= self.range * start;
        self.range *= self.model.totals[symbol + 1] - start;
        Ok(symbol as u32)
    }

    #[inline(always)]
    fn part(&mut self, of: u32) -> Result<u32> {
        self.normalize_evenly()?;
        self.range /= of;
        let value = self.low / self.range;
        if value >= of {
            return Err(DAMAGED);
        }
        self.low -= value * self.range;
        Ok(value)
    }

    #[inline(always)]
    pub fn value(&mut self, state: &mut State) -> Result<i32> {
        const OTHER_PIVOT: u32 = 1;
        let mut pivot = (state.sum / 32).max(1);
        let overflow = loop {
            let symbol = self.symbol()?;
            if symbol != ESCAPE {
                break symbol;
            }
            let long = self.part(1 << 16)? << 16 | self.part(1 << 16)?;
            if long != OTHER_PIVOT {
                break long;
            }
            pivot = 1 << 15;
        };
        let base = if pivot < 1 << 16 {
            self.part(pivot)?
        } else {
            let shift = pivot.ilog2() - 15;
            let high = self.part((pivot >> shift) + 1)?;
            (high << shift) + self.part(1 << shift)?
        };
        Ok(state.signed(i64::from(base) + i64::from(overflow) * i64::from(pivot)))
    }

    #[inline(always)]
    pub fn old_value(&mut self, state: &mut State) -> Result<i32> {
        let mut overflow = self.symbol()?;
        let mut k = state.k.saturating_sub(1);
        if overflow == ESCAPE {
            k = self.part(1 << 5)?;
            overflow = 0;
        }
        let low = self.part(1 << k.min(16))?;
        let high = if k > 16 { self.part(1 << (k - 16))? } else { 0 };
        let base = i64::from(low) | i64::from(high) << 16;
        let value = state.signed(base + (i64::from(overflow) << k));
        state.follow_sum();
        Ok(value)
    }
}
