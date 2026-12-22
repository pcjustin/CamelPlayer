// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAMEL_ENGINE_ABI_VERSION 1u
#define CAMEL_ENGINE_MAX_RENDER_UNITS 65536u

#define CAMEL_AUDIO_PCM 1u
#define CAMEL_AUDIO_DSD 2u
#define CAMEL_AUDIO_DOP 3u

#define CAMEL_SAMPLE_S16_LE 1u
#define CAMEL_SAMPLE_S24_LE 2u
#define CAMEL_SAMPLE_S24_IN_32_LE 3u
#define CAMEL_SAMPLE_S32_LE 4u
#define CAMEL_SAMPLE_F32_LE 5u
#define CAMEL_SAMPLE_DSD_U8 6u
#define CAMEL_SAMPLE_DOP_S24_LE 7u
#define CAMEL_SAMPLE_DOP_S24_IN_32_LE 8u

typedef int32_t CamelEngineStatus;

#define CAMEL_ENGINE_OK 0
#define CAMEL_ENGINE_END 1
#define CAMEL_ENGINE_UNDERRUN 2
#define CAMEL_ENGINE_E_INVALID_ARGUMENT (-1)
#define CAMEL_ENGINE_E_ABI_MISMATCH (-2)
#define CAMEL_ENGINE_E_STRUCT_SIZE (-3)
#define CAMEL_ENGINE_E_BUFFER_TOO_SMALL (-4)
#define CAMEL_ENGINE_E_INVALID_STATE (-5)
#define CAMEL_ENGINE_E_UNSUPPORTED_FORMAT (-6)
#define CAMEL_ENGINE_E_LIMIT_EXCEEDED (-7)
#define CAMEL_ENGINE_E_NOT_READY (-8)
#define CAMEL_ENGINE_E_PANIC (-9)
#define CAMEL_ENGINE_E_SOURCE_IO (-10)
#define CAMEL_ENGINE_E_DECODE (-11)
#define CAMEL_ENGINE_E_SEEK (-12)

// 1 was FFmpeg and is not used again.
#define CAMEL_DECODER_SYMPHONIA 2u
#define CAMEL_DECODER_DR_FLAC 3u
#define CAMEL_DECODER_SNDFILE 4u
#define CAMEL_DECODER_DR_WAV 5u
#define CAMEL_DECODER_MPG123 6u
#define CAMEL_DECODER_DSD_NEXUS 8u
#define CAMEL_DECODER_CAMEL 10u
// 7 and 9 were dr_mp3 and minimp3, removed, and are not used again.
// Numbers from here on select a decoder the host registered at runtime (host-defined; the Engine passes them through).
#define CAMEL_DECODER_REGISTERED_BASE 0x10000u

#define CAMEL_DECODER_HOST_OK 0
#define CAMEL_DECODER_HOST_E_IO (-1)
#define CAMEL_DECODER_HOST_E_FORMAT (-2)
#define CAMEL_DECODER_HOST_E_UNSUPPORTED (-3)
#define CAMEL_DECODER_HOST_E_DECODE (-4)
#define CAMEL_DECODER_HOST_E_SEEK (-5)

#define CAMEL_RENDER_STATE_NO_SOURCE 0u
#define CAMEL_RENDER_STATE_ACTIVE 1u
#define CAMEL_RENDER_STATE_END_OF_STREAM 2u
#define CAMEL_RENDER_STATE_FAULT 3u
#define CAMEL_RENDER_STATE_UNDERRUN 4u
#define CAMEL_RENDER_STATE_PAUSED 5u
#define CAMEL_RENDER_STATE_BEHIND 6u // short while decoded audio waited: the DSP stage did not keep up

#define CAMEL_PLAYBACK_EMPTY 0u
#define CAMEL_PLAYBACK_READY 1u
#define CAMEL_PLAYBACK_PLAYING 2u
#define CAMEL_PLAYBACK_PAUSED 3u
#define CAMEL_PLAYBACK_STOPPED 4u
#define CAMEL_PLAYBACK_FAILED 5u

#define CAMEL_FLAC_INTEGRITY_UNAVAILABLE 0u
#define CAMEL_FLAC_INTEGRITY_INCOMPLETE 1u
#define CAMEL_FLAC_INTEGRITY_VERIFIED 2u
#define CAMEL_FLAC_INTEGRITY_FAILED 3u

// CamelTrackSourceV1.flags: the track may be converted to the open device format, DSD to PCM included, which a
// crossfade permits.
#define CAMEL_TRACK_CONVERT 1u

// CamelEngineConfigV1.resample_quality: one quality, ORed with one phase and one passband (linear and standard are 0).
#define CAMEL_RESAMPLE_QUICK 0u
#define CAMEL_RESAMPLE_HIGH 1u
#define CAMEL_RESAMPLE_VERY_HIGH 2u
#define CAMEL_RESAMPLE_PHASE_INTERMEDIATE 0x10u
#define CAMEL_RESAMPLE_PHASE_MINIMUM 0x20u
#define CAMEL_RESAMPLE_PASSBAND_STEEP 0x40u
#define CAMEL_RESAMPLE_PASSBAND_GENTLE 0x80u

// CamelSourceInfoV1.sample_encoding: lossy decoders hand float32 bit patterns through the int32 read buffer; a DSD
// source hands one byte per channel per frame (eight samples, oldest in the MSB), counts these byte frames in
// sample_rate and reports valid_bits 1.
#define CAMEL_SAMPLE_ENCODING_INTEGER 0u
#define CAMEL_SAMPLE_ENCODING_FLOAT32 1u
#define CAMEL_SAMPLE_ENCODING_DSD 2u

typedef struct CamelAudioFormatV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t stream_kind;
    uint32_t sample_format;
    uint32_t rate_hz;
    uint32_t channel_count;
    uint32_t valid_bits;
    uint32_t container_bits;
    uint64_t channel_mask;
} CamelAudioFormatV1;

typedef struct CamelEngineConfigV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t max_render_units;
    CamelAudioFormatV1 format;
    uint32_t allow_conversion; // nonzero permits resampling, downmix and bit reduction
    uint32_t resample_quality; // CAMEL_RESAMPLE_* quality | phase | passband
    uint32_t allow_dsd_to_pcm; // nonzero permits DSD to PCM and to a lower DSD rate; otherwise DSD plays only as native
                               // DSD or DoP at its own rate
    uint32_t prebuffer_ms;     // predecoded audio the ring holds; 0 = 10 s; capped at 64 MiB
    uint32_t dsd_modulation;   // 5 or 7: every source modulated to a DSD or DoP format by a sigma-delta modulator of that
                               // order, through 352.8 kHz PCM and the DSP chain; 0 = DSD sources sent as they are
} CamelEngineConfigV1;

typedef struct CamelCommandStampV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t command_id;
    uint64_t generation;
    uint64_t queue_revision;
} CamelCommandStampV1;

typedef struct CamelTrackSourceV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    const uint8_t* path_utf8;
    uint64_t path_length_bytes;
    uint64_t start_frame;
    uint64_t end_frame_exclusive;
    uint32_t has_end_frame;
    uint32_t reserved;
    double gain_db;        // the track's ReplayGain, applied before the DSP chain; 0 leaves it bit-perfect
    uint32_t crossfade_ms; // the crossfade into this track, up to 10,000; 0 follows the previous one gaplessly
    uint32_t flags;        // CAMEL_TRACK_CONVERT or 0
} CamelTrackSourceV1;

typedef struct CamelSourceInfoV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t sample_rate;
    uint32_t channel_count;
    uint32_t valid_bits;
    uint32_t sample_encoding;
    uint64_t total_frames;
    uint32_t has_md5;
    uint32_t channel_mask; // WAVE SPEAKER_* positions of the channels, in their order; 0: the default of the count
    uint8_t md5[16];
} CamelSourceInfoV1;

typedef int32_t (*CamelDecoderOpenV1)(void* context, uint32_t decoder_kind, const uint8_t* path_utf8, uint64_t path_length_bytes,
                                      void** out_decoder, CamelSourceInfoV1* info);
typedef int32_t (*CamelDecoderReadV1)(void* context, void* decoder, int32_t* output, uint64_t frames, uint64_t* frames_read);
typedef int32_t (*CamelDecoderSeekV1)(void* context, void* decoder, uint64_t frame);
typedef void (*CamelDecoderCloseV1)(void* context, void* decoder);
// The source's length in frames as the decoder knows it now, 0 while it does not.
typedef int32_t (*CamelDecoderLengthV1)(void* context, void* decoder, uint64_t* total_frames);
// Where damaged audio was given as silence so far, the first frame of each stretch, rising: `*count` is how many there
// are, of which the first `capacity` go to `out`.
typedef int32_t (*CamelDecoderDamageV1)(void* context, void* decoder, uint64_t* out, uint64_t capacity, uint64_t* count);

typedef struct CamelDecoderHostV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    void* context;
    CamelDecoderOpenV1 open;
    CamelDecoderReadV1 read;
    CamelDecoderSeekV1 seek;
    CamelDecoderCloseV1 close;
    // Asked while a source opened without its length plays; NULL when no decoder learns one later.
    CamelDecoderLengthV1 length;
    // Asked after each read; NULL when no decoder tells where it found damage.
    CamelDecoderDamageV1 damage;
} CamelDecoderHostV1;

typedef struct CamelRenderRequestV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t units;
    uint8_t* output;
    uint64_t output_capacity_bytes;
} CamelRenderRequestV1;

typedef struct CamelRenderResultV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t units_rendered;
    uint64_t required_bytes;
    uint32_t state;
    uint32_t reserved;
} CamelRenderResultV1;

typedef struct CamelEngineStateV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t playback_state;
    int32_t last_error_code;
    CamelCommandStampV1 command;
    uint64_t position_frames;
    uint64_t total_frames;
    uint32_t has_source;
    uint32_t reserved;
    CamelAudioFormatV1 source_format;
    CamelAudioFormatV1 output_format;
} CamelEngineStateV1;

typedef struct CamelEngineTimelineV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t playback_state;
    uint32_t reserved;
    CamelCommandStampV1 command;
    uint64_t decoded_position_frames;
    uint64_t submitted_position_frames;
    uint64_t audible_position_frames;
    uint64_t total_frames;
    uint32_t has_source;
    uint32_t reserved2;
} CamelEngineTimelineV1;

// One parametric EQ band (docs/Plan.md §5.9).
enum {
    CAMEL_EQ_PEAKING = 1,
    CAMEL_EQ_LOW_SHELF = 2,
    CAMEL_EQ_HIGH_SHELF = 3,
    CAMEL_EQ_LOW_PASS = 4,
    CAMEL_EQ_HIGH_PASS = 5,
    CAMEL_EQ_BAND_PASS = 6,
    CAMEL_EQ_NOTCH = 7,
    CAMEL_EQ_ALL_PASS = 8,
};
enum { CAMEL_EQ_CHANNELS_ALL = 0, CAMEL_EQ_CHANNELS_LEFT = 1, CAMEL_EQ_CHANNELS_RIGHT = 2 };

typedef struct CamelEqBandV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t kind;
    uint32_t channels;
    uint32_t slope; // low- and high-pass dB per octave, 6 to 48 in steps of 6; 12 uses q
    uint32_t enabled;
    double frequency_hz;
    double gain_db;
    double q;
} CamelEqBandV1;

// Headphone crossfeed (bs2b): the cut-off of the feed to the other ear, 300 to 2000 Hz, and how much lower it is at
// low frequencies, 1 to 15 dB.
typedef struct CamelCrossfeedV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t cutoff_hz;
    uint32_t reserved;
    double feed_db;
} CamelCrossfeedV1;

// An impulse response at one rate: interleaved 64-bit float frames, 1 channel for both outputs, 2 for left and right,
// or 4 for true stereo (left to left, left to right, right to left, right to right).
typedef struct CamelImpulseResponseV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t channels;
    uint32_t rate_hz;
    uint64_t frames;
    const double* samples;
} CamelImpulseResponseV1;

// A prepared impulse response, shared by every engine and analysis that uses it.
typedef struct CamelImpulse CamelImpulse;

enum { CAMEL_DSP_NODE_EQ = 1, CAMEL_DSP_NODE_CROSSFEED = 2, CAMEL_DSP_NODE_CONVOLUTION = 3 };

// The DSP chain: `order` names each node once; crossfeed and convolution are off while their pointers are null.
typedef struct CamelDspV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t order[3];
    uint32_t band_count;
    const CamelEqBandV1* bands;
    const CamelCrossfeedV1* crossfeed;
    const CamelImpulse* impulse;
    double volume_db; // the software volume, 0 or less; negative infinity mutes
    uint32_t mono;
    uint32_t reserved;
} CamelDspV1;

// What a DSP setting does at a rate: whether it changes the signal, and the chain's preamp (0 dB or less).
typedef struct CamelDspSummaryV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t active;
    uint32_t reserved;
    double preamp_db;
} CamelDspSummaryV1;

typedef struct CamelFlacIntegrityV1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t status;
    uint32_t has_reference_md5;
    uint64_t total_frames;
    uint64_t position_frames;
} CamelFlacIntegrityV1;

typedef struct CamelEngine CamelEngine;

uint32_t camel_engine_abi_version(void);
CamelEngineStatus camel_engine_create_v1(const CamelEngineConfigV1* config, CamelEngine** out_engine);
CamelEngineStatus camel_engine_load_v1(CamelEngine* engine, const CamelCommandStampV1* command, const CamelTrackSourceV1* source);
CamelEngineStatus camel_engine_load_flac_v1(CamelEngine* engine, const CamelCommandStampV1* command,
                                            const CamelTrackSourceV1* source, uint32_t decoder_kind,
                                            const CamelDecoderHostV1* decoder_host);
// Gapless: queue the track that follows the current one; it must decode to the current output format.
CamelEngineStatus camel_engine_queue_next_flac_v1(CamelEngine* engine, const CamelCommandStampV1* command,
                                                  const CamelTrackSourceV1* source, uint32_t decoder_kind,
                                                  const CamelDecoderHostV1* decoder_host);
// Discards the queued track; CAMEL_ENGINE_E_INVALID_STATE once decoding has already moved on to it.
CamelEngineStatus camel_engine_clear_next_v1(CamelEngine* engine, const CamelCommandStampV1* command);
// A manual change while playing: crossfades from where playback is into `source` over its crossfade_ms (nonzero),
// discarding the rest of the playing track and any queued one; the new track becomes current at the fade. During a
// crossfade what it would still play fades out as one track. Boundaries still on their way to the device are heard
// first, and the new track's transition follows them. CAMEL_ENGINE_E_INVALID_STATE when nothing plays that it can be
// mixed with; the caller loads the track instead.
CamelEngineStatus camel_engine_crossfade_to_v1(CamelEngine* engine, const CamelCommandStampV1* command,
                                               const CamelTrackSourceV1* source, uint32_t decoder_kind,
                                               const CamelDecoderHostV1* decoder_host);
// Queued tracks that became audible, the current track position, and whether a queued track still waits in the
// slot (one more may be queued only when it does not). Safe on the output callback thread.
CamelEngineStatus camel_engine_get_transitions_v1(CamelEngine* engine, uint64_t* transitions, uint64_t* track_position,
                                                  uint32_t* next_queued);
// The number of the track being decoded, as the transitions count them: the transition that makes it audible. After
// _crossfade_to_v1 it is the new track's, which a queued track whose start is already on its way to the device precedes.
CamelEngineStatus camel_engine_get_decoding_track_v1(CamelEngine* engine, uint64_t* track);
CamelEngineStatus camel_engine_play_v1(CamelEngine* engine, const CamelCommandStampV1* command);
CamelEngineStatus camel_engine_pause_v1(CamelEngine* engine, const CamelCommandStampV1* command);
CamelEngineStatus camel_engine_stop_v1(CamelEngine* engine, const CamelCommandStampV1* command);
CamelEngineStatus camel_engine_seek_v1(CamelEngine* engine, const CamelCommandStampV1* command, uint64_t frame);
CamelEngineStatus camel_engine_get_timeline_v1(CamelEngine* engine, CamelEngineTimelineV1* timeline);
CamelEngineStatus camel_engine_report_audible_position_v1(CamelEngine* engine, const CamelCommandStampV1* command,
                                                          uint64_t audible_frame);
CamelEngineStatus camel_engine_prefill_v1(CamelEngine* engine, uint64_t frame_limit, uint64_t* frames_prefilled);
// The DSP stage: decoded frames to device bytes until the short device ring is full; a worker of its own calls it.
CamelEngineStatus camel_engine_process_v1(CamelEngine* engine, uint64_t* frames_processed);
// Prepares an impulse response for convolution at its rate, once; release it with camel_impulse_destroy_v1.
CamelEngineStatus camel_impulse_create_v1(const CamelImpulseResponseV1* impulse, CamelImpulse** out);
CamelEngineStatus camel_impulse_destroy_v1(CamelImpulse* impulse);
// The DSP chain; heard within the DSP lead, faded in. A chain with nothing that changes the signal keeps playback
// bit-perfect. An impulse response must be at the engine's rate.
CamelEngineStatus camel_engine_set_dsp_v1(CamelEngine* engine, const CamelDspV1* dsp);
// Samples the chain sent above full scale since the engine was created.
CamelEngineStatus camel_engine_get_dsp_clipped_v1(CamelEngine* engine, uint64_t* clipped);
// Without an engine, on a stereo device: the level the EQ's bands give each channel at each frequency, whether the
// chain acts and its preamp.
CamelEngineStatus camel_dsp_analyze_v1(const CamelDspV1* dsp, uint32_t rate_hz, const double* frequencies, uint32_t points,
                                       double* left_db, double* right_db, CamelDspSummaryV1* summary);
// DSD to 352.8 kHz PCM as playback converts it, for work outside playback such as the waveform analysis. Null for a
// rate or channel count playback does not convert. process writes at most `frames` frames, interleaved, at full scale
// 1.0, so `capacity` must hold `frames`.
typedef struct CamelDsdToPcm CamelDsdToPcm;
CamelDsdToPcm* camel_dsd_to_pcm_create_v1(uint32_t dsd_rate, uint32_t channels);
uint32_t camel_dsd_to_pcm_rate_v1(void);
CamelEngineStatus camel_dsd_to_pcm_process_v1(CamelDsdToPcm* converter, const uint8_t* input, size_t frames, float* output,
                                              size_t capacity, size_t* produced);
void camel_dsd_to_pcm_destroy_v1(CamelDsdToPcm* converter);
// A whole signal of `frames` interleaved frames resampled at the very high quality into `output`, which holds `capacity`
// frames.
CamelEngineStatus camel_resample_v1(const double* input, size_t frames, uint32_t channels, uint32_t input_rate,
                                    uint32_t output_rate, double* output, size_t capacity, size_t* produced);
// A group follower's resampler (docs/Plan.md §5.12): interleaved doubles at a ratio of input to output frames that may
// change while it plays, reached over `slew_frames` output frames. Null when it cannot be made.
typedef struct CamelDriftResampler CamelDriftResampler;
CamelDriftResampler* camel_drift_resampler_create_v1(uint32_t channels);
CamelEngineStatus camel_drift_resampler_set_ratio_v1(CamelDriftResampler* resampler, double ratio, size_t slew_frames);
CamelEngineStatus camel_drift_resampler_process_v1(CamelDriftResampler* resampler, const double* input, size_t frames,
                                                   size_t* used, double* output, size_t capacity, size_t* produced);
// Output frames it holds that its input has given and it has not written yet.
double camel_drift_resampler_delay_v1(CamelDriftResampler* resampler);
void camel_drift_resampler_destroy_v1(CamelDriftResampler* resampler);
CamelEngineStatus camel_engine_read_decoded_v1(CamelEngine* engine, int32_t* output, uint64_t frame_capacity,
                                               uint64_t* frames_read);
CamelEngineStatus camel_engine_set_output_format_v1(CamelEngine* engine, const CamelCommandStampV1* command,
                                                    const CamelAudioFormatV1* format);
CamelEngineStatus camel_engine_get_state_v1(CamelEngine* engine, CamelEngineStateV1* state);
CamelEngineStatus camel_engine_get_flac_integrity_v1(CamelEngine* engine, CamelFlacIntegrityV1* integrity);
// Where the track heard gave silence for damage, as the host's damage callback tells.
CamelEngineStatus camel_engine_get_damage_v1(CamelEngine* engine, uint64_t* out, uint64_t capacity, uint64_t* count);
CamelEngineStatus camel_engine_copy_last_error_v1(CamelEngine* engine, uint8_t* output, uint64_t output_capacity_bytes,
                                                  uint64_t* required_bytes);
CamelEngineStatus camel_engine_render_v1(CamelEngine* engine, const CamelRenderRequestV1* request, CamelRenderResultV1* result);
CamelEngineStatus camel_engine_quiesce_v1(CamelEngine* engine);
CamelEngineStatus camel_engine_destroy_v1(CamelEngine* engine);

#ifdef __cplusplus
}
#endif
