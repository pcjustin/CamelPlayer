// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// C ABI of rust/camel_codecs (docs/Plan.md §3.1, Rust codec set). Keep in sync with rust/audio_engine/src/codecs_abi.rs.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CODEC_OK = 0,
    CODEC_E_IO = -1,
    CODEC_E_CANCELLED = -2,
    CODEC_E_UNSUPPORTED = -3,
    CODEC_E_CORRUPT = -4,
    CODEC_E_PAST_END = -5,
    CODEC_E_ARG = -6,
    CODEC_E_PANIC = -7 // the stream is of no more use
};
enum {
    CODEC_FLAC = 1,
    CODEC_ALAC = 2,
    CODEC_WAV = 3,
    CODEC_AIFF = 4,
    CODEC_MP3 = 5,
    CODEC_DSD = 6,
    CODEC_DTS = 7,
    CODEC_ADPCM = 8,
    CODEC_AAC = 9 // codec_probe only; codec_packets_open reads its packets
};
enum { CODEC_INTEGER = 0, CODEC_FLOAT = 1, CODEC_RAW_DSD = 2 };

typedef struct CodecStream CodecStream;
typedef struct CodecSource {
    void* context; // valid until codec_close
    uint64_t size;
    // Reads up to `len` bytes at `offset` and returns the bytes read, fewer only at the end, or CODEC_E_IO or
    // CODEC_E_CANCELLED. Called on the thread of the codec_* call that reads.
    int64_t (*read_at)(void* context, uint64_t offset, uint8_t* out, size_t len);
} CodecSource;
typedef struct CodecInfo {
    uint32_t struct_size; // set by the caller: sizeof(CodecInfo)
    uint32_t sample_rate; // frames a second; for DSD the bit rate / 8
    uint32_t channels;
    uint32_t bits_per_sample; // 1 for DSD, 0 for a lossy stream
    uint32_t encoding;        // CODEC_INTEGER, CODEC_FLOAT or CODEC_RAW_DSD
    uint32_t channel_mask;    // WAVE SPEAKER_* positions, 0 for the default of the count
    uint64_t total_frames;    // UINT64_MAX while unknown
    uint32_t has_md5;
    uint8_t md5[16];
} CodecInfo;

// `why`, never null afterwards, is a static text: empty without an error. One thread at a time uses a stream.
// Tells a file's format by its contents: CODEC_OK with `*format` 0 for a file of no known kind, or CODEC_E_UNSUPPORTED for
// one known not to play. `why` gets the reason, cut to its `why_size` bytes with the zero that ends it.
int32_t codec_probe(const CodecSource* source, uint32_t* format, char* why, size_t why_size);
int32_t codec_open(const CodecSource* source, uint32_t format, CodecStream** stream, CodecInfo* info, const char** why);
void codec_close(CodecStream* stream);
// `out` holds `frames` frames of interleaved samples; `*got` is 0 only at the end.
int32_t codec_read(CodecStream* stream, int32_t* out, size_t frames, size_t* got, const char** why);
int32_t codec_read_float(CodecStream* stream, float* out, size_t frames, size_t* got, const char** why);
int32_t codec_seek(CodecStream* stream, uint64_t frame, const char** why);
// Where damaged audio was given as silence so far: the first frame of each stretch, rising. `*count` is how many there
// are, of which the first `capacity` go to `out`.
int32_t codec_damage(CodecStream* stream, uint64_t* out, size_t capacity, size_t* count);
// Describes the impulse response a WAVE file holds, 16-, 24- or 32-bit integer or 32- or 64-bit float, and fills `out`,
// unless it is null, with its interleaved samples, full scale 1: whole frames in `samples` of them, `*got` the frames.
int32_t codec_impulse(const CodecSource* source, CodecInfo* info, double* out, size_t samples, size_t* got, const char** why);

// The packets of an AAC-LC file, MP4 or ADTS, for a decoder of the system; each holds 1,024 frames.
typedef struct CodecPackets CodecPackets;
typedef struct CodecPacketsInfo {
    uint32_t struct_size; // set by the caller: sizeof(CodecPacketsInfo)
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t config_size;
    uint8_t config[64];        // the AudioSpecificConfig
    uint64_t total_frames;     // encoder delay and padding included, UINT64_MAX while unknown
    uint64_t estimated_frames; // the same as far as the first packets tell
} CodecPacketsInfo;
int32_t codec_packets_open(const CodecSource* source, CodecPackets** packets, CodecPacketsInfo* info, const char** why);
void codec_packets_close(CodecPackets* packets);
// Reads a packet, counted from 0, into `out`. `*got` is 0 only past the last one.
int32_t codec_packets_read(CodecPackets* packets, uint32_t packet, uint8_t* out, size_t capacity, size_t* got, const char** why);

#ifdef __cplusplus
}
#endif
