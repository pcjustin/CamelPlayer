// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A release's package as the updater downloads it: the zip, or the Mac's disk image.
#pragma once

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include "Common/platform/ChildProcess.h"
#include "Common/platform/Paths.h"
#include "Server/Support/ZipWriter.h"
#include "Updater/UpdateFiles.h"

namespace testutil {

inline std::string packageEntry(const wchar_t* path) {
    return camel::utf8Of(std::filesystem::path(path));
}

// The package's bytes; `file` is where it is made.
inline std::string makePackage(const std::filesystem::path& file, const std::map<std::string, std::string>& entries) {
#if defined(__APPLE__)
    const auto folder = file.parent_path() / (file.stem().string() + "-image");
    std::filesystem::remove_all(folder);
    for (const auto& [name, data] : entries) {
        const auto entry = folder / "CamelPlayer.app" / name;
        std::filesystem::create_directories(entry.parent_path());
        std::ofstream(entry, std::ios::binary) << data;
    }
    const auto made = folder.string() + ".dmg";
    camel::platform::runForItsOutput("/usr/bin/hdiutil create -quiet -ov -fs HFS+ -srcfolder \"" + folder.string() + "\" \"" +
                                     made + "\"");
    std::filesystem::rename(made, file);
#else
    camel::server::ZipWriter zip(file);
    for (const auto& [name, data] : entries) zip.add(name, data);
    zip.finish();
#endif
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace testutil
