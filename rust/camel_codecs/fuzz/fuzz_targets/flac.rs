// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#![no_main]

use camel_codecs::{Format, Result, Source, open};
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

// FLAC: a decode, a seek to where the last bytes say, and a decode from there.
fuzz_target!(|data: &[u8]| {
    let Some((file, target)) = data.split_last_chunk::<2>() else {
        return;
    };
    let Ok(mut stream) = open(Box::new(Bytes(file.to_vec())), Format::Flac) else {
        return;
    };
    let mut out = vec![0; 4096 * stream.info().channels as usize];
    for _ in 0..2 {
        // A few bytes may stand for hours of silence.
        for _ in 0..64 {
            if !matches!(stream.read(&mut out), Ok(1..)) {
                break;
            }
        }
        let _ = stream.seek(u64::from(u16::from_le_bytes(*target)));
    }
});
