// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "OutputBridge/CaptureOutput.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "Common/platform/Files.h"
#include "Common/util/Log.h"

namespace camel::audio {
namespace {

class CaptureOutput final : public IOutput {
public:
    explicit CaptureOutput(CaptureOptions o) : opts_(std::move(o)) {}
    ~CaptureOutput() override { close(); }

    bool supports(const DeviceFormat& f) override {
        if (opts_.accepts) return opts_.accepts(f);
        return f.type != SampleType::Float32;
    }

    void open(const DeviceFormat& f, IRenderSource* source) override {
        close();
        file_ = platform::openToWriteAnewWhileOthersRead(opts_.file);
        if (!file_) throw Error(ErrorCode::DeviceNotFound, "cannot create capture file");
        fmt_ = f;
        source_ = source;
        quit_ = false;
        running_ = false;
        thread_ = std::thread([this] { run(); });
    }

    void start() override {
        if (opts_.starts && !opts_.starts(fmt_))
            throw Error(ErrorCode::DriverError, "the capture device accepted " + describe(fmt_) + " but could not start it");
        running_ = true;
    }
    void pause() override { running_ = false; }

    void close() override {
        if (thread_.joinable()) {
            quit_ = true;
            thread_.join();
        }
        if (file_ && fclose(file_) != 0) log::warn("capture: closing output file failed");
        file_ = nullptr;
    }

    OutputStatus status() const override { return {"Capture", kChunk, opts_.file.string()}; }

private:
    static constexpr uint32_t kChunk = 4096;

    void run() {
        std::vector<uint8_t> buf(size_t(kChunk) * fmt_.bytesPerFrame());
        auto t0 = std::chrono::steady_clock::now();
        uint64_t frames = 0;
        while (!quit_) {
            if (!running_) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (opts_.realtime) {
                auto due = t0 + std::chrono::duration<double>(double(frames) / fmt_.sampleRate);
                const auto lost = std::chrono::steady_clock::now() - due;
                if (lost > std::chrono::duration<double>(double(kChunk) / fmt_.sampleRate)) {
                    t0 += std::chrono::duration_cast<std::chrono::steady_clock::duration>(lost);
                    due += lost;
                }
                std::this_thread::sleep_until(due);
            }
            size_t got = source_->render(buf.data(), kChunk);
            if (got) {
                if (fwrite(buf.data(), fmt_.bytesPerFrame(), got, file_) != got) {
                    log::error("capture: writing output file failed");
                    quit_ = true;
                    raiseError(Error(ErrorCode::Other, "cannot write capture output file"));
                    continue;
                }
                frames += got;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    }

    CaptureOptions opts_;
    DeviceFormat fmt_;
    IRenderSource* source_ = nullptr;
    FILE* file_ = nullptr;
    std::thread thread_;
    std::atomic<bool> quit_{false}, running_{false};
};

} // namespace

std::unique_ptr<IOutput> createCaptureOutput(CaptureOptions opts) {
    return std::make_unique<CaptureOutput>(std::move(opts));
}

} // namespace camel::audio
