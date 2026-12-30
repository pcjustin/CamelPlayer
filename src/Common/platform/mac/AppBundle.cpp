// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/AppBundle.h"

#include <Security/Security.h>
#include <copyfile.h>

#include <stdexcept>
#include <string>

#include "Common/platform/ChildProcess.h"
#include "Common/platform/Paths.h"
#include "Common/util/ReasonedError.h"

namespace camel::platform {

void copyAppFromDiskImage(const std::filesystem::path& image, const std::filesystem::path& app) {
    const auto disk = app.parent_path() / "disk";
    const auto hdiutil = [](const std::string& arguments) {
        const auto finished = runForItsOutput("/usr/bin/hdiutil " + arguments);
        return finished && finished->exitCode == 0;
    };
    const std::string quotedDisk = "\"" + utf8Of(disk) + "\"";
    std::filesystem::create_directories(disk);
    hdiutil("detach -quiet -force " + quotedDisk);
    if (!hdiutil("attach -quiet -nobrowse -readonly -noautoopen -mountpoint " + quotedDisk + " \"" + utf8Of(image) + "\""))
        throw std::runtime_error("the disk image cannot be opened");
    const bool copied =
        copyfile((disk / "CamelPlayer.app").c_str(), app.c_str(), nullptr, COPYFILE_ALL | COPYFILE_RECURSIVE) == 0;
    hdiutil("detach -quiet -force " + quotedDisk);
    if (!copied) throw ReasonedError("write", "CamelPlayer.app cannot be copied from the disk image");
}

bool appSignatureHolds(const std::filesystem::path& app) {
    const std::string path = utf8Of(app);
    const CFURLRef url =
        CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(path.data()), CFIndex(path.size()), true);
    SecStaticCodeRef code = nullptr;
    bool holds = false;
    if (SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) == errSecSuccess) {
        holds = SecStaticCodeCheckValidity(code, kSecCSDoNotValidateResources | kSecCSCheckAllArchitectures, nullptr) ==
                errSecSuccess;
        CFRelease(code);
    }
    CFRelease(url);
    return holds;
}

} // namespace camel::platform
