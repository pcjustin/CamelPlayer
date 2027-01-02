// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

const LENGTHS: [(u16, u32); 29] = [
    (3, 0),
    (4, 0),
    (5, 0),
    (6, 0),
    (7, 0),
    (8, 0),
    (9, 0),
    (10, 0),
    (11, 1),
    (13, 1),
    (15, 1),
    (17, 1),
    (19, 2),
    (23, 2),
    (27, 2),
    (31, 2),
    (35, 3),
    (43, 3),
    (51, 3),
    (59, 3),
    (67, 4),
    (83, 4),
    (99, 4),
    (115, 4),
    (131, 5),
    (163, 5),
    (195, 5),
    (227, 5),
    (258, 0),
];

const DISTANCES: [(u16, u32); 30] = [
    (1, 0),
    (2, 0),
    (3, 0),
    (4, 0),
    (5, 1),
    (7, 1),
    (9, 2),
    (13, 2),
    (17, 3),
    (25, 3),
    (33, 4),
    (49, 4),
    (65, 5),
    (97, 5),
    (129, 6),
    (193, 6),
    (257, 7),
    (385, 7),
    (513, 8),
    (769, 8),
    (1025, 9),
    (1537, 9),
    (2049, 10),
    (3073, 10),
    (4097, 11),
    (6145, 11),
    (8193, 12),
    (12289, 12),
    (16385, 13),
    (24577, 13),
];

const CODE_LENGTH_ORDER: [usize; 19] = [
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15,
];

struct Bits<'a> {
    bytes: &'a [u8],
    held: u32,
    count: u32,
}

impl Bits<'_> {
    fn take(&mut self, wanted: u32) -> Option<usize> {
        while self.count < wanted {
            let (&byte, rest) = self.bytes.split_first()?;
            self.bytes = rest;
            self.held |= u32::from(byte) << self.count;
            self.count += 8;
        }
        let taken = self.held & ((1 << wanted) - 1);
        self.held >>= wanted;
        self.count -= wanted;
        usize::try_from(taken).ok()
    }
}

struct Codes {
    counts: [usize; 16],
    symbols: Vec<usize>,
}

impl Codes {
    fn of(lengths: &[u8]) -> Self {
        let mut counts = [0; 16];
        for &length in lengths {
            counts[usize::from(length & 15)] += 1;
        }
        counts[0] = 0;
        let mut next = [0; 16];
        for length in 1..15 {
            next[length + 1] = next[length] + counts[length];
        }
        let mut symbols = vec![0; lengths.len()];
        for (symbol, &length) in lengths.iter().enumerate() {
            let length = usize::from(length & 15);
            if length != 0 {
                symbols[next[length]] = symbol;
                next[length] += 1;
            }
        }
        Self { counts, symbols }
    }

    fn next(&self, bits: &mut Bits) -> Option<usize> {
        let (mut code, mut first, mut index) = (0, 0, 0);
        for count in &self.counts[1..] {
            code |= bits.take(1)?;
            if code < first + count {
                return self.symbols.get(index + code - first).copied();
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        None
    }
}

fn fixed() -> (Codes, Codes) {
    let mut lengths = [8; 288];
    lengths[144..256].fill(9);
    lengths[256..280].fill(7);
    (Codes::of(&lengths), Codes::of(&[5; 30]))
}

fn described(bits: &mut Bits) -> Option<(Codes, Codes)> {
    let literals = bits.take(5)? + 257;
    let distances = bits.take(5)? + 1;
    let mut lengths = [0; 19];
    for &place in &CODE_LENGTH_ORDER[..bits.take(4)? + 4] {
        lengths[place] = u8::try_from(bits.take(3)?).ok()?;
    }
    let codes = Codes::of(&lengths);
    let mut lengths = Vec::with_capacity(literals + distances);
    while lengths.len() < literals + distances {
        let (length, times) = match codes.next(bits)? {
            16 => (*lengths.last()?, 3 + bits.take(2)?),
            17 => (0, 3 + bits.take(3)?),
            18 => (0, 11 + bits.take(7)?),
            length => (u8::try_from(length).ok()?, 1),
        };
        lengths.resize(lengths.len() + times, length);
    }
    (lengths.len() == literals + distances && literals <= 286 && distances <= 30).then(|| {
        (
            Codes::of(&lengths[..literals]),
            Codes::of(&lengths[literals..]),
        )
    })
}

pub(super) fn inflate(stream: &[u8], most: usize) -> Option<Vec<u8>> {
    let [method, flags, deflated @ ..] = stream else {
        return None;
    };
    if method & 15 != 8 || flags & 0x20 != 0 {
        return None;
    }
    let mut bits = Bits {
        bytes: deflated,
        held: 0,
        count: 0,
    };
    let mut out = Vec::new();
    loop {
        let last = bits.take(1)? == 1;
        let (literals, distances) = match bits.take(2)? {
            0 => {
                bits.take(bits.count % 8)?;
                let length = bits.take(16)?;
                if bits.take(16)? != length ^ 0xFFFF || out.len() + length > most {
                    return None;
                }
                for _ in 0..length {
                    out.push(u8::try_from(bits.take(8)?).ok()?);
                }
                if last {
                    return Some(out);
                }
                continue;
            }
            1 => fixed(),
            2 => described(&mut bits)?,
            _ => return None,
        };
        loop {
            let symbol = literals.next(&mut bits)?;
            if symbol == 256 {
                break;
            }
            if let Ok(literal) = u8::try_from(symbol) {
                out.push(literal);
            } else {
                let &(length, extra) = LENGTHS.get(symbol - 257)?;
                let length = usize::from(length) + bits.take(extra)?;
                let &(distance, extra) = DISTANCES.get(distances.next(&mut bits)?)?;
                let from = out
                    .len()
                    .checked_sub(usize::from(distance) + bits.take(extra)?)?;
                for at in from..from + length {
                    out.push(out[at]);
                }
            }
            if out.len() > most {
                return None;
            }
        }
        if last {
            return Some(out);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::inflate;

    const STORED: [u8; 16] = [
        0x78, 0x01, 0x01, 0x05, 0x00, 0xFA, 0xFF, b'c', b'a', b'm', b'e', b'l', 0x05, 0xF5, 0x02,
        0x03,
    ];
    const FIXED: [u8; 15] = [
        0x78, 0x01, 0x4B, 0x4E, 0xCC, 0x4D, 0xCD, 0x49, 0x06, 0x11, 0x00, 0x15, 0xF4, 0x04, 0x05,
    ];
    const DESCRIBED: [u8; 42] = [
        0x78, 0xDA, 0x5D, 0x87, 0xB1, 0x11, 0x00, 0x30, 0x08, 0x84, 0x56, 0x71, 0x35, 0xFE, 0x4D,
        0x17, 0xF7, 0x6F, 0x63, 0x2C, 0x2D, 0x80, 0xC3, 0x20, 0x89, 0xC4, 0x08, 0x82, 0xEE, 0xD0,
        0x43, 0xE8, 0x9B, 0x19, 0x53, 0xE7, 0x2E, 0x3D, 0xA9, 0xCE, 0x16, 0xC2,
    ];
    const DESCRIBED_TEXT: &[u8] = b"caabbbadacabaa aacaaacaabaaa bbaaaaaabaacamelcamelcamelcamel";

    #[test]
    fn stored_and_fixed_blocks_give_their_bytes() {
        assert_eq!(inflate(&STORED, 16).as_deref(), Some(&b"camel"[..]));
        assert_eq!(inflate(&FIXED, 16).as_deref(), Some(&b"camelcamel"[..]));
    }

    #[test]
    fn a_block_with_its_own_codes_gives_its_bytes() {
        assert_eq!(
            inflate(&DESCRIBED, DESCRIBED_TEXT.len()).as_deref(),
            Some(DESCRIBED_TEXT)
        );
    }

    #[test]
    fn more_than_allowed_or_a_cut_stream_gives_nothing() {
        assert_eq!(inflate(&FIXED, 9), None);
        assert_eq!(inflate(&STORED, 4), None);
        for length in 0..FIXED.len() - 4 {
            assert_eq!(inflate(&FIXED[..length], 16), None);
        }
    }
}
