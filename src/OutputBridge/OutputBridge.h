// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "OutputBridge/IOutput.h"

namespace camel::audio {

class OutputBridge final : public IRenderSource {
public:
    explicit OutputBridge(std::unique_ptr<IOutput> output);
    ~OutputBridge() override;
    OutputBridge(const OutputBridge&) = delete;
    OutputBridge& operator=(const OutputBridge&) = delete;

    bool supports(const DeviceFormat& format);
    void open(const DeviceFormat& format, IRenderSource* source);
    void start();
    void pause();
    void close();
    OutputStatus status() const;
    void setErrorHandler(std::function<void(const Error&)> handler);
    void setRestartHandler(std::function<void()> handler);
    bool showControlPanel();

    // A source that writes its own silence hands the output the whole request.
    size_t render(uint8_t* destination, size_t frames) noexcept override;
    size_t boundaryInLastRender() const noexcept override;
    bool renderEnded() const noexcept override;
    bool renderedPoint(RenderedPoint& point) const noexcept override;
    StreamTrack streamTrack() const override;
    std::optional<StreamTrack> nextStreamTrack() const override;
    bool gapless() const;
    uint64_t generation() const;
    std::optional<DeviceFormat> activeFormat() const;

private:
    bool enterRender() noexcept;
    void leaveRender() noexcept;
    void waitForRenderQuiescence() noexcept;
    size_t renderWhileClosing(uint8_t* destination, size_t frames) noexcept;

    static constexpr size_t kClosing = size_t{1} << (std::numeric_limits<size_t>::digits - 1);
    static constexpr size_t kActiveMask = ~kClosing;

    std::unique_ptr<IOutput> output_;
    std::atomic<IRenderSource*> source_{nullptr};
    std::atomic<size_t> renderState_{kClosing};
    DeviceFormat renderedFormat_;
    uint8_t lastDopMarker_ = 0;
    mutable std::mutex controlMutex_;
    uint64_t generation_ = 0;
    std::optional<DeviceFormat> activeFormat_;
    bool opened_ = false;
    bool started_ = false; // since the stream was opened
    // Formats the device accepted but could not start, refused from then on (Chord ASIO at 64 and 1411.2 kHz).
    std::vector<DeviceFormat> unstartable_;
};

} // namespace camel::audio
