// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! Streaming sample-rate conversion through libsoxr (docs/Plan.md §5.2), on interleaved 64-bit float frames.

use std::ffi::{c_char, c_uint, c_ulong, c_void};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::{PoisonError, RwLock};

use crate::{ENGINE_E_INVALID_ARGUMENT, ENGINE_E_PANIC, ENGINE_E_UNSUPPORTED_FORMAT, ENGINE_OK};

// soxr's resamplers share one table for their transforms, which making a resampler may move to a longer one; soxr
// guards it only when built with OpenMP. Making one excludes the others, and running them does not.
static TRANSFORM_TABLE: RwLock<()> = RwLock::new(());

#[repr(C)]
#[derive(Clone, Copy)]
struct SoxrIoSpec {
    itype: c_uint,
    otype: c_uint,
    scale: f64,
    e: *mut c_void,
    flags: c_ulong,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct SoxrQualitySpec {
    precision: f64,
    phase_response: f64,
    passband_end: f64,
    stopband_begin: f64,
    e: *mut c_void,
    flags: c_ulong,
}

const SOXR_FLOAT64_I: c_uint = 1;

extern "C" {
    fn soxr_create(
        input_rate: f64,
        output_rate: f64,
        num_channels: c_uint,
        error: *mut *const c_char,
        io_spec: *const SoxrIoSpec,
        quality_spec: *const SoxrQualitySpec,
        runtime_spec: *const c_void,
    ) -> *mut c_void;
    fn soxr_process(
        resampler: *mut c_void,
        input: *const c_void,
        ilen: usize,
        idone: *mut usize,
        output: *mut c_void,
        olen: usize,
        odone: *mut usize,
    ) -> *const c_char;
    fn soxr_delete(resampler: *mut c_void);
    fn soxr_quality_spec(recipe: c_ulong, flags: c_ulong) -> SoxrQualitySpec;
    fn soxr_io_spec(itype: c_uint, otype: c_uint) -> SoxrIoSpec;
}

/// soxr recipes behind the quick / high / very high setting, in the low four bits of the configured quality.
pub const QUALITY_QUICK: u32 = 0;
pub const QUALITY_HIGH: u32 = 1;
pub const QUALITY_VERY_HIGH: u32 = 2;
/// The filter's phase and passband, ORed into the quality; linear phase and the standard passband are 0.
pub const PHASE_INTERMEDIATE: u32 = 0x10;
pub const PHASE_MINIMUM: u32 = 0x20;
pub const PASSBAND_STEEP: u32 = 0x40;
pub const PASSBAND_GENTLE: u32 = 0x80;

const SOXR_INTERMEDIATE_PHASE: c_ulong = 0x10;
const SOXR_MINIMUM_PHASE: c_ulong = 0x30;
const SOXR_STEEP_FILTER: c_ulong = 0x40;

// The quality spec of a configured quality. Gentle has three times the standard transition band below Nyquist, as
// steep has a fifth of it in soxr.
fn quality_spec(quality: u32) -> SoxrQualitySpec {
    let mut recipe: c_ulong = match quality & 0xF {
        QUALITY_QUICK => 0,     // SOXR_QQ
        QUALITY_VERY_HIGH => 6, // SOXR_VHQ
        _ => 4,                 // SOXR_HQ
    };
    if quality & PHASE_MINIMUM != 0 {
        recipe |= SOXR_MINIMUM_PHASE;
    } else if quality & PHASE_INTERMEDIATE != 0 {
        recipe |= SOXR_INTERMEDIATE_PHASE;
    }
    if quality & PASSBAND_STEEP != 0 {
        recipe |= SOXR_STEEP_FILTER;
    }
    let mut spec = unsafe { soxr_quality_spec(recipe, 0) };
    if quality & PASSBAND_GENTLE != 0 && quality & PASSBAND_STEEP == 0 {
        spec.passband_end = 1.0 - 3.0 * (1.0 - spec.passband_end);
    }
    spec
}

pub(crate) struct Resampler {
    handle: *mut c_void,
    channels: usize,
    ratio: f64,
}

// The handle is only used by the decode worker that owns the source.
unsafe impl Send for Resampler {}

impl Resampler {
    pub(crate) fn new(
        input_rate: u32,
        output_rate: u32,
        channels: usize,
        quality: u32,
    ) -> Option<Self> {
        let mut error: *const c_char = std::ptr::null();
        let quality = quality_spec(quality);
        let table = TRANSFORM_TABLE
            .write()
            .unwrap_or_else(PoisonError::into_inner);
        let handle = unsafe {
            let io = soxr_io_spec(SOXR_FLOAT64_I, SOXR_FLOAT64_I);
            soxr_create(
                f64::from(input_rate),
                f64::from(output_rate),
                channels as c_uint,
                &mut error,
                &io,
                &quality,
                std::ptr::null(),
            )
        };
        drop(table);
        if handle.is_null() || !error.is_null() {
            if !handle.is_null() {
                unsafe { soxr_delete(handle) };
            }
            return None;
        }
        Some(Self {
            handle,
            channels,
            ratio: f64::from(output_rate) / f64::from(input_rate),
        })
    }

    /// Output frames per input frame.
    pub(crate) fn ratio(&self) -> f64 {
        self.ratio
    }

    /// Output frames that `input_frames` can produce, with room for the filter's buffered tail.
    pub(crate) fn output_capacity(&self, input_frames: usize) -> usize {
        (input_frames as f64 * self.ratio).ceil() as usize + 1024
    }

    /// Resamples `input` (interleaved frames) and appends the output to `output`. An empty `input` gives nothing and
    /// leaves the stream as it was; `flush` ends it.
    pub(crate) fn process(&mut self, input: &[f64], output: &mut Vec<f64>) -> Result<(), ()> {
        if input.is_empty() {
            return Ok(());
        }
        self.run(input, output)
    }

    /// Ends the stream and appends the remaining output to `output`.
    pub(crate) fn flush(&mut self, output: &mut Vec<f64>) -> Result<(), ()> {
        self.run(&[], output)
    }

    // soxr reads a null input as the end of the stream, after which it only flushes.
    fn run(&mut self, input: &[f64], output: &mut Vec<f64>) -> Result<(), ()> {
        let end = input.is_empty();
        let mut offset = 0;
        loop {
            let remaining = (input.len() - offset) / self.channels;
            let capacity = self.output_capacity(remaining.max(1));
            let start = output.len();
            output.resize(start + capacity * self.channels, 0.0);
            let (mut used, mut produced) = (0usize, 0usize);
            let table = TRANSFORM_TABLE
                .read()
                .unwrap_or_else(PoisonError::into_inner);
            let error = unsafe {
                soxr_process(
                    self.handle,
                    if end {
                        std::ptr::null()
                    } else {
                        input[offset..].as_ptr().cast()
                    },
                    remaining,
                    &mut used,
                    output[start..].as_mut_ptr().cast(),
                    capacity,
                    &mut produced,
                )
            };
            drop(table);
            output.truncate(start + produced * self.channels);
            if !error.is_null() {
                return Err(());
            }
            offset += used * self.channels;
            // Input is consumed once the resampler takes it; a flush continues until nothing more comes out.
            if (!end && offset >= input.len()) || (end && produced == 0) {
                return Ok(());
            }
        }
    }
}

impl Drop for Resampler {
    fn drop(&mut self) {
        unsafe { soxr_delete(self.handle) };
    }
}

/// Resamples a whole signal of `frames` interleaved frames at the very high quality into `output`, which holds
/// `capacity` frames; what does not fit is left out. `produced` receives the frames written.
///
/// # Safety
/// `input` holds `frames` and `output` `capacity` frames of `channels` values.
#[no_mangle]
pub unsafe extern "C" fn camel_resample_v1(
    input: *const f64,
    frames: usize,
    channels: u32,
    input_rate: u32,
    output_rate: u32,
    output: *mut f64,
    capacity: usize,
    produced: *mut usize,
) -> i32 {
    if input.is_null() || output.is_null() || produced.is_null() || frames == 0 || channels == 0 {
        return ENGINE_E_INVALID_ARGUMENT;
    }
    let channels = channels as usize;
    let input = std::slice::from_raw_parts(input, frames * channels);
    let resampled = catch_unwind(AssertUnwindSafe(|| {
        let mut resampler = Resampler::new(input_rate, output_rate, channels, QUALITY_VERY_HIGH)?;
        let mut resampled = Vec::new();
        resampler.process(input, &mut resampled).ok()?;
        resampler.flush(&mut resampled).ok()?;
        Some(resampled)
    }));
    match resampled {
        Ok(Some(resampled)) => {
            let written = capacity.min(resampled.len() / channels);
            std::ptr::copy_nonoverlapping(resampled.as_ptr(), output, written * channels);
            *produced = written;
            ENGINE_OK
        }
        Ok(None) => ENGINE_E_UNSUPPORTED_FORMAT,
        Err(_) => ENGINE_E_PANIC,
    }
}

#[cfg(test)]
mod tests {
    use super::{
        quality_spec, Resampler, PASSBAND_GENTLE, PASSBAND_STEEP, PHASE_INTERMEDIATE,
        PHASE_MINIMUM, QUALITY_HIGH, QUALITY_VERY_HIGH,
    };

    #[test]
    fn each_phase_and_passband_reaches_the_quality_spec() {
        for quality in [QUALITY_HIGH, QUALITY_VERY_HIGH] {
            assert_eq!(quality_spec(quality).phase_response, 50.0);
            assert_eq!(
                quality_spec(quality | PHASE_INTERMEDIATE).phase_response,
                25.0
            );
            assert_eq!(quality_spec(quality | PHASE_MINIMUM).phase_response, 0.0);
            let standard = quality_spec(quality).passband_end;
            let steep = quality_spec(quality | PASSBAND_STEEP).passband_end;
            let gentle = quality_spec(quality | PASSBAND_GENTLE).passband_end;
            assert!(
                gentle < standard && standard < steep,
                "{gentle} {standard} {steep}"
            );
            assert!((1.0 - gentle - 3.0 * (1.0 - standard)).abs() < 1e-12);
            assert_eq!(
                quality_spec(quality).precision,
                quality_spec(quality | PASSBAND_GENTLE).precision
            );
        }
    }

    // A linear-phase filter rings before an impulse as long as after it; a minimum-phase one hardly before it.
    #[test]
    fn a_minimum_phase_filter_rings_less_before_an_impulse() {
        let ringing_before = |quality: u32| {
            let mut resampler = Resampler::new(44_100, 96_000, 1, quality).unwrap();
            let mut input = vec![0.0; 8192];
            input[4096] = 1.0;
            let mut output = Vec::new();
            resampler.process(&input, &mut output).unwrap();
            resampler.flush(&mut output).unwrap();
            let peak = output
                .iter()
                .enumerate()
                .fold(
                    (0, 0.0),
                    |best, (i, v)| if v.abs() > best.1 { (i, v.abs()) } else { best },
                )
                .0;
            let level = output[peak].abs();
            let onset = output.iter().position(|v| v.abs() > level * 1e-3).unwrap();
            peak - onset
        };
        let linear = ringing_before(QUALITY_HIGH);
        let intermediate = ringing_before(QUALITY_HIGH | PHASE_INTERMEDIATE);
        let minimum = ringing_before(QUALITY_HIGH | PHASE_MINIMUM);
        assert!(
            minimum < intermediate && intermediate < linear,
            "{minimum} {intermediate} {linear}"
        );
    }

    fn tone(frames: usize, start: usize) -> Vec<f64> {
        (start..start + frames)
            .flat_map(|i| {
                let value = (i as f64 * 0.05).sin() * 0.5;
                [value, -value]
            })
            .collect()
    }

    // The DSD-to-PCM path passes an empty block when the decimator has no frame for a short one: the stream goes on as
    // it was, and only the real end flushes it.
    #[test]
    fn an_empty_block_mid_stream_leaves_the_stream_as_it_was() {
        let mut whole = Resampler::new(176_400, 88_200, 2, QUALITY_HIGH).unwrap();
        let mut gapped = Resampler::new(176_400, 88_200, 2, QUALITY_HIGH).unwrap();
        let (mut expected, mut got) = (Vec::new(), Vec::new());
        for block in 0..8 {
            let input = tone(1000, block * 1000);
            whole.process(&input, &mut expected).unwrap();
            let before = got.len();
            gapped.process(&input, &mut got).unwrap();
            if block == 3 {
                let at = got.len();
                gapped.process(&[], &mut got).unwrap();
                assert_eq!(got.len(), at, "an empty block gives no output");
                assert!(got.len() > before);
            }
        }
        whole.flush(&mut expected).unwrap();
        gapped.flush(&mut got).unwrap();
        assert_eq!(got.len(), expected.len());
        let worst = got
            .iter()
            .zip(&expected)
            .map(|(a, b)| (a - b).abs())
            .fold(0.0, f64::max);
        assert!(worst < 1e-12, "differs by {worst}");
    }

    // soxr keeps one table for the transforms of every resampler, and a longer transform moves it.
    #[test]
    fn resamplers_are_made_while_others_run() {
        let input: Vec<f64> = (0..20_000).map(|i| (f64::from(i) * 0.05).sin()).collect();
        let input = &input;
        let resampled = |quality: u32, output_rate: u32| {
            let mut resampler = Resampler::new(44_100, output_rate, 1, quality).unwrap();
            let mut output = Vec::new();
            resampler.process(&input, &mut output).unwrap();
            resampler.flush(&mut output).unwrap();
            output
        };
        let jobs: Vec<_> = [QUALITY_HIGH, QUALITY_VERY_HIGH]
            .into_iter()
            .flat_map(|quality| [0, PHASE_MINIMUM, PASSBAND_STEEP].map(|shape| quality | shape))
            .flat_map(|quality| [48_000, 96_000, 192_000].map(|rate| (quality, rate)))
            .collect();
        let together: Vec<_> = std::thread::scope(|scope| {
            let threads: Vec<_> = jobs
                .iter()
                .map(|&(quality, rate)| scope.spawn(move || resampled(quality, rate)))
                .collect();
            threads.into_iter().map(|t| t.join().unwrap()).collect()
        });
        for (&(quality, rate), output) in jobs.iter().zip(together) {
            let alone = resampled(quality, rate);
            assert_eq!(alone.len(), output.len());
            assert!(alone.iter().zip(&output).all(|(a, b)| (a - b).abs() < 1e-5));
        }
    }
}
