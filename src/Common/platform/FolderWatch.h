// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace camel::platform {

enum class FolderChangeKind : uint8_t { Appeared, Modified, Gone };

struct FolderChange {
    std::filesystem::path pathInFolder;
    FolderChangeKind kind = FolderChangeKind::Modified;
};

struct FolderChanges {
    std::vector<FolderChange> named;
    bool canBeWatchedOn = false;
};

class FolderWatch {
public:
    explicit FolderWatch(const std::filesystem::path& folder);
    ~FolderWatch();
    FolderWatch(const FolderWatch&) = delete;
    FolderWatch& operator=(const FolderWatch&) = delete;

    bool start();
    bool started() const;
    std::optional<FolderChanges> take();

    std::function<bool(const std::filesystem::path&)> wanted;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace camel::platform
