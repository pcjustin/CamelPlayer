// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace camel::platform {

struct HttpDownload {
    std::string url, accept, userAgent;
    std::string headers, body;
    std::function<bool()> cancelled;
    std::function<void(unsigned status, uint64_t length)> onStart;
    std::function<void(const char*, size_t)> sink;
};
unsigned downloadOverHttp(const HttpDownload& download);

struct LanHttpRequest {
    std::string method, url, headers, body, userAgent;
    int timeoutMs = 0;
    size_t maxReplyBytes = 0;
};
struct LanHttpReply {
    unsigned status = 0;
    std::string headers;
    std::string body;
};
LanHttpReply requestOnLan(const LanHttpRequest& lan);

struct UrlParts {
    bool plainHttp = false;
    bool userInfo = false;
    std::string host;
};
std::optional<UrlParts> partsOfUrl(const std::string& url);

} // namespace camel::platform
