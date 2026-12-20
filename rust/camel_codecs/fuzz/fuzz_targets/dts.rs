// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#![no_main]

use camel_codecs::dts::{Decoder, find_sync, frame_info};
use libfuzzer_sys::fuzz_target;
use sancov_bounds as _;

// DTS frames in any packing, as the DTS stage hands them on: each frame found, measured and decoded in turn.
fuzz_target!(|data: &[u8]| {
    let mut decoder = Decoder::new();
    let mut at = 0;
    while let Some((start, _)) = find_sync(data, at) {
        let _ = decoder.decode(&data[start..]);
        at = start + frame_info(&data[start..]).map_or(2, |f| f.container_bytes.max(2));
    }
});
