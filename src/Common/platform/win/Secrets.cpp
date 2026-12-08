// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Secrets.h"

#include <windows.h>
#include <dpapi.h>

#include <stdexcept>

#include "Common/platform/win/WideText.h"

#pragma comment(lib, "crypt32.lib")

namespace camel::platform {

namespace {

DATA_BLOB onlyRead(const std::string& bytes) {
    return {DWORD(bytes.size()), reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data()))};
}

std::string takenFrom(BOOL done, const DATA_BLOB& made) {
    if (!done) throw std::runtime_error("DPAPI failed: " + std::to_string(GetLastError()));
    std::string result(reinterpret_cast<const char*>(made.pbData), made.cbData);
    SecureZeroMemory(made.pbData, made.cbData);
    LocalFree(made.pbData);
    return result;
}

} // namespace

std::string sealedForThisUser(const std::string& plain, const std::string& description) {
    const std::wstring wideDescription = toWide(description);
    DATA_BLOB in = onlyRead(plain);
    DATA_BLOB out{};
    const BOOL done = CryptProtectData(&in, wideDescription.c_str(), nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
    return takenFrom(done, out);
}

std::string openedForThisUser(const std::string& sealed) {
    DATA_BLOB in = onlyRead(sealed);
    DATA_BLOB out{};
    const BOOL done = CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
    return takenFrom(done, out);
}

} // namespace camel::platform
