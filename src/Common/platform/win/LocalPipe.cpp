// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/LocalPipe.h"

#include <windows.h>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

std::string localPipeName(const std::string& name) {
    return R"(\\.\pipe\)" + name;
}

std::unique_ptr<LocalPipe> LocalPipe::open(const std::string& name) {
    const HANDLE pipe = CreateFileW(toWide(name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return nullptr;
    return std::unique_ptr<LocalPipe>(new LocalPipe(pipe));
}

LocalPipe::~LocalPipe() {
    CloseHandle(handle_);
}

bool LocalPipe::write(std::string_view data) {
    DWORD written = 0;
    return WriteFile(handle_, data.data(), DWORD(data.size()), &written, nullptr) && written == data.size();
}

bool LocalPipe::readExactly(char* data, size_t size) {
    while (size > 0) {
        DWORD read = 0;
        if (!ReadFile(handle_, data, DWORD(size), &read, nullptr) || read == 0) return false;
        data += read;
        size -= read;
    }
    return true;
}

std::optional<size_t> LocalPipe::bytesWaitingUnlessClosed() const {
    DWORD bytes = 0;
    if (!PeekNamedPipe(handle_, nullptr, 0, nullptr, &bytes, nullptr)) return std::nullopt;
    return bytes;
}

void joinEndingItsPipeWaits(std::jthread& thread) {
    constexpr DWORD kRetryMs = 50;
    const HANDLE native = thread.native_handle();
    while (WaitForSingleObject(native, kRetryMs) == WAIT_TIMEOUT) CancelSynchronousIo(native);
    thread.join();
}

} // namespace camel::platform
