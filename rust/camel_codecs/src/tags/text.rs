// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::utf8;

pub(super) fn latin1(bytes: &[u8]) -> String {
    bytes.iter().copied().map(char::from).collect()
}

pub(super) fn until_nul(bytes: &[u8]) -> &[u8] {
    &bytes[..bytes
        .iter()
        .position(|&byte| byte == 0)
        .unwrap_or(bytes.len())]
}

fn utf16(bytes: &[u8], big_endian: bool) -> String {
    let units = bytes.as_chunks::<2>().0.iter().map(|&pair| {
        if big_endian {
            u16::from_be_bytes(pair)
        } else {
            u16::from_le_bytes(pair)
        }
    });
    char::decode_utf16(units)
        .collect::<Result<String, _>>()
        .unwrap_or_default()
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Encoding {
    Latin1,
    Utf16,
    Utf16Be,
    Utf8,
}

pub(super) type ByteOrder = Option<bool>;

impl Encoding {
    pub(super) fn of(byte: u8) -> Self {
        match byte {
            0 => Self::Latin1,
            1 => Self::Utf16,
            2 => Self::Utf16Be,
            3 => Self::Utf8,
            _ => Self::Utf16Be,
        }
    }

    pub(super) fn terminator(self, bytes: &[u8]) -> Option<(usize, usize)> {
        if matches!(self, Self::Latin1 | Self::Utf8) {
            let end = bytes.iter().position(|&byte| byte == 0)?;
            Some((end, end + 1))
        } else {
            let pair = bytes
                .as_chunks::<2>()
                .0
                .iter()
                .position(|&pair| pair == [0, 0])?;
            Some((2 * pair, 2 * pair + 2))
        }
    }

    pub(super) fn pieces(self, mut bytes: &[u8]) -> Vec<&[u8]> {
        let mut pieces = Vec::new();
        while let Some((end, next)) = self.terminator(bytes) {
            pieces.push(&bytes[..end]);
            bytes = &bytes[next..];
        }
        pieces.push(bytes);
        pieces
    }

    pub(super) fn text(self, bytes: &[u8], order: &mut ByteOrder) -> String {
        match self {
            Self::Latin1 => latin1(bytes),
            Self::Utf8 => utf8(bytes),
            Self::Utf16Be => utf16(bytes, true),
            Self::Utf16 => {
                let (big_endian, rest) = match (bytes, *order) {
                    ([0xFF, 0xFE, rest @ ..], _) => (false, rest),
                    ([0xFE, 0xFF, rest @ ..], _) => (true, rest),
                    (_, Some(big_endian)) => (big_endian, bytes),
                    (_, None) => return String::new(),
                };
                *order = Some(big_endian);
                utf16(rest, big_endian)
            }
        }
    }

    pub(super) fn strings(self, bytes: &[u8], always: usize) -> Vec<String> {
        let mut order = None;
        self.pieces(bytes)
            .into_iter()
            .enumerate()
            .filter(|(place, piece)| *place < always || !piece.is_empty())
            .map(|(_, piece)| self.text(piece, &mut order))
            .collect()
    }
}
