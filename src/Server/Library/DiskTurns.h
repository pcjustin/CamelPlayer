// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace camel::server::library {

// One reader at a time on a drive with a seek penalty: the library's readers (the scan, fingerprints, covers, loudness and
// waveforms) each take the drive's turn for a file, so a hard disk reads one file after another instead of seeking between
// several at once. Any other drive, an SSD or a share, gives no turn and keeps its parallel reads. A library folder can be
// set either way, as a share whose disks the system cannot see (a NAS of hard disks read one at a time to keep it quiet).
class DiskTurns {
public:
    using StorageOf = std::function<std::string(const std::filesystem::path&)>;
    using Seeks = std::function<bool(const std::filesystem::path&)>;
    DiskTurns(StorageOf storage, Seeks seeks) : storage_(std::move(storage)), seeks_(std::move(seeks)) {}

    // Whether `file` is read one at a time: as its library folder is set, else as the system says of its drive, asked once.
    bool seeks(const std::filesystem::path& file);
    // Sets the library folder `root` to be read one at a time or not; nothing goes back to what its drive says.
    void choose(const std::filesystem::path& root, std::optional<bool> oneAtATime);
    // Holds the turn of the drive of `file` while it lives; holds nothing on a drive that does not seek.
    std::unique_lock<std::mutex> turn(const std::filesystem::path& file);

private:
    struct Drive {
        bool seeks = false;
        std::unique_ptr<std::mutex> turn = std::make_unique<std::mutex>();
    };
    Drive& drive(const std::filesystem::path& file);

    StorageOf storage_;
    Seeks seeks_;
    std::mutex mutex_;
    std::map<std::string, Drive> drives_;
    std::map<std::filesystem::path, bool> chosen_; // by the library folder's path, lowercased
};

// The process's turns, every library reader sharing them.
DiskTurns& diskTurns();

} // namespace camel::server::library
