// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "Common/platform/SystemError.h"

namespace camel::platform {

std::optional<SystemError> startProgram(const std::filesystem::path& program, const std::string& commandLine,
                                        const std::filesystem::path& workingFolder);

struct FinishedProgram {
    std::string output;
    uint32_t exitCode = 0;
};
std::optional<FinishedProgram> runForItsOutput(const std::string& commandLine);

class HelperProcess {
public:
    struct Start {
        std::unique_ptr<HelperProcess> process;
        bool hasOutputPipe = false;
        SystemError error = 0;
    };
    static Start start(const std::string& commandLine);

    ~HelperProcess();
    HelperProcess(const HelperProcess&) = delete;
    HelperProcess& operator=(const HelperProcess&) = delete;

    bool ended() const;
    size_t waitForOutput(char* buffer, size_t size);
    void end();

private:
    struct Handles;
    explicit HelperProcess(std::unique_ptr<Handles> handles);

    std::unique_ptr<Handles> handles_;
};

} // namespace camel::platform
