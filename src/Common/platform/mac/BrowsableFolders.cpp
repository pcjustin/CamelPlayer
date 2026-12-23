// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/BrowsableFolders.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <cerrno>
#include <memory>
#include <stdexcept>
#include <string_view>

#include "Common/platform/mac/FileSystem.h"

namespace camel::platform {

namespace {

CFStringRef cfText(const std::string& text) {
    return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()), CFIndex(text.size()),
                                   kCFStringEncodingUTF8, false);
}

} // namespace

// The startup disk and what the Finder shows under /Volumes: other disks, disk images and mounted shares.
std::vector<BrowsableFolder> drives() {
    struct statfs* mounts = nullptr;
    const int count = getmntinfo_r_np(&mounts, MNT_NOWAIT);
    const std::unique_ptr<struct statfs, decltype(&free)> kept(mounts, free);
    std::vector<BrowsableFolder> out;
    for (int i = 0; i < count; i++) {
        const auto& mount = mounts[i];
        const std::string_view at = mount.f_mntonname;
        if ((at != "/" && !at.starts_with("/Volumes/")) || (mount.f_flags & MNT_DONTBROWSE)) continue;
        const bool computerMayBeAsleep = !isLocal(mount);
        std::string name = computerMayBeAsleep ? std::string() : volumeName(mount);
        if (name.empty()) name = std::filesystem::path(at).filename().string();
        out.push_back({name, std::filesystem::path(at)});
    }
    return out;
}

// The Mac reaches a share only once it is mounted under /Volumes, so no path names a computer alone.
bool namesComputer(const std::filesystem::path&) {
    return false;
}

std::vector<BrowsableFolder> sharesOf(const std::filesystem::path&) {
    return {};
}

std::vector<BrowsableFolder> shownFoldersIn(const std::filesystem::path& folder) {
    const std::unique_ptr<DIR, decltype(&closedir)> listing(opendir(folder.c_str()), closedir);
    if (!listing) throw std::runtime_error(folder.string() + " cannot be listed (" + std::to_string(errno) + ")");
    std::vector<BrowsableFolder> out;
    while (const dirent* found = readdir(listing.get())) {
        if (found->d_name[0] == '.') continue;
        struct stat info{};
        if (fstatat(dirfd(listing.get()), found->d_name, &info, 0) != 0 || !S_ISDIR(info.st_mode) || (info.st_flags & UF_HIDDEN))
            continue;
        out.push_back({found->d_name, folder / found->d_name});
    }
    return out;
}

bool isBeforeInNameOrder(const std::string& a, const std::string& b) {
    const CFStringRef first = cfText(a), second = cfText(b);
    const bool before = first && second
                            ? CFStringCompare(first, second,
                                              kCFCompareCaseInsensitive | kCFCompareNonliteral | kCFCompareLocalized |
                                                  kCFCompareNumerically | kCFCompareWidthInsensitive) == kCFCompareLessThan
                            : a < b;
    if (first) CFRelease(first);
    if (second) CFRelease(second);
    return before;
}

} // namespace camel::platform
