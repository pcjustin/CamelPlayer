// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "Common/platform/Secrets.h"

#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonHMAC.h>
#include <Security/Security.h>
#include <strings.h>

#include <array>
#include <cstdlib>
#include <stdexcept>

namespace camel::platform {

namespace {

// One random key in the user's Keychain seals every secret (AES-256-CBC, then HMAC-SHA-256 over IV and ciphertext),
// so saving again adds no Keychain item. Any program of this user reads the key without a prompt, as DPAPI lets any
// program of the Windows user open what it sealed; a key only the program that made it could read would ask the user
// after every rebuild, and stop the tests waiting for an answer.
constexpr size_t kCipherKeyBytes = kCCKeySizeAES256;
constexpr size_t kMacKeyBytes = 32;
constexpr size_t kIvBytes = kCCBlockSizeAES128;
constexpr size_t kMacBytes = CC_SHA256_DIGEST_LENGTH;
using Key = std::array<uint8_t, kCipherKeyBytes + kMacKeyBytes>;

struct Owned {
    CFTypeRef ref;
    ~Owned() {
        if (ref) CFRelease(ref);
    }
};

[[noreturn]] void fail(const char* what, OSStatus status = 0) {
    throw std::runtime_error(std::string("Keychain secret ") + what + (status ? ": " + std::to_string(status) : ""));
}

CFMutableDictionaryRef keyQuery() {
    CFMutableDictionaryRef query =
        CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("CamelPlayer"));
    CFDictionarySetValue(query, kSecAttrAccount, CFSTR("Secrets key"));
    return query;
}

OSStatus storedKey(Key& key) {
    const Owned query{keyQuery()};
    const auto dictionary = static_cast<CFMutableDictionaryRef>(const_cast<void*>(query.ref));
    CFDictionarySetValue(dictionary, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(dictionary, kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef found = nullptr;
    const OSStatus status = SecItemCopyMatching(dictionary, &found);
    const Owned data{found};
    if (status != errSecSuccess) return status;
    if (CFGetTypeID(found) != CFDataGetTypeID() || size_t(CFDataGetLength(static_cast<CFDataRef>(found))) != key.size())
        fail("key is damaged");
    CFDataGetBytes(static_cast<CFDataRef>(found), CFRangeMake(0, CFIndex(key.size())), key.data());
    return status;
}

SecAccessRef accessForEveryProgramOfThisUser() {
    SecAccessRef access = nullptr;
    if (SecAccessCreate(CFSTR("CamelPlayer secrets"), nullptr, &access) != errSecSuccess) fail("access cannot be made");
    const Owned lists{SecAccessCopyMatchingACLList(access, kSecACLAuthorizationDecrypt)};
    const auto acls = static_cast<CFArrayRef>(lists.ref);
    for (CFIndex i = 0; acls && i < CFArrayGetCount(acls); ++i)
        SecACLSetContents(static_cast<SecACLRef>(const_cast<void*>(CFArrayGetValueAtIndex(acls, i))), nullptr,
                          CFSTR("CamelPlayer secrets"), 0);
    return access;
}

Key keyOfThisUser(bool makeIfMissing) {
    Key key{};
    OSStatus status = storedKey(key);
    if (status == errSecItemNotFound && makeIfMissing) {
        arc4random_buf(key.data(), key.size());
        const Owned query{keyQuery()};
        const auto dictionary = static_cast<CFMutableDictionaryRef>(const_cast<void*>(query.ref));
        const Owned data{CFDataCreate(nullptr, key.data(), CFIndex(key.size()))};
        CFDictionarySetValue(dictionary, kSecValueData, data.ref);
        CFDictionarySetValue(dictionary, kSecAttrLabel, CFSTR("CamelPlayer secrets"));
        const Owned access{accessForEveryProgramOfThisUser()};
        CFDictionarySetValue(dictionary, kSecAttrAccess, access.ref);
        status = SecItemAdd(dictionary, nullptr);
        if (status == errSecDuplicateItem) status = storedKey(key);
    }
    if (status != errSecSuccess) fail("key is not available", status);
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
