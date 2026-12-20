// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Storage.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOBSD.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string_view>

#include "Common/platform/mac/FileSystem.h"

namespace camel::platform {

namespace {

constexpr uint64_t kMultipleOfEverySectorSize = uint64_t{64} * 1024;
constexpr size_t kReadAtOnce = 1024 * 1024;

std::string lowercased(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

// What a network mount names its share by: //user@server/share (SMB, AFP), server:/export (NFS), https://server/path
// (WebDAV); without the user and in lower case.
std::string shareOf(const struct statfs& mount) {
    std::string_view text = mount.f_mntfromname;
    if (const auto scheme = text.find("://"); scheme != std::string_view::npos) text.remove_prefix(scheme + 3);
    while (text.starts_with('/')) text.remove_prefix(1);
    const auto serverEnd = text.find_first_of("/:");
    if (const auto user = text.substr(0, serverEnd).rfind('@'); user != std::string_view::npos) text.remove_prefix(user + 1);
    return lowercased("//" + std::string(text));
}

} // namespace

bool hasSeekPenalty(const std::filesystem::path& path) {
    const auto mount = mountOf(path);
    if (!mount || !isLocal(*mount)) return false;
    std::string_view device = mount->f_mntfromname;
    if (!device.starts_with("/dev/")) return false;
    device.remove_prefix(5);
    const io_service_t media =
        IOServiceGetMatchingService(kIOMainPortDefault, IOBSDNameMatching(kIOMainPortDefault, 0, std::string(device).c_str()));
    if (!media) return false;
    const CFTypeRef found =
        IORegistryEntrySearchCFProperty(media, kIOServicePlane, CFSTR(kIOPropertyDeviceCharacteristicsKey), kCFAllocatorDefault,
                                        kIORegistryIterateRecursively | kIORegistryIterateParents);
    IOObjectRelease(media);
    if (!found) return false;
    bool rotational = false;
    if (CFGetTypeID(found) == CFDictionaryGetTypeID()) {
        const auto medium = CFDictionaryGetValue(static_cast<CFDictionaryRef>(found), CFSTR(kIOPropertyMediumTypeKey));
        rotational =
            medium && CFGetTypeID(medium) == CFStringGetTypeID() &&
            CFStringCompare(static_cast<CFStringRef>(medium), CFSTR(kIOPropertyMediumTypeRotationalKey), 0) == kCFCompareEqualTo;
    }
    CFRelease(found);
    return rotational;
}

bool isOnNetwork(const std::filesystem::path& path) {
    const auto mount = mountOf(path);
    return mount && !isLocal(*mount);
}

// A path on the Mac does not spell its storage, so this asks where it is mounted.
bool isSpelledOnNetwork(const std::filesystem::path& path) {
    return isOnNetwork(path);
}

std::filesystem::path networkServerOf(const std::filesystem::path& path) {
    const auto mount = mountOf(path);
    if (!mount || isLocal(*mount)) return {};
    const auto share = shareOf(*mount);
    return share.substr(0, share.find_first_of("/:", 2));
}

std::string storageIdentity(const std::filesystem::path& path) {
    const auto mount = mountOf(path);
    if (!mount) return {};
    if (!isLocal(*mount)) return shareOf(*mount);
    auto uuid = volumeUuid(*mount);
    return uuid.empty() ? std::string(mount->f_mntfromname) : uuid;
}

std::string volumeLabel(const std::filesystem::path& root) {
    const auto mount = mountOf(root);
    return mount ? volumeName(*mount) : std::string();
}

void dropFromCache(const std::filesystem::path& file) {
    const int opened = open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (opened < 0) return;
    struct stat status{};
    if (fstat(opened, &status) == 0 && status.st_size > 0) {
        const auto size = size_t(status.st_size);
        if (void* mapped = mmap(nullptr, size, PROT_READ, MAP_SHARED, opened, 0); mapped != MAP_FAILED) {
            msync(mapped, size, MS_INVALIDATE);
            munmap(mapped, size);
        }
    }
    close(opened);
}

std::optional<double> uncachedBytesPerSecond(const std::filesystem::path& file, uint64_t offset, uint64_t bytes) {
    const int opened = open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (opened < 0) return std::nullopt;
    fcntl(opened, F_NOCACHE, 1);
    const std::unique_ptr<void, decltype(&std::free)> buffer(std::aligned_alloc(kMultipleOfEverySectorSize, kReadAtOnce),
                                                             std::free);
    uint64_t read = 0;
    const auto start = std::chrono::steady_clock::now();
    if (buffer) {
        const uint64_t at = offset / kMultipleOfEverySectorSize * kMultipleOfEverySectorSize;
        while (read < bytes) {
            const ssize_t got = pread(opened, buffer.get(), kReadAtOnce, off_t(at + read));
            if (got <= 0) break;
            read += uint64_t(got);
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    close(opened);
    if (read < std::min<uint64_t>(bytes, kReadAtOnce) || seconds <= 0) return std::nullopt;
    return double(read) / seconds;
}

} // namespace camel::platform
