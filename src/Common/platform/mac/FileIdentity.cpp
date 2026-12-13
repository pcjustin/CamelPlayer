// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FileIdentity.h"

#include <sys/mount.h>
#include <sys/stat.h>

#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "Common/platform/mac/FileSystem.h"

namespace camel::platform {

namespace {

// Only these keep an inode number for the life of a file; FAT and exFAT derive it from where the entry sits.
bool keepsFileNumbers(const struct statfs& mount) {
    return strcmp(mount.f_fstypename, "apfs") == 0 || strcmp(mount.f_fstypename, "hfs") == 0;
}

std::string localVolumeKey(dev_t device, const struct statfs& mount) {
    static std::mutex mutex;
    static std::map<std::pair<dev_t, std::string>, std::string> keys;
    const auto volume = std::pair(device, std::string(mount.f_mntonname));
    {
        std::scoped_lock lock(mutex);
        if (const auto found = keys.find(volume); found != keys.end()) return found->second;
    }
    std::string key = keepsFileNumbers(mount) ? volumeUuid(mount) : std::string();
    std::scoped_lock lock(mutex);
    keys.emplace(volume, key);
    return key;
}

} // namespace

FileVersion versionOf(const FileHandle& file, const std::filesystem::path&) {
    const int fd = int(file.native());
    struct stat info{};
    if (fstat(fd, &info) != 0) throw std::runtime_error("cannot read file identity");
    if (S_ISLNK(info.st_mode)) throw std::runtime_error("a link is not a file identity");
    FileVersion out = versionOfStat(info);
    struct statfs mount{};
    if (fstatfs(fd, &mount) == 0 && isLocal(mount)) out.volumeKey = localVolumeKey(info.st_dev, mount);
    return out;
}

bool isFolderItself(const FileHandle& file) {
    struct stat info{};
    return fstat(int(file.native()), &info) == 0 && S_ISDIR(info.st_mode);
}

} // namespace camel::platform
