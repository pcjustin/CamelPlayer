// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use std::ffi::c_void;

use crate::{CamelTrackSourceV1, ENGINE_E_DECODE, ENGINE_E_SEEK, ENGINE_E_SOURCE_IO};

// 1 was FFmpeg and is not used again.
pub const DECODER_SYMPHONIA: u32 = 2;
pub const DECODER_DR_FLAC: u32 = 3;
pub const DECODER_SNDFILE: u32 = 4;
pub const DECODER_DR_WAV: u32 = 5;
pub const DECODER_MPG123: u32 = 6;
// 7 and 9 were dr_mp3 and minimp3, removed, and are not used again.
pub const DECODER_DSD_NEXUS: u32 = 8;
pub const DECODER_CAMEL: u32 = 10;
/// Numbers from here on select a decoder the host registered at runtime; the Engine passes them through.
pub const DECODER_REGISTERED_BASE: u32 = 0x10000;

pub const HOST_OK: i32 = 0;
pub const HOST_E_IO: i32 = -1;
pub const HOST_E_FORMAT: i32 = -2;
pub const HOST_E_UNSUPPORTED: i32 = -3;
pub const HOST_E_DECODE: i32 = -4;
pub const HOST_E_SEEK: i32 = -5;

pub const FLAC_INTEGRITY_UNAVAILABLE: u32 = 0;
pub const FLAC_INTEGRITY_INCOMPLETE: u32 = 1;
pub const FLAC_INTEGRITY_VERIFIED: u32 = 2;
pub const FLAC_INTEGRITY_FAILED: u32 = 3;

pub const SAMPLE_ENCODING_INTEGER: u32 = 0;
pub const SAMPLE_ENCODING_FLOAT32: u32 = 1;
/// Raw DSD: one byte per channel per frame (eight samples, oldest in the MSB) in the low bits of each read value;
/// `sample_rate` counts these byte frames and `valid_bits` is 1.
pub const SAMPLE_ENCODING_DSD: u32 = 2;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct CamelSourceInfoV1 {
    pub struct_size: u32,
    pub abi_version: u32,
    pub sample_rate: u32,
    pub channel_count: u32,
    pub valid_bits: u32,
    /// SAMPLE_ENCODING_INTEGER, SAMPLE_ENCODING_FLOAT32 (lossy decoders: float32 bit patterns in the read buffer) or
    /// SAMPLE_ENCODING_DSD.
    pub sample_encoding: u32,
    pub total_frames: u64,
    pub has_md5: u32,
    /// WAVE speaker positions (SPEAKER_* bits) of the channels, in their order; 0 for the default of the count.
    pub channel_mask: u32,
    pub md5: [u8; 16],
}

pub type DecoderOpenV1 = unsafe extern "C" fn(
    context: *mut c_void,
    decoder_kind: u32,
    path_utf8: *const u8,
    path_length_bytes: u64,
    out_decoder: *mut *mut c_void,
    info: *mut CamelSourceInfoV1,
) -> i32;
pub type DecoderReadV1 = unsafe extern "C" fn(
    context: *mut c_void,
    decoder: *mut c_void,
    output: *mut i32,
    frames: u64,
    frames_read: *mut u64,
) -> i32;
pub type DecoderSeekV1 =
    unsafe extern "C" fn(context: *mut c_void, decoder: *mut c_void, frame: u64) -> i32;
pub type DecoderCloseV1 = unsafe extern "C" fn(context: *mut c_void, decoder: *mut c_void);
/// The source's length in frames as the decoder knows it now: 0 while it does not.
pub type DecoderLengthV1 =
    unsafe extern "C" fn(context: *mut c_void, decoder: *mut c_void, total_frames: *mut u64) -> i32;

/// Where damaged audio was given as silence so far, the first frame of each stretch, rising: `count` is how many there
/// are, of which the first `capacity` go to `out`.
pub type DecoderDamageV1 = unsafe extern "C" fn(
    context: *mut c_void,
    decoder: *mut c_void,
    out: *mut u64,
    capacity: u64,
    count: *mut u64,
) -> i32;

#[repr(C)]
pub struct CamelDecoderHostV1 {
    pub struct_size: u32,
    pub abi_version: u32,
    pub context: *mut c_void,
    pub open: Option<DecoderOpenV1>,
    pub read: Option<DecoderReadV1>,
    pub seek: Option<DecoderSeekV1>,
    pub close: Option<DecoderCloseV1>,
    /// Asked while a source opened without its length plays; None when no decoder learns one later.
    pub length: Option<DecoderLengthV1>,
    /// Asked after each read; None when no decoder tells where it found damage.
    pub damage: Option<DecoderDamageV1>,
}

#[derive(Clone, Copy)]
pub(crate) struct DecoderHost {
    context: usize,
    open: DecoderOpenV1,
    read: DecoderReadV1,
    seek: DecoderSeekV1,
    close: DecoderCloseV1,
    length: Option<DecoderLengthV1>,
    damage: Option<DecoderDamageV1>,
}

impl DecoderHost {
    pub(crate) unsafe fn from_abi(host: &CamelDecoderHostV1) -> Option<Self> {
        Some(Self {
            context: host.context as usize,
            open: host.open?,
            read: host.read?,
            seek: host.seek?,
            close: host.close?,
            length: host.length,
            damage: host.damage,
        })
    }

    fn context(self) -> *mut c_void {
        self.context as *mut c_void
    }
}

pub(crate) struct DecoderSource {
    decoder: usize,
    host: DecoderHost,
    pub(crate) info: CamelSourceInfoV1,
    position: u64,
    start_frame: u64,
    end_frame: Option<u64>,
    integrity_status: u32,
    full_coverage_possible: bool,
    /// Where the decoder gave silence for damage, the first frame of each stretch.
    pub(crate) damage: Vec<u64>,
    /// Set by the engine once the output format is known; turns decoded frames into device bytes.
    pub(crate) converter: Option<crate::convert::Converter>,
    /// The track's ReplayGain as a factor, 1 for none.
    pub(crate) gain: f64,
    /// The crossfade into this track in milliseconds; 0 follows gaplessly.
    pub(crate) crossfade_ms: u32,
    /// The track may be converted to the open device format without the conversion setting.
    pub(crate) convert: bool,
    /// Room reserved for the previous track's tail while it crossfades into this one.
    pub(crate) held: Vec<u8>,
}

pub(crate) fn is_decoder_kind(decoder_kind: u32) -> bool {
    matches!(
        decoder_kind,
        DECODER_SYMPHONIA
            | DECODER_DR_FLAC
            | DECODER_SNDFILE
            | DECODER_DR_WAV
            | DECODER_MPG123
            | DECODER_DSD_NEXUS
            | DECODER_CAMEL
    ) || decoder_kind >= DECODER_REGISTERED_BASE
}

impl DecoderSource {
    pub(crate) unsafe fn open(
        source: &CamelTrackSourceV1,
        decoder_kind: u32,
        host: DecoderHost,
    ) -> Result<Self, i32> {
        if !is_decoder_kind(decoder_kind)
            || source.path_utf8.is_null()
            || source.path_length_bytes == 0
            || source.path_length_bytes > 32_768
            || source.path_length_bytes > usize::MAX as u64
            || source.has_end_frame > 1
            || source.reserved != 0
            || !source.gain_db.is_finite()
            || source.crossfade_ms > crate::MAX_CROSSFADE_MS
            || source.flags & !crate::TRACK_CONVERT != 0
        {
            return Err(crate::ENGINE_E_INVALID_ARGUMENT);
        }

        let path_bytes =
            std::slice::from_raw_parts(source.path_utf8, source.path_length_bytes as usize);
        let path = std::str::from_utf8(path_bytes)
            .map_err(|_| crate::ENGINE_E_INVALID_ARGUMENT)?
            .to_owned();
        if path.as_bytes().contains(&0) {
            return Err(crate::ENGINE_E_INVALID_ARGUMENT);
        }

        let mut info = CamelSourceInfoV1 {
            struct_size: std::mem::size_of::<CamelSourceInfoV1>() as u32,
            abi_version: crate::ABI_VERSION,
            sample_rate: 0,
            channel_count: 0,
            valid_bits: 0,
            sample_encoding: SAMPLE_ENCODING_INTEGER,
            total_frames: 0,
            has_md5: 0,
            channel_mask: 0,
            md5: [0; 16],
        };
        let mut decoder = std::ptr::null_mut();
        let open_status = (host.open)(
            host.context(),
            decoder_kind,
            path.as_ptr(),
            path.len() as u64,
            &mut decoder,
            &mut info,
        );
        if open_status != HOST_OK {
            return Err(map_host_status(open_status));
        }
        if decoder.is_null()
            || info.abi_version != crate::ABI_VERSION
            || info.struct_size < std::mem::size_of::<CamelSourceInfoV1>() as u32
            || info.sample_rate == 0
            || info.channel_count == 0
            || info.channel_count > 32
            || info.sample_encoding > SAMPLE_ENCODING_DSD
            || (info.channel_mask != 0 && info.channel_mask.count_ones() != info.channel_count)
        {
            if !decoder.is_null() {
                (host.close)(host.context(), decoder);
            }
            return Err(crate::ENGINE_E_UNSUPPORTED_FORMAT);
        }
        let valid_bits = if info.sample_encoding == SAMPLE_ENCODING_DSD {
            info.valid_bits == 1
        } else {
            matches!(info.valid_bits, 16 | 24)
        };
        if !valid_bits {
            (host.close)(host.context(), decoder);
            return Err(crate::ENGINE_E_UNSUPPORTED_FORMAT);
        }
        if info.has_md5 > 1 {
            (host.close)(host.context(), decoder);
            return Err(crate::ENGINE_E_UNSUPPORTED_FORMAT);
        }

        let end_frame = if source.has_end_frame != 0 {
            if source.end_frame_exclusive <= source.start_frame
                || (info.total_frames != 0 && source.end_frame_exclusive > info.total_frames)
            {
                (host.close)(host.context(), decoder);
                return Err(crate::ENGINE_E_INVALID_ARGUMENT);
            }
            Some(source.end_frame_exclusive)
        } else {
            None
        };
        if info.total_frames != 0 && source.start_frame >= info.total_frames {
            (host.close)(host.context(), decoder);
            return Err(crate::ENGINE_E_SEEK);
        }
        if source.start_frame != 0 {
            let status = (host.seek)(host.context(), decoder, source.start_frame);
            if status != HOST_OK {
                (host.close)(host.context(), decoder);
                return Err(map_host_status(status));
            }
        }

        let full_coverage_possible = covers_whole(source.start_frame, end_frame, info.total_frames);

        Ok(Self {
            decoder: decoder as usize,
            host,
            info,
            position: source.start_frame,
            start_frame: source.start_frame,
            end_frame,
            integrity_status: unchecked_status(&info),
            damage: Vec::new(),
            full_coverage_possible,
            converter: None,
            gain: 10f64.powf(source.gain_db / 20.0),
            crossfade_ms: source.crossfade_ms,
            convert: source.flags & crate::TRACK_CONVERT != 0,
            held: Vec::new(),
        })
    }

    pub(crate) fn read(&mut self, output: &mut [i32], frame_capacity: u64) -> Result<u64, i32> {
        let capacity = frame_capacity.min(output.len() as u64 / u64::from(self.info.channel_count));
        let remaining = self
            .end_frame
            .map(|end| end.saturating_sub(self.position))
            .unwrap_or(u64::MAX);
        let frames = capacity.min(remaining);
        if frames == 0 {
            if self.full_coverage_possible
                && self.info.total_frames != 0
                && self.position == self.info.total_frames
            {
                let mut frames_read = 0;
                let status = unsafe {
                    (self.host.read)(
                        self.host.context(),
                        self.decoder as *mut c_void,
                        output.as_mut_ptr(),
                        1,
                        &mut frames_read,
                    )
                };
                self.learn_damage();
                if status != HOST_OK || frames_read != 0 {
                    self.integrity_status = FLAC_INTEGRITY_FAILED;
                    return Err(if status == HOST_OK {
                        crate::ENGINE_E_DECODE
                    } else {
                        map_host_status(status)
                    });
                }
                if self.integrity_status == FLAC_INTEGRITY_INCOMPLETE {
                    self.integrity_status = FLAC_INTEGRITY_VERIFIED;
                }
            }
            return Ok(0);
        }
        let mut frames_read = 0;
        let status = unsafe {
            (self.host.read)(
                self.host.context(),
                self.decoder as *mut c_void,
                output.as_mut_ptr(),
                frames,
                &mut frames_read,
            )
        };
        if status != HOST_OK {
            self.integrity_status = FLAC_INTEGRITY_FAILED;
            return Err(map_host_status(status));
        }
        if frames_read > frames {
            self.integrity_status = FLAC_INTEGRITY_FAILED;
            return Err(crate::ENGINE_E_DECODE);
        }
        self.learn_damage();
        if frames_read == 0 {
            self.learn_length();
            if self.info.total_frames != 0 && self.position != self.info.total_frames {
                self.integrity_status = FLAC_INTEGRITY_FAILED;
                return Err(crate::ENGINE_E_DECODE);
            }
            if self.full_coverage_possible && self.integrity_status == FLAC_INTEGRITY_INCOMPLETE {
                self.integrity_status = FLAC_INTEGRITY_VERIFIED;
            }
            return Ok(0);
        }
        let Some(position) = self.position.checked_add(frames_read) else {
            self.integrity_status = FLAC_INTEGRITY_FAILED;
            return Err(crate::ENGINE_E_DECODE);
        };
        self.position = position;
        self.learn_length();
        if self.info.total_frames != 0 && self.position > self.info.total_frames {
            self.integrity_status = FLAC_INTEGRITY_FAILED;
            return Err(crate::ENGINE_E_DECODE);
        }
        Ok(frames_read)
    }

    /// A decoder may open without the source's length and learn it while it plays, as mpg123 does from its scan of an
    /// MP3; from then on the length bounds reads and seeks like one known at open. A length short of the frames
    /// already read is not believed.
    // What the decoder gave as silence for damage; such a source cannot match its MD5.
    fn learn_damage(&mut self) {
        let Some(damage) = self.host.damage else {
            return;
        };
        let decoder = self.decoder as *mut c_void;
        let mut count = 0;
        if unsafe {
            damage(
                self.host.context(),
                decoder,
                std::ptr::null_mut(),
                0,
                &mut count,
            )
        } != HOST_OK
            || count == self.damage.len() as u64
        {
            return;
        }
        let mut found = vec![0; count.min(1 << 16) as usize];
        let status = unsafe {
            damage(
                self.host.context(),
                decoder,
                found.as_mut_ptr(),
                found.len() as u64,
                &mut count,
            )
        };
        if status == HOST_OK {
            found.truncate(count as usize);
            self.damage = found;
            if !self.damage.is_empty() && self.integrity_status != FLAC_INTEGRITY_UNAVAILABLE {
                self.integrity_status = FLAC_INTEGRITY_FAILED;
            }
        }
    }

    fn learn_length(&mut self) {
        if self.info.total_frames != 0 {
            return;
        }
        let Some(length) = self.host.length else {
            return;
        };
        let mut total = 0;
        let status =
            unsafe { length(self.host.context(), self.decoder as *mut c_void, &mut total) };
        if status == HOST_OK
            && total >= self.position
            && self.end_frame.is_none_or(|end| end <= total)
        {
            self.info.total_frames = total;
        }
    }

    pub(crate) fn can_seek(&self, frame: u64) -> bool {
        frame >= self.start_frame
            && !self.end_frame.is_some_and(|end| frame >= end)
            && (self.info.total_frames == 0 || frame < self.info.total_frames)
    }

    pub(crate) fn seek(&mut self, frame: u64) -> Result<(), i32> {
        if !self.can_seek(frame) {
            return Err(crate::ENGINE_E_SEEK);
        }
        let status =
            unsafe { (self.host.seek)(self.host.context(), self.decoder as *mut c_void, frame) };
        if status != HOST_OK {
            return Err(map_host_status(status));
        }
        self.position = frame;
        self.full_coverage_possible = covers_whole(frame, self.end_frame, self.info.total_frames);
        if !matches!(
            self.integrity_status,
            FLAC_INTEGRITY_VERIFIED | FLAC_INTEGRITY_FAILED
        ) {
            self.integrity_status = unchecked_status(&self.info);
        }
        Ok(())
    }

    pub(crate) fn position(&self) -> u64 {
        self.position
    }

    pub(crate) fn start_frame(&self) -> u64 {
        self.start_frame
    }

    /// Frames left to read before the track's end, or 0 when its length is unknown.
    pub(crate) fn remaining_frames(&self) -> u64 {
        match self.end_frame {
            Some(end) => end.saturating_sub(self.position),
            None => self.info.total_frames.saturating_sub(self.position),
        }
    }

    pub(crate) fn integrity_status(&self) -> u32 {
        self.integrity_status
    }

    pub(crate) fn has_reference_md5(&self) -> bool {
        has_reference_md5(&self.info)
    }
}

// The source declares an MD5 of its whole decoded audio, and it is not all zeros.
fn has_reference_md5(info: &CamelSourceInfoV1) -> bool {
    info.has_md5 != 0 && info.md5.iter().any(|byte| *byte != 0)
}

// A source not yet checked: its MD5 waits for a whole decode, or there is none to check.
fn unchecked_status(info: &CamelSourceInfoV1) -> u32 {
    if has_reference_md5(info) {
        FLAC_INTEGRITY_INCOMPLETE
    } else {
        FLAC_INTEGRITY_UNAVAILABLE
    }
}

// Decoding from `from` reaches every frame of the file: from its start to its end, or to an end it is known to have.
fn covers_whole(from: u64, end_frame: Option<u64>, total_frames: u64) -> bool {
    from == 0 && (end_frame.is_none() || total_frames != 0 && end_frame == Some(total_frames))
}

impl Drop for DecoderSource {
    fn drop(&mut self) {
        unsafe { (self.host.close)(self.host.context(), self.decoder as *mut c_void) }
    }
}

fn map_host_status(status: i32) -> i32 {
    match status {
        HOST_E_IO => ENGINE_E_SOURCE_IO,
        HOST_E_FORMAT | HOST_E_UNSUPPORTED => crate::ENGINE_E_UNSUPPORTED_FORMAT,
        HOST_E_DECODE => ENGINE_E_DECODE,
        HOST_E_SEEK => ENGINE_E_SEEK,
        _ => ENGINE_E_DECODE,
    }
}

const _: () = assert!(std::mem::size_of::<CamelSourceInfoV1>() == 56);
const _: () = assert!(std::mem::size_of::<CamelDecoderHostV1>() == 64);

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn accepts_built_in_and_registered_decoder_numbers_only() {
        for kind in 1..=DECODER_CAMEL {
            assert_eq!(is_decoder_kind(kind), ![1, 7, 9].contains(&kind), "{kind}");
        }
        for kind in [
            DECODER_REGISTERED_BASE,
            DECODER_REGISTERED_BASE + 7,
            u32::MAX,
        ] {
            assert!(is_decoder_kind(kind), "{kind}");
        }
        for kind in [0, DECODER_CAMEL + 1, DECODER_REGISTERED_BASE - 1] {
            assert!(!is_decoder_kind(kind), "{kind}");
        }
    }
}
