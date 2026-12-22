// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// C ABI of rust/camel_codecs, which allows no unsafe code. Keep in sync with codecs_abi.h.

use std::ffi::{c_char, c_void, CStr};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::{mem, ptr, slice};

use camel_codecs::{
    open, probe, AacPackets, Encoding, Error, Format, Impulse, Refused, Result, Source, Stream,
    StreamInfo,
};

const CODEC_OK: i32 = 0;
const CODEC_E_IO: i32 = -1;
const CODEC_E_CANCELLED: i32 = -2;
const CODEC_E_UNSUPPORTED: i32 = -3;
const CODEC_E_CORRUPT: i32 = -4;
const CODEC_E_PAST_END: i32 = -5;
const CODEC_E_ARG: i32 = -6;
const CODEC_E_PANIC: i32 = -7;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct CodecSource {
    context: *mut c_void,
    size: u64,
    read_at: Option<unsafe extern "C" fn(*mut c_void, u64, *mut u8, usize) -> i64>,
}

#[repr(C)]
pub struct CodecInfo {
    /// Set by the caller to the size it allocated.
    struct_size: u32,
    sample_rate: u32,
    channels: u32,
    bits_per_sample: u32,
    encoding: u32,
    channel_mask: u32,
    total_frames: u64,
    has_md5: u32,
    md5: [u8; 16],
}

pub struct CodecStream {
    /// None once a panic left it in an unknown state.
    stream: Option<Box<dyn Stream>>,
    channels: usize,
}

struct CallerSource(CodecSource);

// SAFETY: the caller lets any thread read, one at a time (codecs_abi.h).
unsafe impl Send for CallerSource {}

impl Source for CallerSource {
    fn size(&self) -> u64 {
        self.0.size
    }

    fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
        let Some(read_at) = self.0.read_at else {
            return Err(Error::Io);
        };
        // SAFETY: `out` is writable for its length, and the caller keeps `context` until codec_close.
        let got = unsafe { read_at(self.0.context, offset, out.as_mut_ptr(), out.len()) };
        match usize::try_from(got) {
            Ok(got) if got <= out.len() => Ok(got),
            _ if got == i64::from(CODEC_E_CANCELLED) => Err(Error::Cancelled),
            _ => Err(Error::Io),
        }
    }
}

// A format's number in codecs_abi.h is its place here, from 1.
const FORMATS: [Format; 9] = [
    Format::Flac,
    Format::Alac,
    Format::Wav,
    Format::Aiff,
    Format::Mp3,
    Format::Dsd,
    Format::Dts,
    Format::Adpcm,
    Format::Aac,
];

fn format_of(number: u32) -> Option<Format> {
    let at = usize::try_from(number).ok()?.checked_sub(1)?;
    FORMATS.get(at).copied()
}

fn describe(error: Error) -> (i32, &'static CStr) {
    match error {
        Error::Io => (CODEC_E_IO, c"the file cannot be read"),
        Error::Cancelled => (CODEC_E_CANCELLED, c"cancelled"),
        Error::Unsupported(why) => (CODEC_E_UNSUPPORTED, why),
        Error::Corrupt(why) => (CODEC_E_CORRUPT, why),
        Error::PastEnd => (CODEC_E_PAST_END, c"past the end"),
    }
}

unsafe fn answer(
    result: std::result::Result<(), (i32, &'static CStr)>,
    why: *mut *const c_char,
) -> i32 {
    let (code, text) = result.err().unwrap_or((CODEC_OK, c""));
    if !why.is_null() {
        *why = text.as_ptr();
    }
    code
}

// Runs `work` on the stream, which a panic ends.
unsafe fn on_stream(
    stream: *mut CodecStream,
    why: *mut *const c_char,
    work: impl FnOnce(&mut dyn Stream, usize) -> std::result::Result<(), (i32, &'static CStr)>,
) -> i32 {
    let Some(opened) = stream.as_mut() else {
        return answer(Err((CODEC_E_ARG, c"no stream")), why);
    };
    let Some(decoder) = opened.stream.as_deref_mut() else {
        return answer(Err((CODEC_E_PANIC, c"the decoder failed earlier")), why);
    };
    let channels = opened.channels;
    let result = catch_unwind(AssertUnwindSafe(|| work(decoder, channels)));
    let result = result.unwrap_or_else(|_| {
        let broken = opened.stream.take();
        let _ = catch_unwind(AssertUnwindSafe(|| drop(broken)));
        Err((CODEC_E_PANIC, c"the decoder failed"))
    });
    answer(result, why)
}

unsafe fn read_into<T>(
    stream: *mut CodecStream,
    out: *mut T,
    frames: usize,
    got: *mut usize,
    why: *mut *const c_char,
    read: impl FnOnce(&mut dyn Stream, &mut [T]) -> Result<usize>,
) -> i32 {
    if out.is_null() || got.is_null() {
        return answer(Err((CODEC_E_ARG, c"no buffer")), why);
    }
    *got = 0;
    on_stream(stream, why, |decoder, channels| {
        let samples = frames
            .checked_mul(channels)
            .filter(|&n| n <= isize::MAX as usize / mem::size_of::<T>())
            .ok_or((CODEC_E_ARG, c"too many frames"))?;
        if samples > 0 {
            *got = read(decoder, slice::from_raw_parts_mut(out, samples)).map_err(describe)?;
        }
        Ok(())
    })
}

unsafe fn describe_stream(found: &StreamInfo, info: *mut CodecInfo) {
    *info = CodecInfo {
        struct_size: mem::size_of::<CodecInfo>() as u32,
        sample_rate: found.sample_rate,
        channels: found.channels,
        bits_per_sample: found.bits_per_sample,
        encoding: match found.encoding {
            Encoding::Integer => 0,
            Encoding::Float => 1,
            Encoding::Dsd => 2,
        },
        channel_mask: found.channel_mask,
        total_frames: found.frames.unwrap_or(u64::MAX),
        has_md5: found.md5.is_some().into(),
        md5: found.md5.unwrap_or_default(),
    };
}

/// # Safety
/// `source` points to a `CodecSource` as codecs_abi.h describes it, or is null, `format` to a writable place, and `why`
/// to `why_size` bytes.
#[no_mangle]
pub unsafe extern "C" fn codec_probe(
    source: *const CodecSource,
    format: *mut u32,
    why: *mut c_char,
    why_size: usize,
) -> i32 {
    let (Some(source), false) = (source.as_ref(), format.is_null()) else {
        return CODEC_E_ARG;
    };
    *format = 0;
    let source = CallerSource(*source);
    let (code, text) = match catch_unwind(AssertUnwindSafe(|| probe(Box::new(source)))) {
        Ok(Ok(found)) => {
            *format = found
                .and_then(|found| FORMATS.iter().position(|&format| format == found))
                .map_or(0, |at| at as u32 + 1);
            (CODEC_OK, String::new())
        }
        Ok(Err(Refused::Unsupported(text))) => (CODEC_E_UNSUPPORTED, text),
        Ok(Err(Refused::Read(error))) => {
            let (code, text) = describe(error);
            (code, text.to_string_lossy().into_owned())
        }
        Err(_) => (CODEC_E_PANIC, "the format probe failed".to_owned()),
    };
    if !why.is_null() && why_size > 0 {
        let length = text.len().min(why_size - 1);
        ptr::copy_nonoverlapping(text.as_ptr(), why.cast(), length);
        *why.add(length) = 0;
    }
    code
}

/// # Safety
/// `source` points to a `CodecSource` as codecs_abi.h describes it, `stream` and `info` to writable places, and `why` to
/// one or is null.
#[no_mangle]
pub unsafe extern "C" fn codec_open(
    source: *const CodecSource,
    format: u32,
    stream: *mut *mut CodecStream,
    info: *mut CodecInfo,
    why: *mut *const c_char,
) -> i32 {
    let (Some(source), Some(format)) = (source.as_ref(), format_of(format)) else {
        return answer(Err((CODEC_E_ARG, c"no source or an unknown format")), why);
    };
    if stream.is_null()
        || info.is_null()
        || (*info).struct_size < mem::size_of::<CodecInfo>() as u32
    {
        return answer(Err((CODEC_E_ARG, c"no place for the stream")), why);
    }
    *stream = ptr::null_mut();
    let source = CallerSource(*source);
    let opened = catch_unwind(AssertUnwindSafe(|| {
        let decoder = open(Box::new(source), format).map_err(describe)?;
        describe_stream(decoder.info(), info);
        *stream = Box::into_raw(Box::new(CodecStream {
            channels: decoder.info().channels as usize,
            stream: Some(decoder),
        }));
        Ok(())
    }));
    answer(
        opened.unwrap_or(Err((CODEC_E_PANIC, c"the decoder failed"))),
        why,
    )
}

/// # Safety
/// `stream` comes from `codec_open` and is not used afterwards, or is null.
#[no_mangle]
pub unsafe extern "C" fn codec_close(stream: *mut CodecStream) {
    if !stream.is_null() {
        let _ = catch_unwind(AssertUnwindSafe(|| drop(Box::from_raw(stream))));
    }
}

/// # Safety
/// `stream` comes from `codec_open`, or is null; `out` holds `frames` whole frames, and `got` and `why` are writable, or
/// null for `why`.
#[no_mangle]
pub unsafe extern "C" fn codec_read(
    stream: *mut CodecStream,
    out: *mut i32,
    frames: usize,
    got: *mut usize,
    why: *mut *const c_char,
) -> i32 {
    read_into(stream, out, frames, got, why, |decoder, out| {
        decoder.read(out)
    })
}

/// # Safety
/// As `codec_read`.
#[no_mangle]
pub unsafe extern "C" fn codec_read_float(
    stream: *mut CodecStream,
    out: *mut f32,
    frames: usize,
    got: *mut usize,
    why: *mut *const c_char,
) -> i32 {
    read_into(stream, out, frames, got, why, |decoder, out| {
        decoder.read_float(out)
    })
}

/// # Safety
/// `stream` comes from `codec_open`, or is null, and `why` is writable or null.
#[no_mangle]
pub unsafe extern "C" fn codec_seek(
    stream: *mut CodecStream,
    frame: u64,
    why: *mut *const c_char,
) -> i32 {
    on_stream(stream, why, |decoder, _| {
        decoder.seek(frame).map_err(describe)
    })
}

/// # Safety
/// `stream` comes from `codec_open`, or is null; `out` holds `capacity` places, or is null with none, and `count` is
/// writable.
#[no_mangle]
pub unsafe extern "C" fn codec_damage(
    stream: *mut CodecStream,
    out: *mut u64,
    capacity: usize,
    count: *mut usize,
) -> i32 {
    if count.is_null() || (out.is_null() && capacity > 0) {
        return CODEC_E_ARG;
    }
    *count = 0;
    on_stream(stream, ptr::null_mut(), |decoder, _| {
        let damage = decoder.damage();
        *count = damage.len();
        let given = damage.len().min(capacity);
        if given > 0 {
            slice::from_raw_parts_mut(out, given).copy_from_slice(&damage[..given]);
        }
        Ok(())
    })
}

/// # Safety
/// `source` points to a `CodecSource` as codecs_abi.h describes it, or is null, `info`, `got` and `why` to writable
/// places, the last or null, and `out` to `samples` samples, or is null.
#[no_mangle]
pub unsafe extern "C" fn codec_impulse(
    source: *const CodecSource,
    info: *mut CodecInfo,
    out: *mut f64,
    samples: usize,
    got: *mut usize,
    why: *mut *const c_char,
) -> i32 {
    let Some(source) = source.as_ref() else {
        return answer(Err((CODEC_E_ARG, c"no source")), why);
    };
    if info.is_null()
        || got.is_null()
        || (*info).struct_size < mem::size_of::<CodecInfo>() as u32
        || samples > isize::MAX as usize / mem::size_of::<f64>()
    {
        return answer(Err((CODEC_E_ARG, c"no place for the response")), why);
    }
    *got = 0;
    let source = CallerSource(*source);
    let read = catch_unwind(AssertUnwindSafe(|| {
        let mut impulse = Impulse::open(Box::new(source)).map_err(describe)?;
        describe_stream(&impulse.info(), info);
        if !out.is_null() {
            let out = slice::from_raw_parts_mut(out, samples);
            *got = impulse.read(out).map_err(describe)?;
        }
        Ok(())
    }));
    answer(
        read.unwrap_or(Err((CODEC_E_PANIC, c"the reader failed"))),
        why,
    )
}

#[repr(C)]
pub struct CodecPacketsInfo {
    /// Set by the caller to the size it allocated.
    struct_size: u32,
    sample_rate: u32,
    channels: u32,
    config_size: u32,
    config: [u8; 64],
    total_frames: u64,
    estimated_frames: u64,
}

pub struct CodecPackets(Option<AacPackets>);

/// # Safety
/// `source` points to a `CodecSource` as codecs_abi.h describes it, or is null, `packets` and `info` to writable places,
/// or are null, and `why` to one or is null.
#[no_mangle]
pub unsafe extern "C" fn codec_packets_open(
    source: *const CodecSource,
    packets: *mut *mut CodecPackets,
    info: *mut CodecPacketsInfo,
    why: *mut *const c_char,
) -> i32 {
    let Some(source) = source.as_ref() else {
        return answer(Err((CODEC_E_ARG, c"no source")), why);
    };
    if packets.is_null()
        || info.is_null()
        || (*info).struct_size < mem::size_of::<CodecPacketsInfo>() as u32
    {
        return answer(Err((CODEC_E_ARG, c"no place for the packets")), why);
    }
    *packets = ptr::null_mut();
    let source = CallerSource(*source);
    let opened = catch_unwind(AssertUnwindSafe(|| {
        let found = AacPackets::open(Box::new(source)).map_err(describe)?;
        let mut config = [0; 64];
        let size = found.config().len().min(config.len());
        config[..size].copy_from_slice(&found.config()[..size]);
        *info = CodecPacketsInfo {
            struct_size: mem::size_of::<CodecPacketsInfo>() as u32,
            sample_rate: found.sample_rate(),
            channels: found.channels(),
            config_size: size as u32,
            config,
            total_frames: found.frames().unwrap_or(u64::MAX),
            estimated_frames: found.estimated_frames(),
        };
        *packets = Box::into_raw(Box::new(CodecPackets(Some(found))));
        Ok(())
    }));
    answer(
        opened.unwrap_or(Err((CODEC_E_PANIC, c"the packet reader failed"))),
        why,
    )
}

/// # Safety
/// `packets` comes from `codec_packets_open` and is not used afterwards, or is null.
#[no_mangle]
pub unsafe extern "C" fn codec_packets_close(packets: *mut CodecPackets) {
    if !packets.is_null() {
        let _ = catch_unwind(AssertUnwindSafe(|| drop(Box::from_raw(packets))));
    }
}

/// # Safety
/// `packets` comes from `codec_packets_open`, or is null; `out` holds `capacity` bytes, or is null, and `got` and `why`
/// are writable, or null.
#[no_mangle]
pub unsafe extern "C" fn codec_packets_read(
    packets: *mut CodecPackets,
    packet: u32,
    out: *mut u8,
    capacity: usize,
    got: *mut usize,
    why: *mut *const c_char,
) -> i32 {
    let Some(opened) = packets.as_mut() else {
        return answer(Err((CODEC_E_ARG, c"no packets")), why);
    };
    if out.is_null() || got.is_null() || capacity > isize::MAX as usize {
        return answer(Err((CODEC_E_ARG, c"no buffer")), why);
    }
    *got = 0;
    let Some(reader) = opened.0.as_mut() else {
        return answer(
            Err((CODEC_E_PANIC, c"the packet reader failed earlier")),
            why,
        );
    };
    let out = slice::from_raw_parts_mut(out, capacity);
    let read = catch_unwind(AssertUnwindSafe(|| reader.read(packet, out)));
    let result = match read {
        Ok(read) => read.map(|bytes| *got = bytes).map_err(describe),
        Err(_) => {
            opened.0 = None;
            Err((CODEC_E_PANIC, c"the packet reader failed"))
        }
    };
    answer(result, why)
}

#[cfg(test)]
mod tests {
    use super::*;
    use camel_codecs::StreamInfo;

    // Stereo of three frames; its fourth is damaged and its tenth panics.
    struct Fake(StreamInfo, u64);

    impl Stream for Fake {
        fn info(&self) -> &StreamInfo {
            &self.0
        }
        fn read(&mut self, out: &mut [i32]) -> Result<usize> {
            match self.1 {
                0..3 => {
                    out[..2].fill(self.1 as i32);
                    self.1 += 1;
                    Ok(1)
                }
                10 => panic!("a fault in a decoder"),
                _ => Err(Error::Corrupt(c"damaged")),
            }
        }
        fn seek(&mut self, frame: u64) -> Result<()> {
            if frame > 10 {
                return Err(Error::PastEnd);
            }
            self.1 = frame;
            Ok(())
        }
    }

    fn fake() -> *mut CodecStream {
        let info = StreamInfo {
            sample_rate: 44100,
            channels: 2,
            bits_per_sample: 16,
            encoding: Encoding::Integer,
            frames: None,
            channel_mask: 3,
            md5: None,
        };
        Box::into_raw(Box::new(CodecStream {
            stream: Some(Box::new(Fake(info, 0))),
            channels: 2,
        }))
    }

    fn empty_info() -> CodecInfo {
        CodecInfo {
            struct_size: mem::size_of::<CodecInfo>() as u32,
            sample_rate: 0,
            channels: 0,
            bits_per_sample: 0,
            encoding: 0,
            channel_mask: 0,
            total_frames: 0,
            has_md5: 0,
            md5: [0; 16],
        }
    }

    #[test]
    fn samples_errors_and_panics_cross_the_abi() {
        let stream = fake();
        let (mut out, mut got, mut why) = ([9; 8], 0, ptr::null());
        unsafe {
            for frame in 0..3 {
                assert_eq!(
                    codec_read(stream, out.as_mut_ptr(), 4, &mut got, &mut why),
                    CODEC_OK
                );
                assert_eq!((got, out[0], out[2]), (1, frame, 9));
                assert_eq!(CStr::from_ptr(why), c"");
            }
            let read = |got: &mut usize, why: &mut *const c_char| {
                codec_read(stream, [0; 8].as_mut_ptr(), 4, got, why)
            };
            assert_eq!(read(&mut got, &mut why), CODEC_E_CORRUPT);
            assert_eq!((got, CStr::from_ptr(why)), (0, c"damaged"));
            assert_eq!(
                codec_read_float(stream, [0.0; 2].as_mut_ptr(), 1, &mut got, &mut why),
                CODEC_E_UNSUPPORTED
            );
            assert_eq!(codec_seek(stream, 11, &mut why), CODEC_E_PAST_END);
            assert_eq!(codec_seek(stream, 1, ptr::null_mut()), CODEC_OK);
            assert_eq!(read(&mut got, &mut why), CODEC_OK);
            assert_eq!(codec_seek(stream, 10, &mut why), CODEC_OK);
            assert_eq!(read(&mut got, &mut why), CODEC_E_PANIC);
            assert_eq!(codec_seek(stream, 0, &mut why), CODEC_E_PANIC);
            codec_close(stream);
        }
    }

    #[test]
    fn a_probe_names_the_format_or_tells_why_not() {
        unsafe extern "C" fn read(context: *mut c_void, at: u64, out: *mut u8, len: usize) -> i64 {
            let file = *context.cast::<&[u8]>();
            let rest = &file[file.len().min(at as usize)..];
            let length = rest.len().min(len);
            ptr::copy_nonoverlapping(rest.as_ptr(), out, length);
            length as i64
        }
        let probe = |mut file: &[u8], size| {
            let source = CodecSource {
                context: ptr::from_mut(&mut file).cast(),
                size,
                read_at: Some(read),
            };
            let (mut format, mut why) = (99, [1; 12]);
            let code = unsafe { codec_probe(&source, &mut format, why.as_mut_ptr(), why.len()) };
            let why = unsafe { CStr::from_ptr(why.as_ptr()) };
            (code, format, why.to_str().unwrap().to_owned())
        };
        let answer = |code, format, why: &str| (code, format, why.to_owned());
        assert_eq!(probe(b"fLaC\0\0\0\x22....", 12), answer(CODEC_OK, 1, ""));
        assert_eq!(
            probe(b"\xFF\xF1\x50\x80........", 12),
            answer(CODEC_OK, 9, "")
        );
        assert_eq!(probe(b"a plain text", 12), answer(CODEC_OK, 0, ""));
        assert_eq!(
            probe(b"RIFF....AVI ", 12),
            answer(CODEC_E_UNSUPPORTED, 0, "RIFF file i")
        );
        assert_eq!(probe(b"", 12), answer(CODEC_E_IO, 0, "the file ca"));
        assert_eq!(
            unsafe { codec_probe(ptr::null(), &mut 0, ptr::null_mut(), 0) },
            CODEC_E_ARG
        );
    }

    #[test]
    fn bad_arguments_are_refused() {
        unsafe extern "C" fn read(context: *mut c_void, _: u64, _: *mut u8, _: usize) -> i64 {
            *context.cast::<i64>()
        }
        let mut answers = i64::from(CODEC_E_CANCELLED);
        let source = CodecSource {
            context: ptr::from_mut(&mut answers).cast(),
            size: 100,
            read_at: Some(read),
        };
        let (mut stream, mut info, mut why) = (ptr::null_mut(), empty_info(), ptr::null());
        let mut got = 0;
        unsafe {
            let mut open = |source: *const CodecSource, format, info: *mut CodecInfo| {
                codec_open(source, format, &mut stream, info, &mut why)
            };
            assert_eq!(open(ptr::null(), 1, &mut info), CODEC_E_ARG);
            assert_eq!(open(&source, 0, &mut info), CODEC_E_ARG);
            assert_eq!(open(&source, 1, ptr::null_mut()), CODEC_E_ARG);
            assert_eq!(open(&source, 9, &mut info), CODEC_E_UNSUPPORTED); // AAC, which stays with Symphonia
            info.struct_size = 4;
            assert_eq!(open(&source, 1, &mut info), CODEC_E_ARG);
            assert!(stream.is_null());
            assert_eq!(codec_seek(ptr::null_mut(), 0, &mut why), CODEC_E_ARG);
            let stream = fake();
            assert_eq!(
                codec_read(stream, ptr::null_mut(), 1, &mut got, &mut why),
                CODEC_E_ARG
            );
            assert_eq!(
                codec_read(stream, [0; 2].as_mut_ptr(), usize::MAX, &mut got, &mut why),
                CODEC_E_ARG
            );
            codec_close(stream);
            codec_close(ptr::null_mut());
        }
        let mut reader = CallerSource(source);
        assert_eq!(reader.read_at(0, &mut [0; 4]), Err(Error::Cancelled));
        for (answer, expected) in [(3, Ok(3)), (5, Err(Error::Io)), (-9, Err(Error::Io))] {
            answers = answer;
            reader.0.context = ptr::from_mut(&mut answers).cast();
            assert_eq!(reader.read_at(0, &mut [0; 4]), expected);
        }
    }
}
