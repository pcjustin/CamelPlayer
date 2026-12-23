// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <string>

#include "Common/platform/ChildProcess.h"

namespace testutil {

// A volume of its own on a Mac, a disk image mounted at `root`; `format` as hdiutil names it.
class MacDiskImage {
public:
    MacDiskImage(const std::filesystem::path& at, const std::string& format) : root(at), image_(at.string() + ".dmg") {
        std::filesystem::create_directories(root);
        std::filesystem::remove(image_);
        hdiutil("create -quiet -size 32m -fs \"" + format + "\" -volname CamelTest \"" + image_ + "\"");
        mounted = attach();
    }
    ~MacDiskImage() { detach(); }
    MacDiskImage(const MacDiskImage&) = delete;
    MacDiskImage& operator=(const MacDiskImage&) = delete;

    bool attach() { return hdiutil("attach -quiet -nobrowse -mountpoint \"" + root.string() + "\" \"" + image_ + "\""); }
    bool detach() { return hdiutil("detach -quiet -force \"" + root.string() + "\""); }

    const std::filesystem::path root;
    bool mounted = false;

private:
    static bool hdiutil(const std::string& arguments) {
        const auto ended = camel::platform::runForItsOutput("/usr/bin/hdiutil " + arguments);
        return ended && ended->exitCode == 0;
    }
    const std::string image_;
};

} // namespace testutil
