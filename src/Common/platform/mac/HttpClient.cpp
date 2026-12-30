// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/HttpClient.h"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace camel::platform {

namespace {

struct Transfer {
    std::function<bool(const char*, size_t)> body;
    std::string headers;
    std::exception_ptr failure;
};

size_t onBody(char* data, size_t, size_t size, void* context) {
    auto& transfer = *static_cast<Transfer*>(context);
    try {
        return transfer.body(data, size) ? size : 0;
    } catch (...) {
        transfer.failure = std::current_exception();
        return 0;
    }
}

size_t onHeader(char* data, size_t, size_t size, void* context) {
    auto& transfer = *static_cast<Transfer*>(context);
    const std::string_view line(data, size);
    if (line.starts_with("HTTP/")) transfer.headers.clear();
    transfer.headers += line;
    return size;
}

class Easy {
public:
    Easy(const std::string& url, const std::string& userAgent, Transfer& transfer) : handle_(curl_easy_init()) {
        static const bool initialized = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
        if (!initialized || !handle_) throw std::runtime_error("network error");
        curl_easy_setopt(handle_.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(handle_.get(), CURLOPT_USERAGENT, userAgent.c_str());
        curl_easy_setopt(handle_.get(), CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
        curl_easy_setopt(handle_.get(), CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(handle_.get(), CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(handle_.get(), CURLOPT_MAXREDIRS, 10L);
        curl_easy_setopt(handle_.get(), CURLOPT_REDIR_PROTOCOLS_STR,
                         url.size() > 5 && curl_strnequal(url.c_str(), "https", 5) ? "https" : "http,https");
        curl_easy_setopt(handle_.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(handle_.get(), CURLOPT_WRITEFUNCTION, onBody);
        curl_easy_setopt(handle_.get(), CURLOPT_WRITEDATA, &transfer);
        curl_easy_setopt(handle_.get(), CURLOPT_HEADERFUNCTION, onHeader);
        curl_easy_setopt(handle_.get(), CURLOPT_HEADERDATA, &transfer);
    }
    CURL* get() const { return handle_.get(); }

    void perform(Transfer& transfer, const std::function<bool()>& cancelled = {}) const {
        const CURLcode result = curl_easy_perform(handle_.get());
        if (transfer.failure) std::rethrow_exception(transfer.failure);
        if (cancelled && cancelled()) throw std::runtime_error("cancelled");
        if (result != CURLE_OK) throw std::runtime_error(std::string("HTTP request failed (") + curl_easy_strerror(result) + ")");
    }

    unsigned status() const {
        long status = 0;
        curl_easy_getinfo(handle_.get(), CURLINFO_RESPONSE_CODE, &status);
        return unsigned(status);
    }

private:
    struct Cleanup {
        void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
    };
    std::unique_ptr<CURL, Cleanup> handle_;
};

struct HeaderList {
    curl_slist* list = nullptr;
    ~HeaderList() { curl_slist_free_all(list); }
    void add(std::string_view line) {
        if (!line.empty()) list = curl_slist_append(list, std::string(line).c_str());
    }
    void addLines(std::string_view lines) {
        while (!lines.empty()) {
            const size_t end = lines.find("\r\n");
            add(lines.substr(0, end));
            lines.remove_prefix(end == std::string_view::npos ? lines.size() : end + 2);
        }
    }
};

int whileNotCancelled(void* cancelled, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return (*static_cast<const std::function<bool()>*>(cancelled))() ? 1 : 0;
}

bool equalsIgnoringCase(std::string_view text, std::string_view lower) {
    return std::ranges::equal(text, lower, [](unsigned char a, unsigned char b) { return std::tolower(a) == b; });
}

} // namespace

std::optional<UrlParts> partsOfUrl(const std::string& url) {
    const size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) return std::nullopt;
    const std::string_view scheme(url.data(), schemeEnd);
    if (!equalsIgnoringCase(scheme, "http") && !equalsIgnoringCase(scheme, "https")) return std::nullopt;
    std::string_view authority(url);
    authority.remove_prefix(schemeEnd + 3);
    authority = authority.substr(0, authority.find_first_of("/?#"));
    UrlParts parts{.plainHttp = equalsIgnoringCase(scheme, "http")};
    if (const size_t at = authority.rfind('@'); at != std::string_view::npos) {
        parts.userInfo = at > 0 && authority.substr(0, at) != ":";
        authority.remove_prefix(at + 1);
    }
    const size_t colon = authority.rfind(':');
    const bool hasPort = colon != std::string_view::npos && authority.find(']', colon) == std::string_view::npos;
    if (hasPort) {
        const std::string_view port = authority.substr(colon + 1);
        unsigned number = 0;
        const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), number);
        if (!port.empty() && (error != std::errc() || end != port.data() + port.size() || number > 65535)) return std::nullopt;
        authority = authority.substr(0, colon);
    }
    parts.host = authority;
    return parts;
}

unsigned downloadOverHttp(const HttpDownload& download) {
    Transfer transfer;
    const Easy easy(download.url, download.userAgent, transfer);
    bool started = false;
    const auto start = [&] {
        if (std::exchange(started, true)) return;
        curl_off_t length = -1;
        curl_easy_getinfo(easy.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
        if (download.onStart) download.onStart(easy.status(), length > 0 ? uint64_t(length) : 0);
    };
    transfer.body = [&](const char* data, size_t size) {
        start();
        if (download.cancelled()) return false;
        download.sink(data, size);
        return true;
    };
    HeaderList headers;
    headers.add("Accept: " + download.accept);
    headers.addLines(download.headers);
    if (!download.body.empty()) {
        headers.add("Expect:");
        curl_easy_setopt(easy.get(), CURLOPT_POSTFIELDS, download.body.data());
        curl_easy_setopt(easy.get(), CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(download.body.size()));
    }
    curl_easy_setopt(easy.get(), CURLOPT_HTTPHEADER, headers.list);
    curl_easy_setopt(easy.get(), CURLOPT_CONNECTTIMEOUT_MS, 20000L);
    curl_easy_setopt(easy.get(), CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(easy.get(), CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(easy.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(easy.get(), CURLOPT_XFERINFOFUNCTION, whileNotCancelled);
    curl_easy_setopt(easy.get(), CURLOPT_XFERINFODATA, &download.cancelled);
    easy.perform(transfer, download.cancelled);
    start();
    return easy.status();
}

LanHttpReply requestOnLan(const LanHttpRequest& lan) {
    LanHttpReply reply;
    Transfer transfer;
    transfer.body = [&](const char* data, size_t size) {
        if (reply.body.size() + size > lan.maxReplyBytes) throw std::runtime_error("HTTP response too large");
        reply.body.append(data, size);
        return true;
    };
    const Easy easy(lan.url, lan.userAgent, transfer);
    curl_easy_setopt(easy.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(easy.get(), CURLOPT_PROXY, "");
    curl_easy_setopt(easy.get(), CURLOPT_CUSTOMREQUEST, lan.method.c_str());
    if (lan.method == "HEAD") curl_easy_setopt(easy.get(), CURLOPT_NOBODY, 1L);
    if (!lan.body.empty()) {
        curl_easy_setopt(easy.get(), CURLOPT_POSTFIELDS, lan.body.data());
        curl_easy_setopt(easy.get(), CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(lan.body.size()));
    }
    curl_easy_setopt(easy.get(), CURLOPT_TIMEOUT_MS, long(lan.timeoutMs));
    curl_easy_setopt(easy.get(), CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(easy.get(), CURLOPT_SSL_VERIFYHOST, 0L);
    HeaderList headers;
    headers.add("Accept:");
    headers.add("Expect:");
    headers.add("Content-Type:");
    headers.addLines(lan.headers);
    headers.add("Connection: close");
    curl_easy_setopt(easy.get(), CURLOPT_HTTPHEADER, headers.list);
    easy.perform(transfer);
    reply.status = easy.status();
    reply.headers = std::move(transfer.headers);
    return reply;
}

} // namespace camel::platform
