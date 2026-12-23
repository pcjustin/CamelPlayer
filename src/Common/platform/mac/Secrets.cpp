// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Secrets.h"

#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonHMAC.h>
#include <fcntl.h>
#include <strings.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>

#include "Common/platform/Folders.h"

namespace camel::platform {

namespace {

// One random key in a file only this user may read (0600) seals every secret (AES-256-CBC, then HMAC-SHA-256 over IV
// and ciphertext): the protection DPAPI gives on Windows. The Keychain would ask the user again after every update of an
// app signed without a Developer ID.
constexpr size_t kCipherKeyBytes = kCCKeySizeAES256;
constexpr size_t kMacKeyBytes = 32;
constexpr size_t kIvBytes = kCCBlockSizeAES128;
constexpr size_t kMacBytes = CC_SHA256_DIGEST_LENGTH;
using Key = std::array<uint8_t, kCipherKeyBytes + kMacKeyBytes>;

[[noreturn]] void fail(const char* what) {
    throw std::runtime_error(std::string("secret ") + what);
}

// Beside the data folder, whose files may be moved elsewhere and leave it empty.
std::filesystem::path keyFile() {
    const auto folder = defaultDataFolder();
    if (folder.empty()) fail("key has no folder");
    return folder.parent_path() / "CamelPlayer.key";
}

bool readKey(const std::filesystem::path& file, Key& key) {
    const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const ssize_t read = ::read(fd, key.data(), key.size());
    close(fd);
    if (read != ssize_t(key.size())) fail("key is damaged");
    return true;
}

// Written whole under another name and linked into place, so a program reading at the same time never sees half of it
// and two making one at once keep the first.
void makeKey(const std::filesystem::path& file) {
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::string temporary = (file.parent_path() / "CamelPlayer.key.XXXXXX").native();
    const int fd = mkstemp(temporary.data());
    if (fd < 0) fail("key cannot be made");
    Key key{};
    arc4random_buf(key.data(), key.size());
    const bool written = write(fd, key.data(), key.size()) == ssize_t(key.size()) && fsync(fd) == 0;
    close(fd);
    if (written && link(temporary.c_str(), file.c_str()) != 0 && errno != EEXIST) {
        unlink(temporary.c_str());
        fail("key cannot be made");
    }
    unlink(temporary.c_str());
    if (!written) fail("key cannot be made");
}

Key keyOfThisUser(bool makeIfMissing) {
    const auto file = keyFile();
    Key key{};
    if (readKey(file, key)) return key;
    if (!makeIfMissing) fail("key is not available");
    makeKey(file);
    if (!readKey(file, key)) fail("key is not available");
    return key;
}

std::array<uint8_t, kMacBytes> macOf(const Key& key, const std::string& ivAndCipher) {
    std::array<uint8_t, kMacBytes> mac{};
    CCHmac(kCCHmacAlgSHA256, key.data() + kCipherKeyBytes, kMacKeyBytes, ivAndCipher.data(), ivAndCipher.size(), mac.data());
    return mac;
}

std::string crypted(CCOperation operation, const Key& key, const void* iv, const void* data, size_t size) {
    std::string out(size + kCCBlockSizeAES128, '\0');
    size_t written = 0;
    if (CCCrypt(operation, kCCAlgorithmAES, kCCOptionPKCS7Padding, key.data(), kCipherKeyBytes, iv, data, size, out.data(),
                out.size(), &written) != kCCSuccess)
        fail("cannot be sealed or opened");
    out.resize(written);
    return out;
}

} // namespace

std::string sealedForThisUser(const std::string& plain, const std::string&) {
    const Key key = keyOfThisUser(true);
    std::string sealed(kIvBytes, '\0');
    arc4random_buf(sealed.data(), kIvBytes);
    sealed += crypted(kCCEncrypt, key, sealed.data(), plain.data(), plain.size());
    const auto mac = macOf(key, sealed);
    sealed.append(reinterpret_cast<const char*>(mac.data()), mac.size());
    return sealed;
}

std::string openedForThisUser(const std::string& sealed) {
    if (sealed.size() < kIvBytes + kCCBlockSizeAES128 + kMacBytes) fail("is damaged");
    const Key key = keyOfThisUser(false);
    const std::string ivAndCipher = sealed.substr(0, sealed.size() - kMacBytes);
    const auto mac = macOf(key, ivAndCipher);
    if (timingsafe_bcmp(mac.data(), sealed.data() + ivAndCipher.size(), kMacBytes) != 0) fail("is damaged");
    return crypted(kCCDecrypt, key, ivAndCipher.data(), ivAndCipher.data() + kIvBytes, ivAndCipher.size() - kIvBytes);
}

} // namespace camel::platform
