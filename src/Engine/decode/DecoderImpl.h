// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Constructors of the concrete decoders; only Decoders.cpp calls these. `lossyBits` (16 or 24) is the depth lossy
// streams are quantized to; lossless streams keep their source depth.
#pragma once
#include <functional>

#include "Engine/decode/IDecoder.h"

namespace camel::audio {

std::unique_ptr<IDecoder> openSymphonia(const std::filesystem::path& path, uint32_t lossyBits);
std::unique_ptr<IDecoder> openDrFlac(const std::filesystem::path& path);
std::unique_ptr<IDecoder> openSndfile(const std::filesystem::path& path);
std::unique_ptr<IDecoder> openDrWav(const std::filesystem::path& path);
std::unique_ptr<IDecoder> openMpg123(const std::filesystem::path& path, uint32_t lossyBits);
// Raw DSD: SourceInfo counts byte frames (DSD rate / 8) and reports 1 bit per sample; read() returns one byte
// per channel per frame, oldest sample in the MSB.
std::unique_ptr<IDecoder> openDsdNexus(const std::filesystem::path& path);
// The format a file's contents show; nullopt for none known, and an UnsupportedStream Error for one known not to play.
std::optional<AudioFormat> formatByContent(const std::filesystem::path& path);
std::unique_ptr<IDecoder> openCamelCodec(const std::filesystem::path& path, AudioFormat format, uint32_t lossyBits);
// AAC by the system's decoder, the set's choice for AAC.
std::unique_ptr<IDecoder> openSystemAac(const std::filesystem::path& path, uint32_t lossyBits);
// The length the library knows for an MP3 (IDecoder.h, rememberLibraryLength).
struct LibraryLength {
    uint64_t frames = 0;
    bool estimated = false;
};
std::optional<LibraryLength> libraryLength(const std::filesystem::path& path);
// Opens another DTS-CD file as `words` was opened, for a neighboring track's bytes.
using WordsOpener = std::function<std::unique_ptr<IDecoder>(const std::filesystem::path&)>;
// Decodes the DTS bitstream that `words`, a 16-bit stereo WAVE decoder, reads from a DTS-CD file, with CamelPlayer's own
// DTS decoder if `camel`, else dts_core.
std::unique_ptr<IDecoder> openDtsStage(std::unique_ptr<IDecoder> words, uint32_t lossyBits, WordsOpener openWords, bool camel);

} // namespace camel::audio
