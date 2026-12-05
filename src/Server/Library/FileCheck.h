// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The library's files checked whole (OP-R147): each read to its end as playback would, a FLAC's audio compared with the
// MD5 its STREAMINFO keeps, to find files a failing disk or a NAS damaged or cut short. Nothing is changed.
#pragma once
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
    None = 0,         // read whole without a problem; never listed
    Unreadable,       // it cannot be opened or its format is not known
    Damaged,          // its audio stops decoding before its end: damaged, or cut short, which a decoder cannot tell apart
    CutShort,         // it reads to an end before the length it declares
    ChecksumMismatch, // a FLAC whose audio differs from the MD5 it keeps
};

// What reading a file whole found: no kind when it read to its end; `cancelled` when it was stopped first.
struct FileVerdict {
    bool cancelled = false;
    std::optional<FileProblemKind> kind;
    std::string detail; // the decoder's own words, for the log and the report's tooltip
};
FileVerdict checkFile(const std::filesystem::path& file, const DecoderByFormat& decoders,
                      const std::function<bool()>& cancelled = {});

struct FileProblem {
    int64_t file = 0;
    std::string path;
    FileProblemKind kind = FileProblemKind::Damaged;
    std::string detail;
    int64_t checkedAt = 0; // seconds since 1970
};

struct FileCheckProgress {
    bool running = false;  // a check is under way, perhaps waiting for playback or a scan
    bool monthly = false;  // the library is checked again once a month while nothing plays
    int64_t checked = 0;   // files the check under way has read
    int64_t total = 0;     // the library's audio files
    int64_t problems = 0;  // files the latest checks found damaged
    int64_t completed = 0; // when the last whole check ended, seconds since 1970; 0 for never
};

// The files the latest checks found damaged, by folder.
std::vector<FileProblem> fileProblems(const LibraryStore& store);

class FileChecker {
public:
    struct Options {
        std::function<DecoderByFormat()> decoders;
        std::function<PlaybackReads()> playback;
        std::function<int64_t()> now; // seconds since 1970; tests set it
    };

    FileChecker(LibraryStore& store, Options options);
    ~FileChecker();
    FileChecker(const FileChecker&) = delete;
    FileChecker& operator=(const FileChecker&) = delete;

    // Starts a check of every file, or stops the one under way; one stopped starts over next time.
    void check(bool start);
    void setMonthly(bool monthly);
    FileCheckProgress progress() const;

private:
    void run(const std::stop_token& stop);
    bool checkSome(const std::stop_token& stop, int64_t started, bool monthly);

    LibraryStore& store_;
    Options options_;
    std::jthread thread_;
};

} // namespace camel::server
