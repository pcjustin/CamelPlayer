// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace camel::platform {

std::string localPipeName(const std::string& name);

class LocalPipe {
public:
    static std::unique_ptr<LocalPipe> open(const std::string& name);

    ~LocalPipe();
    LocalPipe(const LocalPipe&) = delete;
    LocalPipe& operator=(const LocalPipe&) = delete;

    bool write(std::string_view data);
    bool readExactly(char* data, size_t size);
    std::optional<size_t> bytesWaitingUnlessClosed() const;

private:
    explicit LocalPipe(void* handle) : handle_(handle) {}

    void* handle_;
};

void joinEndingItsPipeWaits(std::jthread& thread);

} // namespace camel::platform
