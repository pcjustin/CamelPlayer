// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <filesystem>

namespace ui {

// File Explorer opens the folder with the file selected, or the folder alone once the file is gone.
inline void showInFolder(const std::filesystem::path& file) {
    if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(file.c_str())) {
        SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        ILFree(item);
        return;
    }
    ShellExecuteW(nullptr, L"open", file.parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace ui
