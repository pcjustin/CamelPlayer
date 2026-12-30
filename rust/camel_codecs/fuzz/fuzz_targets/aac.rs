// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#![no_main]

use camel_codecs::{AacPackets, Format, Result, Source, open};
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
    let Some((file, target)) = data.split_last_chunk::<2>() else {
        return;
    };
    let Ok(mut packets) = AacPackets::open(Box::new(Bytes(file.to_vec()))) else {
        return;
    };
    let mut out = vec![0; 8192];
    let _ = packets.read(u16::from_le_bytes(*target).into(), &mut out);
    let _ = packets.estimated_frames();
    for packet in 0.. {
        if !matches!(packets.read(packet, &mut out), Ok(1..)) {
            break;
        }
    }
    let _ = packets.frames();
    let Ok(mut stream) = open(Box::new(Bytes(file.to_vec())), Format::Aac) else {
        return;
    };
    let mut out = vec![0.0; 1000 * stream.info().channels as usize];
    for _ in 0..2 {
        while let Ok(1..) = stream.read_float(&mut out) {
            assert!(out.iter().all(|sample| sample.is_finite()));
        }
        let _ = stream.seek(u64::from(u16::from_le_bytes(*target)));
    }
});
