// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once

#if defined(_WIN32)
#include <windows.h>
#include <wil/resource.h>

#include <filesystem>

namespace testutil {

class UnwritableFile {
public:
    explicit UnwritableFile(const std::filesystem::path& file)
        : held_(CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        THROW_LAST_ERROR_IF(!held_);
        OVERLAPPED from{};
        THROW_IF_WIN32_BOOL_FALSE(
            LockFileEx(held_.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &from));
    }

private:
    wil::unique_hfile held_;
};

} // namespace testutil
#endif
