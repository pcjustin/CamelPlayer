// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <mutex>
#include <ranges>
#include <utility>
#include <vector>

#include "Common/util/AsciiCase.h"
#include "Engine/decode/DecoderImpl.h"

namespace camel::audio {
namespace {

std::mutex libraryLengthsMutex;
std::vector<std::pair<std::filesystem::path, LibraryLength>> libraryLengths; // the latest last

std::filesystem::path libraryLengthKey(const std::filesystem::path& path) {
    return path.lexically_normal();
}

} // namespace

std::optional<LibraryLength> libraryLength(const std::filesystem::path& path) {
    const std::filesystem::path key = libraryLengthKey(path);
    const std::scoped_lock lock(libraryLengthsMutex);
    for (const auto& [stored, length] : std::views::reverse(libraryLengths))
        if (sameIgnoringAsciiCase(stored, key)) return length;
    return std::nullopt;
}

void rememberLibraryLength(const std::filesystem::path& path, uint64_t frames, bool estimated) {
    constexpr size_t kKept = 8;
    const std::filesystem::path key = libraryLengthKey(path);
    const std::scoped_lock lock(libraryLengthsMutex);
    std::erase_if(libraryLengths, [&](const auto& e) { return sameIgnoringAsciiCase(e.first, key); });
    libraryLengths.emplace_back(key, LibraryLength{frames, estimated});
    if (libraryLengths.size() > kKept) libraryLengths.erase(libraryLengths.begin());
}

} // namespace camel::audio
