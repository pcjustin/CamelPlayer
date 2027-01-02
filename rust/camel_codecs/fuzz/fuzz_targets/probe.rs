// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#![no_main]

use camel_codecs::{Result, Source, headers, probe};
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
    let _ = probe(Box::new(Bytes(data.to_vec())));
    let source = || Box::new(Bytes(data.to_vec()));
    let _ = headers::xing_frames(source());
    let _ = headers::vbri_samples(source());
    let _ = headers::headerless_samples(source());
    let _ = headers::mp4_encoder_trim(source(), 44_100);
    let _ = headers::flac_stream_info(source());
});
