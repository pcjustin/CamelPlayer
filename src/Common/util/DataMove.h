// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Moving the data folder (Settings › Reset and data): Settings checks the folder chosen and leaves kMovePending in the
// data folder; the next start copies the data there, checks the copy and only then lets the old folder go.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace camel {

inline constexpr wchar_t kMovePending[] = L"move-pending";

// Network: on a share or a mapped drive, where the library cannot be opened (SQLite's write-ahead log needs a local disk).
enum class DataMoveRefusal : uint8_t { None, Same, Inside, NotEmpty, NotWritable, NoRoom, Network };

// Whether `folder` holds a CamelPlayer data folder's settings or library.
bool holdsData(const std::filesystem::path& folder);

// Why the data in `from` cannot move to `to`; None for a folder that already holds data, which is used as it is.
DataMoveRefusal refusalToMoveData(const std::filesystem::path& from, const std::filesystem::path& to);

// Leaves the move to `to` in the data folder `data` for the next start; false when it could not be written.
bool leaveMovePending(const std::filesystem::path& data, const std::filesystem::path& to);

// Copies every file of `from` into `to`, kMovePending excepted, and reads each copy back against its original. On a
// failure what was copied is removed again and the reason comes back; `from` is never changed. `progress` is told the
// bytes done of those to do. `reason` gets the failure's as ReasonedError has it.
std::optional<std::string> copyData(const std::filesystem::path& from, const std::filesystem::path& to,
                                    const std::function<void(uint64_t done, uint64_t total)>& progress = {},
                                    std::string* reason = nullptr);

} // namespace camel
