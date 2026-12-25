// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Folders.h"

#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <pwd.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <string>

#include "Common/platform/TextFolding.h"

namespace camel {

namespace {

const CFStringRef kFolderValue = CFSTR("DataFolder");

struct Owned {
    CFTypeRef ref;
    ~Owned() {
        if (ref) CFRelease(ref);
    }
};

CFStringRef cfText(const std::string& text) {
    return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()), CFIndex(text.size()),
                                   kCFStringEncodingUTF8, false);
}

CFStringRef dataFolderDomain() {
    const char* key = std::getenv("CAMELPLAYER_KEY");
    return cfText(key && *key ? key : "CamelPlayer");
}

std::filesystem::path homeFolder() {
    if (const char* home = std::getenv("HOME"); home && *home) return home;
    passwd entry{};
    passwd* user = nullptr;
    std::array<char, 4096> text;
    getpwuid_r(getuid(), &entry, text.data(), text.size(), &user);
    return user && user->pw_dir ? std::filesystem::path(user->pw_dir) : std::filesystem::path();
}

std::filesystem::path withoutClosingSeparators(const std::filesystem::path& folder) {
    auto text = folder.lexically_normal().native();
    while (text.size() > 1 && text.ends_with('/')) text.pop_back();
    return text;
}

bool createdForWriting(const std::filesystem::path& probe) {
    const int file = open(probe.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (file < 0) return false;
    close(file);
    unlink(probe.c_str());
    return true;
}

} // namespace

std::filesystem::path defaultDataFolder() {
    const auto home = homeFolder();
    return home.empty() ? home : home / "Library" / "Application Support" / "CamelPlayer";
}

std::filesystem::path defaultDataFolderWithItsParentMade() {
    auto folder = defaultDataFolder();
    std::error_code error;
    if (!folder.empty()) std::filesystem::create_directories(folder.parent_path(), error);
    return folder;
}

bool sameFolder(const std::filesystem::path& a, const std::filesystem::path& b) {
    return platform::sameIgnoringCase(withoutClosingSeparators(a), withoutClosingSeparators(b));
}

std::filesystem::path chosenDataFolder() {
    const Owned domain{dataFolderDomain()};
    const auto domainText = static_cast<CFStringRef>(domain.ref);
    CFPreferencesAppSynchronize(domainText);
    const Owned value{CFPreferencesCopyAppValue(kFolderValue, domainText)};
    if (!value.ref || CFGetTypeID(value.ref) != CFStringGetTypeID()) return {};
    const auto text = static_cast<CFStringRef>(value.ref);
    std::string folder(size_t(CFStringGetMaximumSizeForEncoding(CFStringGetLength(text), kCFStringEncodingUTF8)) + 1, '\0');
    if (!CFStringGetCString(text, folder.data(), CFIndex(folder.size()), kCFStringEncodingUTF8)) return {};
    folder.resize(folder.find('\0'));
    return folder;
}

bool chooseDataFolder(const std::filesystem::path& folder) {
    const Owned domain{dataFolderDomain()};
    const auto domainText = static_cast<CFStringRef>(domain.ref);
    if (folder.empty() || sameFolder(folder, defaultDataFolder())) {
        CFPreferencesSetAppValue(kFolderValue, nullptr, domainText);
    } else {
        const Owned text{cfText(folder.native())};
        if (!text.ref) return false;
        CFPreferencesSetAppValue(kFolderValue, text.ref, domainText);
    }
    return CFPreferencesAppSynchronize(domainText);
}

namespace platform {

std::filesystem::path temporaryFolder() {
    std::error_code error;
    auto folder = std::filesystem::temp_directory_path(error);
    return error ? std::filesystem::path() : folder;
}

bool mayWriteIn(const std::filesystem::path& folder) {
    return createdForWriting(folder / "camelplayer-write-check");
}

bool onlyAdministratorMayWriteIn(const std::filesystem::path& folder) {
    if (createdForWriting(folder / "camelplayer-update-check")) return false;
    return errno == EACCES || errno == EPERM;
}

} // namespace platform

} // namespace camel
