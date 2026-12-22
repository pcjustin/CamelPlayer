// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// AAC through the system's decoder (docs/Task-breakdown.md RC-R20): ExtAudioFile trims the encoder delay and padding
// the file declares.
#include "Engine/decode/DecoderImpl.h"

#include <AudioToolbox/ExtendedAudioFile.h>

#include <algorithm>
#include <iterator>
#include <vector>

#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/Quantize.h"

namespace camel::audio {
namespace {

// WAVE's speaker positions for a count of channels, whose bits CoreAudio's channel bitmap shares.
constexpr uint32_t kWaveMasks[] = {0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3F, 0x13F, 0x63F};

class SystemAac final : public IDecoder {
public:
    SystemAac(const std::filesystem::path& path, uint32_t lossyBits) : path_(path) {
        info_.bitsPerSample = lossyBits;
        open();
    }
    const SourceInfo& info() const override { return info_; }
    size_t read(int32_t* dst, size_t frames) override {
        floats_.resize(frames * info_.channels);
        const size_t got = readFloat(floats_.data(), frames);
        for (size_t i = 0, n = got * info_.channels; i < n; i++) dst[i] = quantize(floats_[i], info_.bitsPerSample);
        return got;
    }
    bool readsFloat() const override { return true; }
    size_t readFloat(float* dst, size_t frames) override {
        size_t done = 0;
        while (done < frames) {
            auto n = UInt32(std::min<size_t>(frames - done, 1u << 20));
            AudioBufferList list{1, {{info_.channels, UInt32(n * info_.channels * sizeof(float)), dst + done * info_.channels}}};
            if (ExtAudioFileRead(file_.get(), &n, &list) != noErr) throw Error(ErrorCode::DecodeFailed, "AudioToolbox: damaged AAC");
            if (!n) break;
            done += n;
        }
        return done;
    }
    // ExtAudioFileSeek lands without the previous packets' overlap, so it seeks early and decodes up to the target, or
    // decodes from the start, as LossySeek does for the other decoders.
    void seek(uint64_t frame) override {
        if (frame >= info_.totalFrames) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        constexpr uint64_t kPreroll = 4608;
        const uint64_t start = frame > kPreroll ? frame - kPreroll : 0;
        if (!start) {
            open();
        } else if (ExtAudioFileSeek(file_.get(), SInt64(start)) != noErr) {
            throw Error(ErrorCode::SeekFailed, "AudioToolbox: cannot seek");
        }
        floats_.resize(size_t(4096) * info_.channels);
        for (uint64_t left = frame - start; left;) {
            const size_t got = readFloat(floats_.data(), size_t(std::min<uint64_t>(left, 4096)));
            if (!got) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
            left -= got;
        }
    }

private:
    void open() {
        const auto name = path_.native();
        const CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(name.data()),
                                                                     CFIndex(name.size()), false);
        ExtAudioFileRef opened = nullptr;
        const OSStatus status = url ? ExtAudioFileOpenURL(url, &opened) : kAudioFileUnspecifiedError;
        if (url) CFRelease(url);
        if (status != noErr) throw Error(ErrorCode::FileOpen, "AudioToolbox: cannot open file");
        file_.reset(opened);
        AudioStreamBasicDescription source{};
        UInt32 size = sizeof source;
        SInt64 frames = 0;
        UInt32 framesSize = sizeof frames;
        if (ExtAudioFileGetProperty(file_.get(), kExtAudioFileProperty_FileDataFormat, &size, &source) != noErr ||
            ExtAudioFileGetProperty(file_.get(), kExtAudioFileProperty_FileLengthFrames, &framesSize, &frames) != noErr ||
            source.mSampleRate <= 0 || !source.mChannelsPerFrame || source.mChannelsPerFrame >= std::size(kWaveMasks))
            throw Error(ErrorCode::UnsupportedStream, "AudioToolbox: unsupported AAC stream");
        info_.sampleRate = uint32_t(source.mSampleRate);
        info_.channels = source.mChannelsPerFrame;
        // ExtAudioFile takes 2,112 frames of delay for granted where the file declares none, which may be sound, and keeps
        // an edit that leaves nothing, as a damaged edit list may say: both play whole.
        AudioFilePacketTableInfo table{};
        UInt32 tableSize = sizeof table;
        if ((frames <= 0 || !mp4EncoderTrim(path_, info_.sampleRate)) &&
            ExtAudioFileGetProperty(file_.get(), kExtAudioFileProperty_PacketTable, &tableSize, &table) == noErr) {
            table.mNumberValidFrames += table.mPrimingFrames + table.mRemainderFrames;
            table.mPrimingFrames = table.mRemainderFrames = 0;
            if (ExtAudioFileSetProperty(file_.get(), kExtAudioFileProperty_PacketTable, sizeof table, &table) == noErr)
                frames = table.mNumberValidFrames; // the length property keeps what it told before
        }
        info_.totalFrames = uint64_t(std::max<SInt64>(frames, 0));
        const UInt32 bytes = sizeof(float) * info_.channels;
        AudioStreamBasicDescription client{source.mSampleRate, kAudioFormatLinearPCM,
                                           kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked, bytes, 1, bytes,
                                           info_.channels, 32, 0};
        if (ExtAudioFileSetProperty(file_.get(), kExtAudioFileProperty_ClientDataFormat, sizeof client, &client) != noErr)
            throw Error(ErrorCode::UnsupportedStream, "AudioToolbox: cannot decode to float");
        if (info_.channels > 2) {
            info_.channelMask = kWaveMasks[info_.channels];
            AudioChannelLayout layout{kAudioChannelLayoutTag_UseChannelBitmap, info_.channelMask, 0, {}};
            if (ExtAudioFileSetProperty(file_.get(), kExtAudioFileProperty_ClientChannelLayout, sizeof layout, &layout) != noErr)
                throw Error(ErrorCode::UnsupportedStream, "AudioToolbox: cannot order the channels");
        }
    }
    std::filesystem::path path_;
    std::unique_ptr<OpaqueExtAudioFile, decltype(&ExtAudioFileDispose)> file_{nullptr, ExtAudioFileDispose};
    SourceInfo info_;
    std::vector<float> floats_;
};

} // namespace

std::unique_ptr<IDecoder> openSystemAac(const std::filesystem::path& path, uint32_t lossyBits) {
    return std::make_unique<SystemAac>(path, lossyBits);
}

} // namespace camel::audio
