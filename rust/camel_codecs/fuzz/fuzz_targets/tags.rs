// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#![no_main]

use camel_codecs::{Format, Result, Source, tags};
use libfuzzer_sys::fuzz_target;
use sancov_bounds as _;

struct Bytes(Vec<u8>);

impl Source for Bytes {
    fn size(&self) -> u64 {
        self.0.len() as u64
    }

    fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
        let rest = &self.0[self.0.len().min(offset as usize)..];
        let count = rest.len().min(out.len());
        out[..count].copy_from_slice(&rest[..count]);
        Ok(count)
    }
}

fuzz_target!(|data: &[u8]| {
    for format in [
        Format::Flac,
        Format::Alac,
        Format::Wav,
        Format::Aiff,
        Format::Aac,
        Format::Mp3,
        Format::Dsd,
        Format::Ape,
    ] {
        if let Ok(Some(read)) = tags::read(Box::new(Bytes(data.to_vec())), format, true) {
            let _ = read.to_bytes();
        }
    }
});
