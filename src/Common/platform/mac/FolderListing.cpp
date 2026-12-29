// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FolderListing.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <utility>

#include "Common/platform/mac/FileSystem.h"

namespace camel::platform {

namespace {

using Folder = std::unique_ptr<DIR, decltype(&closedir)>;

bool namesFolderItselfOrParent(const char* name) {
    return strcmp(name, ".") == 0 || strcmp(name, "..") == 0;
}

FolderEntry entryOf(int folder, const dirent& listed, bool withVersion) {
    FolderEntry entry;
    entry.name = listed.d_name;
    struct stat info{};
    if (fstatat(folder, listed.d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
        entry.folder = listed.d_type == DT_DIR;
        entry.link = listed.d_type == DT_LNK;
        return entry;
    }
    entry.link = S_ISLNK(info.st_mode);
    entry.onlineOnly = (info.st_flags & SF_DATALESS) != 0;
    struct stat target{};
    entry.folder =
        entry.link ? fstatat(folder, listed.d_name, &target, 0) == 0 && S_ISDIR(target.st_mode) : S_ISDIR(info.st_mode);
    if (withVersion && !entry.folder && !entry.link) entry.version = versionOfStat(info);
    return entry;
}

template <typename Take> bool listEntries(DIR* folder, bool withVersions, const Take& take) {
    for (;;) {
        errno = 0;
        const dirent* listed = readdir(folder);
        if (!listed) return false;
        if (namesFolderItselfOrParent(listed->d_name)) continue;
        auto entry = entryOf(dirfd(folder), *listed, withVersions);
        if (!take(entry)) return true;
    }
}

} // namespace

std::optional<std::vector<FolderEntry>> entriesWithVersions(const FileHandle& folder, const std::function<bool()>& cancelled) {
    struct stat directory{};
    if (fstat(int(folder.native()), &directory) != 0 || !S_ISDIR(directory.st_mode)) return std::nullopt;
    const int own = fcntl(int(folder.native()), F_DUPFD_CLOEXEC, 0);
    if (own < 0) return std::nullopt;
    const Folder listing(fdopendir(own), closedir);
    if (!listing) {
        close(own);
        return std::nullopt;
    }
    rewinddir(listing.get());
    std::vector<FolderEntry> result;
    bool stopped = cancelled();
    if (!stopped)
        stopped = listEntries(listing.get(), true, [&](FolderEntry& entry) {
            result.push_back(std::move(entry));
            return !cancelled();
        });
    if (stopped || errno) return std::nullopt;
    return result;
}

ListingResult listFolder(const std::filesystem::path& folder, const std::function<bool(FolderEntry&)>& takeAndGoOn) {
    const Folder listing(opendir(folder.c_str()), closedir);
    if (!listing) return {ListingEnd::Refused, SystemError(errno)};
    if (listEntries(listing.get(), false, takeAndGoOn)) return {ListingEnd::Stopped, 0};
    return {errno ? ListingEnd::Interrupted : ListingEnd::Whole, SystemError(errno)};
}

bool isInRecycleBin(const std::filesystem::path& folder) {
    return std::ranges::any_of(folder, [](const auto& part) { return part == ".Trash" || part == ".Trashes"; });
}

} // namespace camel::platform
