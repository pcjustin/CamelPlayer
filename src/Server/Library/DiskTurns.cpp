// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/DiskTurns.h"

#include <algorithm>
#include <cwctype>

#include "Common/platform/Storage.h"
#include "Server/Library/LibraryIdentity.h"

namespace camel::server::library {

DiskTurns::Drive& DiskTurns::drive(const std::filesystem::path& file) {
    const auto key = storage_(file);
    std::lock_guard lock(mutex_);
    auto [found, added] = drives_.try_emplace(key);
    if (added) found->second.seeks = !key.empty() && seeks_(file);
    return found->second;
}

namespace {

std::wstring folded(const std::filesystem::path& path) {
    auto text = path.wstring();
    std::ranges::transform(text, text.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
    while (text.size() > 1 && text.back() == L'\\') text.pop_back();
    return text;
}

} // namespace

void DiskTurns::choose(const std::filesystem::path& root, std::optional<bool> oneAtATime) {
    std::lock_guard lock(mutex_);
    if (oneAtATime)
        chosen_[folded(root)] = *oneAtATime;
    else
        chosen_.erase(folded(root));
}

bool DiskTurns::seeks(const std::filesystem::path& file) {
    {
        const auto text = folded(file);
        std::lock_guard lock(mutex_);
        for (const auto& [root, oneAtATime] : chosen_)
            if (text.starts_with(root) && (text.size() == root.size() || text[root.size()] == L'\\')) return oneAtATime;
    }
    return drive(file).seeks;
}

std::unique_lock<std::mutex> DiskTurns::turn(const std::filesystem::path& file) {
    if (!seeks(file)) return {};
    return std::unique_lock(*drive(file).turn);
}

DiskTurns& diskTurns() {
    static DiskTurns turns(storageKey, platform::hasSeekPenalty);
    return turns;
}

} // namespace camel::server::library
