// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// Copyright (C) 2018 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at:
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// Originally developed and contributed by Ittiam Systems Pvt. Ltd, Bangalore
//
// Changed by CamelPlayer: written anew in Rust after libxaac 0.1.14.

use super::tables::{
    BOOK_1, BOOK_10, BOOK_11, BOOK_2, BOOK_3, BOOK_4, BOOK_5, BOOK_6, BOOK_7, BOOK_8, BOOK_9,
    SCALE_FACTORS,
};
use crate::bits::Cache;
use std::sync::LazyLock;

const FIRST_BITS: u32 = 10;
const LENGTH: u32 = 31;
const FIELD_BITS: u32 = 5;
const FIELD: u32 = (1 << FIELD_BITS) - 1;
const WHOLE: u32 = 1 << 31;

pub const SCALE_CENTRE: i32 = 60;
pub const ESCAPE: u8 = 11;
pub const NOISE_BOOK: u8 = 13;
pub const MOST: usize = 8191;
pub const LONG_SCALE: f32 = 1.0 / (32768.0 * 1024.0);

const UNITY: f64 = 100.0;
const ESCAPED: i32 = 16;

#[derive(Clone, Copy)]
pub struct Code(u32);

impl Code {
    const NONE: Self = Self(0);

    fn new(length: u32, values: &[i32]) -> Self {
        let fields = values
            .iter()
            .enumerate()
            .map(|(n, value)| ((value + ESCAPED) as u32 & FIELD) << (FIELD_BITS * (n as u32 + 1)));
        Self(fields.sum::<u32>() | length)
    }

    #[inline(always)]
    pub fn is_whole(self) -> bool {
        self.0 & WHOLE != 0
    }

    #[inline(always)]
    pub fn length(self) -> u32 {
        self.0 & LENGTH
    }

    #[inline(always)]
    pub fn field(self, n: u32) -> usize {
        (self.0 >> (FIELD_BITS * (n + 1)) & FIELD) as usize
    }

    #[inline(always)]
    pub fn number(self) -> i32 {
        (self.0 >> FIELD_BITS) as i32
    }
}

pub struct Book {
    first: [Code; 1 << FIRST_BITS],
    ends: Vec<u32>,
    long: Vec<Code>,
}

impl Book {
    fn new(codes: &[u16], code: impl Fn(u32, u32) -> Code) -> Self {
        let mut book = Self {
            first: [Code::NONE; 1 << FIRST_BITS],
            ends: Vec::new(),
            long: Vec::new(),
        };
        let mut next = 0u64;
        for &packed in codes {
            let length = u32::from(packed) & LENGTH;
            let code = code(u32::from(packed) >> 5, length);
            let end = next + (1 << (32 - length));
            if length <= FIRST_BITS {
                let shift = 32 - FIRST_BITS;
                book.first[(next >> shift) as usize..(end >> shift) as usize].fill(code);
            } else {
                book.ends.push((end - 1) as u32);
                book.long.push(code);
            }
            next = end;
        }
        book
    }

    pub fn of_numbers(codes: &[u16]) -> Self {
        Self::new(codes, |symbol, length| Code(symbol << FIELD_BITS | length))
    }

    fn signed(codes: &[u16], count: u32, base: i32) -> Self {
        Self::new(codes, |symbol, length| {
            let values = values(symbol, count, base).map(|value| value - base / 2);
            Code(Code::new(length, &values[..count as usize]).0 | WHOLE)
        })
    }

    fn unsigned(codes: &[u16], count: u32, base: i32) -> Self {
        let count_of = count as usize;
        let mut book = Self::new(codes, |symbol, length| {
            Code::new(length, &values(symbol, count, base)[..count_of])
        });
        for (window, code) in book.first.iter_mut().enumerate() {
            let mut length = code.length();
            let mut values = [0; 4];
            for (n, value) in values[..count_of].iter_mut().enumerate() {
                *value = code.field(n as u32) as i32 ^ ESCAPED;
                if *value != 0 && length < FIRST_BITS {
                    length += 1;
                    if window >> (FIRST_BITS - length) & 1 == 1 {
                        *value = -*value;
                    }
                } else if *value != 0 {
                    length = FIRST_BITS + 1;
                }
            }
            let escaped = values.iter().any(|value| value.abs() == ESCAPED);
            if code.0 != 0 && length <= FIRST_BITS && !escaped {
                *code = Code(Code::new(length, &values[..count_of]).0 | WHOLE);
            }
        }
        book
    }

    #[inline(always)]
    pub fn find(&self, window: u64) -> Code {
        let code = self.first[(window >> (64 - FIRST_BITS)) as usize];
        if code.0 != 0 {
            code
        } else {
            self.find_long((window >> 32) as u32)
        }
    }

    pub fn read(&self, b: &mut Cache) -> i32 {
        b.refill();
        let code = self.find(b.bits);
        b.consume(code.length());
        code.number()
    }

    fn find_long(&self, ahead: u32) -> Code {
        self.long[self.ends.partition_point(|&end| end < ahead)]
    }

    #[cfg(test)]
    pub fn longest(&self) -> u32 {
        let codes = self.first.iter().chain(&self.long);
        codes.map(|code| code.length()).max().unwrap_or(0)
    }
}

fn values(symbol: u32, count: u32, base: i32) -> [i32; 4] {
    std::array::from_fn(|n| {
        let place = count.checked_sub(n as u32 + 1);
        place.map_or(0, |place| symbol as i32 / base.pow(place) % base)
    })
}

pub struct Tables {
    pub scales: Book,
    pub books: [Book; 11],
    pub powers: [f32; MOST + 1],
    pub signed_powers: [f32; 32],
    pub gains: [f32; 256],
}

pub static TABLES: LazyLock<Tables> = LazyLock::new(|| {
    let power = |n: f64| (n.abs().cbrt() * n) as f32;
    Tables {
        scales: Book::of_numbers(&SCALE_FACTORS),
        books: [
            Book::signed(&BOOK_1, 4, 3),
            Book::signed(&BOOK_2, 4, 3),
            Book::unsigned(&BOOK_3, 4, 3),
            Book::unsigned(&BOOK_4, 4, 3),
            Book::signed(&BOOK_5, 2, 9),
            Book::signed(&BOOK_6, 2, 9),
            Book::unsigned(&BOOK_7, 2, 8),
            Book::unsigned(&BOOK_8, 2, 8),
            Book::unsigned(&BOOK_9, 2, 13),
            Book::unsigned(&BOOK_10, 2, 13),
            Book::unsigned(&BOOK_11, 2, 17),
        ],
        powers: std::array::from_fn(|n| power(n as f64)),
        signed_powers: std::array::from_fn(|n| match n {
            0 => power(f64::from(ESCAPED)),
            _ => power(n as f64 - f64::from(ESCAPED)),
        }),
        gains: std::array::from_fn(|n| ((n as f64 - UNITY) / 4.0).exp2() as f32 * LONG_SCALE),
    }
});
