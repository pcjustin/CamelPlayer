// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FolderWatch.h"

#include <windows.h>
#include <wil/resource.h>

#include <array>
#include <cstddef>
#include <string_view>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

struct FolderWatch::State {
    wil::unique_hfile folder;
    wil::unique_handle event;
    OVERLAPPED io{};
    alignas(FILE_NOTIFY_INFORMATION) std::array<std::byte, 32768> buffer{};
    bool pending = false;
};

namespace {

constexpr DWORD kWatched = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES |
                           FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;

FolderChangeKind kindOf(DWORD action) {
    if (action == FILE_ACTION_MODIFIED) return FolderChangeKind::Modified;
    const bool gone = action == FILE_ACTION_REMOVED || action == FILE_ACTION_RENAMED_OLD_NAME;
    return gone ? FolderChangeKind::Gone : FolderChangeKind::Appeared;
}

std::vector<FolderChange> changesIn(const std::byte* buffer, size_t bytes) {
    std::vector<FolderChange> changes;
    for (size_t offset = 0; offset < bytes;) {
        const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer + offset);
        changes.push_back({std::wstring_view(info->FileName, info->FileNameLength / sizeof(wchar_t)), kindOf(info->Action)});
        if (!info->NextEntryOffset) break;
        offset += info->NextEntryOffset;
    }
    return changes;
}

} // namespace

FolderWatch::FolderWatch(const std::filesystem::path& folder) : state_(std::make_unique<State>()) {
    state_->folder.reset(CreateFileW(withDriveSeparator(folder).c_str(), FILE_LIST_DIRECTORY,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
    state_->event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
}

FolderWatch::~FolderWatch() {
    if (!state_->pending) return;
    CancelIoEx(state_->folder.get(), &state_->io);
    DWORD bytes = 0;
    GetOverlappedResult(state_->folder.get(), &state_->io, &bytes, TRUE);
}

bool FolderWatch::start() {
    auto& s = *state_;
    if (s.pending) return true;
    if (!s.folder || !s.event) return false;
    ResetEvent(s.event.get());
    s.io = {};
    s.io.hEvent = s.event.get();
    s.pending = ReadDirectoryChangesW(s.folder.get(), s.buffer.data(), DWORD(s.buffer.size()), TRUE, kWatched, nullptr, &s.io,
                                      nullptr) != FALSE;
    return s.pending;
}

bool FolderWatch::started() const {
    return state_->pending;
}

std::optional<FolderChanges> FolderWatch::take() {
    auto& s = *state_;
    if (!s.pending || WaitForSingleObject(s.event.get(), 0) != WAIT_OBJECT_0) return std::nullopt;
    DWORD bytes = 0;
    const bool ok = GetOverlappedResult(s.folder.get(), &s.io, &bytes, FALSE) != FALSE;
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    s.pending = false;
    return FolderChanges{changesIn(s.buffer.data(), ok ? bytes : 0), ok || error == ERROR_NOTIFY_ENUM_DIR};
}

} // namespace camel::platform
