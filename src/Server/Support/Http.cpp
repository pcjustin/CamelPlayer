// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Support/Http.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

#include "Common/Version.h"

namespace camel::server::http {

std::string userAgent() {
    return "CamelPlayer/" CAMEL_VERSION_STRING " (https://github.com/pcjustin/CamelPlayer)";
}

namespace {

std::function<void(const char*, size_t)> into(std::string& body, size_t maxBytes) {
    return [&body, maxBytes](const char* data, size_t size) {
        if (body.size() + size > maxBytes) throw std::runtime_error("HTTP response too large");
        body.append(data, size);
    };
}

} // namespace

unsigned get(const std::string& url, const char* accept, const CancellationToken& token,
             const std::function<void(unsigned status, uint64_t length)>& onStart,
             const std::function<void(const char*, size_t)>& sink) {
    return platform::downloadOverHttp({.url = url,
                                       .accept = accept,
                                       .userAgent = userAgent(),
                                       .cancelled = [&token] { return token.cancelled(); },
                                       .onStart = onStart,
                                       .sink = sink});
}

Response get(const std::string& url, const char* accept, const CancellationToken& token, size_t maxBytes) {
    Response response;
    response.status = get(url, accept, token, nullptr, into(response.body, maxBytes));
    return response;
}

Response ask(const std::string& url, const std::string& headers, const std::string& body, const CancellationToken& token,
             size_t maxBytes) {
    Response response;
    response.status = platform::downloadOverHttp({.url = url,
                                                  .accept = "application/json",
                                                  .userAgent = userAgent(),
                                                  .headers = headers,
                                                  .body = body,
                                                  .cancelled = [&token] { return token.cancelled(); },
                                                  .onStart = nullptr,
                                                  .sink = into(response.body, maxBytes)});
    return response;
}

Reply send(const std::string& method, const std::string& url, const std::string& headers, const std::string& body, int timeoutMs,
           size_t maxBytes) {
    return platform::requestOnLan({.method = method,
                                   .url = url,
                                   .headers = headers,
                                   .body = body,
                                   .userAgent = userAgent(),
                                   .timeoutMs = timeoutMs,
                                   .maxReplyBytes = maxBytes});
}

std::string encode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const char c : text) {
        const auto byte = uint8_t(c);
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') || c == '-' ||
            c == '.' || c == '_' || c == '~') {
            out += c;
        } else {
            out += '%';
            out += kHex[byte >> 4];
            out += kHex[byte & 15];
        }
    }
    return out;
}

std::string headerValue(std::string_view head, std::string_view name) {
    size_t at = 0;
    while ((at = head.find("\r\n", at)) != std::string_view::npos) {
        at += 2;
        const size_t end = std::min(head.find("\r\n", at), head.size());
        const std::string_view line = head.substr(at, end - at);
        if (line.size() > name.size() && line[name.size()] == ':' &&
            std::ranges::equal(line.substr(0, name.size()), name,
                               [](char a, char b) { return std::tolower(uint8_t(a)) == std::tolower(uint8_t(b)); })) {
            std::string_view value = line.substr(name.size() + 1);
            value.remove_prefix(std::min(value.find_first_not_of(" \t"), value.size()));
            return std::string(value);
        }
    }
    return {};
}

} // namespace camel::server::http
