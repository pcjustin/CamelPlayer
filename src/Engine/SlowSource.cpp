// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/SlowSource.h"

#include <algorithm>
#include <mutex>

#include "Common/TrackPart.h"
#include "Common/platform/Storage.h"
#include "Common/platform/TextFolding.h"
#include "Common/util/AsciiCase.h"

namespace camel::audio {
namespace {

// The read rate varies; the buffer allows for it to fall this much below what was measured.
constexpr double kMargin = 1.08;
constexpr double kSpareSeconds = 2.0;

struct SlowShare {
    std::mutex mutex;
    std::filesystem::path folder;
    double rate = 0;
};

SlowShare& slowShare() {
    static SlowShare share;
    return share;
}

std::optional<double> slowShareRate(const std::filesystem::path& path) {
    auto& share = slowShare();
    std::scoped_lock lock(share.mutex);
    if (share.folder.empty() || !startsIgnoringAsciiCase(path, share.folder)) return std::nullopt;
    return share.rate;
}

} // namespace

void setSlowShareForTest(const std::filesystem::path& folder, double bytesPerSecond) {
    auto& share = slowShare();
    std::scoped_lock lock(share.mutex);
    share.folder = folder;
    share.rate = bytesPerSecond;
}

std::filesystem::path shareOf(const std::filesystem::path& path) {
    if (slowShareRate(path)) {
        std::scoped_lock lock(slowShare().mutex);
        return platform::lowercasedPath(slowShare().folder);
    }
    return platform::networkServerOf(audioFileOf(path));
}

bool onNetworkShare(const std::filesystem::path& path) {
    return slowShareRate(path) || platform::isSpelledOnNetwork(audioFileOf(path));
}

std::optional<double> measureReadRate(const std::filesystem::path& path, uint64_t offset, uint64_t bytes) {
    if (const auto rate = slowShareRate(path)) return *rate;
    return platform::uncachedBytesPerSecond(audioFileOf(path), offset, bytes);
}

double bufferSeconds(double remainingSeconds, double fillRatio) {
    if (fillRatio >= kFastEnough || remainingSeconds <= 0) return 0.0;
    return remainingSeconds * std::max(0.0, 1.0 - fillRatio / kMargin) + kSpareSeconds;
}

} // namespace camel::audio
