// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <set>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Common/settings/Settings.h"
#include "Server/Library/LibraryStore.h"

namespace camel::server {

enum class FileProblemKind : uint8_t {
    None = 0,
    Unreadable,
    Damaged,
    CutShort,
    ChecksumMismatch,
};

struct FileVerdict {
    bool cancelled = false;
    std::optional<FileProblemKind> kind;
    std::string detail;
};
FileVerdict checkFile(const std::filesystem::path& file, const std::function<bool()>& cancelled = {});

struct FileProblem {
    int64_t file = 0;
    std::string path;
    FileProblemKind kind = FileProblemKind::Damaged;
    std::string detail;
    int64_t checkedAt = 0;
};

struct FileCheckProgress {
    bool running = false;
    bool monthly = false;
    int64_t checked = 0;
    int64_t total = 0;
    int64_t problems = 0;
    int64_t completed = 0;
};

std::vector<FileProblem> fileProblems(const LibraryStore& store);
// The second its first damaged part is at, as checkFile left it in `detail`; nothing when it left none.
std::optional<int64_t> firstDamageAt(const std::string& detail);

class FileChecker {
public:
    struct Options {
        std::function<PlaybackReads()> playback;
        std::function<int64_t()> now;
    };

    FileChecker(LibraryStore& store, Options options);
    ~FileChecker();
    FileChecker(const FileChecker&) = delete;
    FileChecker& operator=(const FileChecker&) = delete;

    void check(bool start);
    void setMonthly(bool monthly);
    FileCheckProgress progress() const;

private:
    void run(const std::stop_token& stop);
    bool checkSome(const std::stop_token& stop, int64_t started, bool monthly);

    LibraryStore& store_;
    Options options_;
    std::set<int64_t> reached_;
    int64_t reachedIn_ = 0;
    std::jthread thread_;
};

} // namespace camel::server
