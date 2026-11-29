// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/util/DataMove.h"

#include <windows.h>
#include <shlwapi.h>

#include <fstream>
#include <vector>

#include "Common/util/ChosenDataFolder.h"
#include "Common/util/FolderWalk.h"
#include "Common/util/Text.h"

#pragma comment(lib, "shlwapi.lib")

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

bool onNetwork(const fs::path& folder) {
    const std::wstring text = fs::absolute(folder).wstring();
    if (_wcsnicmp(text.c_str(), L"\\\\?\\UNC\\", 8) == 0 || PathIsNetworkPathW(text.c_str())) return true;
    const std::wstring root = fs::absolute(folder).root_path().wstring();
    return !root.empty() && GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
}

bool empty(const fs::path& folder) {
    std::error_code error;
    return fs::directory_iterator(folder, error) == fs::directory_iterator() && !error;
}

std::string systemError(const char* what, const fs::path& path, DWORD code) {
    return std::string(what) + " " + toUtf8(path.wstring()) + ": " + std::system_category().message(int(code));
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

struct Copying {
    uint64_t before = 0, total = 0;
    const std::function<void(uint64_t, uint64_t)>* progress = nullptr;
};

DWORD CALLBACK copied(LARGE_INTEGER, LARGE_INTEGER done, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE,
                      LPVOID data) {
    const auto& c = *static_cast<Copying*>(data);
    if (*c.progress) (*c.progress)(c.before + uint64_t(done.QuadPart), c.total);
    return PROGRESS_CONTINUE;
}

} // namespace

bool holdsData(const fs::path& folder) {
    std::error_code error;
    return fs::exists(folder / L"settings.json", error) || fs::exists(folder / L"library.db", error);
}

DataMoveRefusal refusalToMoveData(const fs::path& from, const fs::path& to) {
    if (sameFolder(from, to)) return DataMoveRefusal::Same;
    if (within(from, to) || within(to, from)) return DataMoveRefusal::Inside;
    if (onNetwork(to)) return DataMoveRefusal::Network;
    if (holdsData(to)) return DataMoveRefusal::None;
    std::error_code error;
    if (fs::exists(to, error) && !empty(to)) return DataMoveRefusal::NotEmpty;
    // Made and removed again: the folder is checked by writing a file in it.
    fs::path made;
    for (auto at = to; at.has_relative_path() && !fs::exists(at, error); at = at.parent_path()) made = at;
    fs::create_directories(to, error);
    const HANDLE probe = CreateFileW((to / L"camelplayer-write-check").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    const bool writable = probe != INVALID_HANDLE_VALUE;
    if (writable) CloseHandle(probe);
    ULARGE_INTEGER free{};
    const bool room = writable && GetDiskFreeSpaceExW(to.c_str(), &free, nullptr, nullptr) && free.QuadPart > sizeOnDisk(from);
    if (!made.empty()) fs::remove_all(made, error);
    if (!writable) return DataMoveRefusal::NotWritable;
    return room ? DataMoveRefusal::None : DataMoveRefusal::NoRoom;
}

bool leaveMovePending(const fs::path& data, const fs::path& to) {
    std::ofstream out(data / kMovePending, std::ios::binary | std::ios::trunc);
    out << toUtf8(to.wstring());
    out.close();
    return bool(out);
}

std::optional<std::string> copyData(const fs::path& from, const fs::path& to,
                                    const std::function<void(uint64_t, uint64_t)>& progress) {
    std::error_code error;
    if (fs::exists(to, error) && !empty(to)) return toUtf8(to.wstring()) + " is not empty";
    const bool made = !fs::exists(to, error);
    fs::create_directories(to, error);
    if (error) return systemError("cannot make", to, DWORD(error.value()));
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
    if (error) failure = systemError("cannot read", from, DWORD(error.value()));
    const uint64_t total = size * 2; // copied, then read back
    uint64_t done = 0;
    for (const auto& file : files) {
        if (failure) break;
        Copying c{done, total, &progress};
        if (!CopyFileExW((from / file).c_str(), (to / file).c_str(), copied, &c, nullptr, COPY_FILE_FAIL_IF_EXISTS)) {
            failure = systemError("cannot copy", from / file, GetLastError());
            break;
        }
        done += fs::file_size(from / file, error);
    }
    for (const auto& file : files) {
        if (failure) break;
        if (!sameContent(from / file, to / file, done, total, progress))
            failure = "the copy of " + toUtf8((from / file).wstring()) + " differs from it";
    }
    if (failure) {
        removeEntries(to);
        if (made) fs::remove(to, error);
    }
    return failure;
}

} // namespace camel
