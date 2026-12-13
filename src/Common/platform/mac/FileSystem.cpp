// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/mac/FileSystem.h"

#include <sys/attr.h>
#include <unistd.h>
#include <uuid/uuid.h>

#include <cstdint>
#include <system_error>

namespace camel::platform {

namespace {

constexpr int64_t kFileTimeUnitsPerSecond = 10'000'000;
constexpr int64_t kSecondsFrom1601To1970 = 11'644'473'600;

int64_t fileTime(const timespec& time) {
    return (time.tv_sec + kSecondsFrom1601To1970) * kFileTimeUnitsPerSecond + time.tv_nsec / 100;
}

} // namespace

std::optional<struct statfs> mountOf(const std::filesystem::path& path) {
    std::error_code error;
    auto at = std::filesystem::absolute(path, error);
    if (error) return std::nullopt;
    for (;;) {
        struct statfs mount{};
        if (statfs(at.c_str(), &mount) == 0) return mount;
        if (at == at.parent_path()) return std::nullopt;
        at = at.parent_path();
    }
}

bool isLocal(const struct statfs& mount) {
    return (mount.f_flags & MNT_LOCAL) != 0;
}

std::string volumeUuid(const struct statfs& mount) {
    attrlist asked{.bitmapcount = ATTR_BIT_MAP_COUNT, .volattr = ATTR_VOL_INFO | ATTR_VOL_UUID};
    struct __attribute__((packed)) {
        uint32_t length;
        uuid_t value;
    } answer{};
    if (getattrlist(mount.f_mntonname, &asked, &answer, sizeof(answer), 0) != 0) return {};
    uuid_string_t text{};
    uuid_unparse_lower(answer.value, text);
    return text;
}

std::string volumeName(const struct statfs& mount) {
    attrlist asked{.bitmapcount = ATTR_BIT_MAP_COUNT, .volattr = ATTR_VOL_INFO | ATTR_VOL_NAME};
    struct __attribute__((packed)) {
        uint32_t length;
        attrreference_t name;
        char text[1024];
    } answer{};
    if (getattrlist(mount.f_mntonname, &asked, &answer, sizeof(answer), 0) != 0) return {};
    const char* name = reinterpret_cast<const char*>(&answer.name) + answer.name.attr_dataoffset;
    return std::string(name, answer.name.attr_length > 0 ? answer.name.attr_length - 1 : 0);
}

FileVersion versionOfStat(const struct stat& info) {
    FileVersion version;
    version.size = info.st_size;
    version.mtime = fileTime(info.st_mtimespec);
    version.volume = info.st_dev;
    version.created = fileTime(info.st_birthtimespec);
    const uint64_t index = info.st_ino;
    version.index.assign(reinterpret_cast<const uint8_t*>(&index), reinterpret_cast<const uint8_t*>(&index) + sizeof(index));
    version.legacyIndex = version.index;
    return version;
}

} // namespace camel::platform
