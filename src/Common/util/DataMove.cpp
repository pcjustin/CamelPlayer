// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/util/DataMove.h"

#include <fstream>
#include <vector>

#include "Common/platform/Files.h"
#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Storage.h"
#include "Common/util/FolderWalk.h"

namespace camel {

namespace fs = std::filesystem;

namespace {

bool within(const fs::path& outer, const fs::path& inner) {
    std::error_code error;
    const auto a = fs::weakly_canonical(outer, error), b = fs::weakly_canonical(inner, error);
    for (auto at = b; !at.empty(); at = at.parent_path()) {
        if (sameFolder(a, at)) return true;
        if (at == at.parent_path()) break;
    }
    return false;
}

bool empty(const fs::path& folder) {
    std::error_code error;
    return fs::directory_iterator(folder, error) == fs::directory_iterator() && !error;
}

std::string systemError(const char* what, const fs::path& path, platform::SystemError code) {
    return std::string(what) + " " + utf8Of(path) + ": " + std::system_category().message(int(code));
}

bool sameContent(const fs::path& a, const fs::path& b, uint64_t& done, uint64_t total,
                 const std::function<void(uint64_t, uint64_t)>& progress) {
    std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
    if (!x || !y) return false;
    std::vector<char> p(1 << 20), q(1 << 20);
    while (x && y) {
        x.read(p.data(), std::streamsize(p.size()));
        y.read(q.data(), std::streamsize(q.size()));
        if (x.gcount() != y.gcount() || !std::equal(p.begin(), p.begin() + x.gcount(), q.begin())) return false;
        done += uint64_t(x.gcount());
        if (progress) progress(done, total);
    }
    return x.eof() && y.eof();
}

} // namespace

bool holdsData(const fs::path& folder) {
    std::error_code error;
    return fs::exists(folder / L"settings.json", error) || fs::exists(folder / L"library.db", error);
}

DataMoveRefusal refusalToMoveData(const fs::path& from, const fs::path& to) {
    if (sameFolder(from, to)) return DataMoveRefusal::Same;
    if (within(from, to) || within(to, from)) return DataMoveRefusal::Inside;
    if (platform::isOnNetwork(to)) return DataMoveRefusal::Network;
    if (holdsData(to)) return DataMoveRefusal::None;
    std::error_code error;
    if (fs::exists(to, error) && !empty(to)) return DataMoveRefusal::NotEmpty;
    // Made and removed again: the folder is checked by writing a file in it.
    fs::path made;
    for (auto at = to; at.has_relative_path() && !fs::exists(at, error); at = at.parent_path()) made = at;
    fs::create_directories(to, error);
    const bool writable = platform::mayWriteIn(to);
    const auto space = writable ? fs::space(to, error) : fs::space_info{};
    const bool room = writable && !error && space.available > sizeOnDisk(from);
    if (!made.empty()) fs::remove_all(made, error);
    if (!writable) return DataMoveRefusal::NotWritable;
    return room ? DataMoveRefusal::None : DataMoveRefusal::NoRoom;
}

bool leaveMovePending(const fs::path& data, const fs::path& to) {
    std::ofstream out(data / kMovePending, std::ios::binary | std::ios::trunc);
    out << utf8Of(to);
    out.close();
    return bool(out);
}

std::optional<std::string> copyData(const fs::path& from, const fs::path& to,
                                    const std::function<void(uint64_t, uint64_t)>& progress, std::string* reason) {
    const auto because = [reason](const char* why, std::string text) {
        if (reason) *reason = why;
        return text;
    };
    std::error_code error;
    if (fs::exists(to, error) && !empty(to)) return because("notEmpty", utf8Of(to) + " is not empty");
    const bool made = !fs::exists(to, error);
    fs::create_directories(to, error);
    if (error) return because("write", systemError("cannot make", to, platform::SystemError(error.value())));
    std::vector<fs::path> files;
    uint64_t size = 0;
    std::optional<std::string> failure;
    for (fs::recursive_directory_iterator entry(from, error), end; !error && entry != end; entry.increment(error)) {
        const auto relative = entry->path().lexically_relative(from);
        if (relative == kMovePending) continue;
        if (entry->is_directory(error)) {
            fs::create_directories(to / relative, error);
        } else {
            files.push_back(relative);
            size += entry->file_size(error);
        }
        if (error) break;
    }
    if (error) failure = because("read", systemError("cannot read", from, platform::SystemError(error.value())));
    const uint64_t total = size * 2; // copied, then read back
    uint64_t done = 0;
    for (const auto& file : files) {
        if (failure) break;
        const auto tell = [&](uint64_t copied) {
            if (progress) progress(done + copied, total);
        };
        if (const auto problem = platform::copyToNewFile(from / file, to / file, tell)) {
            failure = because("copy", systemError("cannot copy", from / file, *problem));
            break;
        }
        done += fs::file_size(from / file, error);
    }
    for (const auto& file : files) {
        if (failure) break;
        if (!sameContent(from / file, to / file, done, total, progress))
            failure = because("differs", "the copy of " + utf8Of(from / file) + " differs from it");
    }
    if (failure) {
        removeEntries(to);
        if (made) fs::remove(to, error);
    }
    return failure;
}

} // namespace camel
