// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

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
    CODEC_E_PANIC = -7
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
    CODEC_AAC = 9,
    CODEC_APE = 10
};
enum { CODEC_INTEGER = 0, CODEC_FLOAT = 1, CODEC_RAW_DSD = 2 };
enum { CODEC_MP3_XING_FRAMES = 0, CODEC_MP3_VBRI_SAMPLES = 1, CODEC_MP3_HEADERLESS_SAMPLES = 2 };

typedef struct CodecStream CodecStream;
typedef struct CodecTags CodecTags;
typedef struct CodecSource {
    void* context;
    uint64_t size;
    int64_t (*read_at)(void* context, uint64_t offset, uint8_t* out, size_t len);
} CodecSource;
typedef struct CodecInfo {
    uint32_t struct_size;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bits_per_sample;
    uint32_t encoding;
    uint32_t channel_mask;
    uint64_t total_frames;
    uint32_t has_md5;
    uint8_t md5[16];
    uint64_t estimated_frames;
} CodecInfo;
typedef struct CodecTrim {
    uint64_t priming;
    uint64_t frames;
    uint64_t padding;
    uint32_t has_padding;
    uint32_t found;
} CodecTrim;

int32_t codec_probe(const CodecSource* source, uint32_t* format, char* why, size_t why_size);
int32_t codec_open(const CodecSource* source, uint32_t format, CodecStream** stream, CodecInfo* info, const char** why);
void codec_close(CodecStream* stream);
int32_t codec_read(CodecStream* stream, int32_t* out, size_t frames, size_t* got, const char** why);
int32_t codec_read_float(CodecStream* stream, float* out, size_t frames, size_t* got, const char** why);
int32_t codec_seek(CodecStream* stream, uint64_t frame, const char** why);
int32_t codec_damage(CodecStream* stream, uint64_t* out, size_t capacity, size_t* count);
int32_t codec_impulse(const CodecSource* source, CodecInfo* info, double* out, size_t samples, size_t* got, const char** why);
int32_t codec_mp3_length(const CodecSource* source, uint32_t which, uint64_t* count);
int32_t codec_mp4_trim(const CodecSource* source, uint32_t sample_rate, CodecTrim* trim);
int32_t codec_flac_info(const CodecSource* source, CodecInfo* info, uint32_t* found);
int32_t codec_tags(const CodecSource* source, uint32_t format, uint32_t pictures, CodecTags** found);
const uint8_t* codec_tags_bytes(const CodecTags* tags, size_t* size);
void codec_tags_free(CodecTags* tags);

#ifdef __cplusplus
}
#endif
