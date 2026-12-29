// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FolderListing.h"

#include <windows.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <string_view>
#include <utility>

#include "Common/platform/win/Reparse.h"

namespace camel::platform {

namespace {

FolderEntry entryOf(std::wstring_view name, DWORD attributes, DWORD reparseTag) {
    FolderEntry entry;
    entry.name = name;
    entry.folder = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    entry.link = standsForAnotherPath(attributes, reparseTag);
    entry.onlineOnly =
        (attributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)) != 0;
    return entry;
}

bool namesFolderItselfOrParent(std::wstring_view name) {
    return name == L"." || name == L"..";
}

FileVersion listedVersion(const FILE_ID_BOTH_DIR_INFO& listed, DWORD volume) {
    FileVersion version;
    version.size = listed.EndOfFile.QuadPart;
    version.mtime = listed.LastWriteTime.QuadPart;
    version.volume = volume;
    version.created = listed.CreationTime.QuadPart;
    version.index.resize(sizeof(listed.FileId.QuadPart));
    memcpy(version.index.data(), &listed.FileId.QuadPart, version.index.size());
    version.legacyIndex = version.index;
    return version;
}

} // namespace

std::optional<std::vector<FolderEntry>> entriesWithVersions(const FileHandle& folder, const std::function<bool()>& cancelled) {
    const auto handle = reinterpret_cast<HANDLE>(folder.native());
    BY_HANDLE_FILE_INFORMATION directory{};
    if (!GetFileInformationByHandle(handle, &directory) || openedLink(handle, directory.dwFileAttributes)) return std::nullopt;
    alignas(FILE_ID_BOTH_DIR_INFO) std::array<std::byte, size_t{64} * 1024> buffer;
    std::vector<FolderEntry> result;
    auto request = FileIdBothDirectoryRestartInfo;
    for (;;) {
        if (cancelled()) return std::nullopt;
        if (!GetFileInformationByHandleEx(handle, request, buffer.data(), DWORD(buffer.size()))) {
            if (GetLastError() == ERROR_NO_MORE_FILES) break;
            return std::nullopt;
        }
        request = FileIdBothDirectoryInfo;
        size_t offset = 0;
        for (;;) {
            constexpr auto header = offsetof(FILE_ID_BOTH_DIR_INFO, FileName);
            if (offset > buffer.size() - header) return std::nullopt;
            const auto* listed = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(buffer.data() + offset);
            if (listed->FileNameLength % sizeof(wchar_t) || listed->FileNameLength > buffer.size() - offset - header)
                return std::nullopt;
            const std::wstring_view name(listed->FileName, listed->FileNameLength / sizeof(wchar_t));
            if (!namesFolderItselfOrParent(name)) {
                const DWORD tagInPlaceOfEaSize = listed->EaSize;
                auto entry = entryOf(name, listed->FileAttributes, tagInPlaceOfEaSize);
                if (!entry.folder && !entry.link) entry.version = listedVersion(*listed, directory.dwVolumeSerialNumber);
                result.push_back(std::move(entry));
            }
            if (!listed->NextEntryOffset) break;
            if (listed->NextEntryOffset < header || listed->NextEntryOffset % alignof(FILE_ID_BOTH_DIR_INFO) ||
                listed->NextEntryOffset > buffer.size() - offset)
                return std::nullopt;
            offset += listed->NextEntryOffset;
        }
    }
    return result;
}

ListingResult listFolder(const std::filesystem::path& folder, const std::function<bool(FolderEntry&)>& takeAndGoOn) {
    const auto everything = folder / L"*";
    WIN32_FIND_DATAW data{};
    const wil::unique_hfind find(
        FindFirstFileExW(everything.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
    if (!find) {
        const DWORD error = GetLastError();
        const bool emptyButReadable = error == ERROR_FILE_NOT_FOUND && bool(FileHandle(folder, OpenFor::Attributes));
        return {emptyButReadable ? ListingEnd::Whole : ListingEnd::Refused, error};
    }
    do {
        if (namesFolderItselfOrParent(data.cFileName)) continue;
        auto entry = entryOf(data.cFileName, data.dwFileAttributes, data.dwReserved0);
        if (!takeAndGoOn(entry)) return {ListingEnd::Stopped, ERROR_SUCCESS};
    } while (FindNextFileW(find.get(), &data));
    const DWORD error = GetLastError();
    return {error == ERROR_NO_MORE_FILES ? ListingEnd::Whole : ListingEnd::Interrupted, error};
}

bool isInRecycleBin(const std::filesystem::path& folder) {
    return std::ranges::any_of(folder, [](const auto& part) { return _wcsicmp(part.c_str(), L"$Recycle.Bin") == 0; });
}

} // namespace camel::platform
