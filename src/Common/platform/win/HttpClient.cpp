// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/HttpClient.h"

#include <windows.h>
#include <winhttp.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

class Internet {
public:
    explicit Internet(HINTERNET handle) : handle_(handle) {
        if (!handle_) throw std::runtime_error("network error " + std::to_string(GetLastError()));
    }
    ~Internet() { WinHttpCloseHandle(handle_); }
    Internet(const Internet&) = delete;
    Internet& operator=(const Internet&) = delete;
    HINTERNET get() const { return handle_; }

private:
    HINTERNET handle_;
};

void fail(const char* what) {
    throw std::runtime_error(std::string(what) + " failed (" + std::to_string(GetLastError()) + ")");
}

class CancellableRequest {
public:
    CancellableRequest(HINTERNET request, const std::function<bool()>& cancelled) : request_(request) {
        if (!request) fail("HTTP request");
        watch_ = std::jthread([this, cancelled](const std::stop_token& stop) {
            constexpr std::chrono::milliseconds kBetweenLooks{20};
            std::mutex mutex;
            std::condition_variable_any idle;
            std::unique_lock lock(mutex);
            while (!idle.wait_for(lock, stop, kBetweenLooks, cancelled))
                if (stop.stop_requested()) return;
            close();
        });
    }
    ~CancellableRequest() {
        watch_ = {};
        close();
    }
    CancellableRequest(const CancellableRequest&) = delete;
    CancellableRequest& operator=(const CancellableRequest&) = delete;
    HINTERNET get() const { return request_; }

private:
    void close() {
        if (const HINTERNET open = open_.exchange(nullptr)) WinHttpCloseHandle(open);
    }

    HINTERNET request_;
    std::atomic<HINTERNET> open_{request_};
    std::jthread watch_;
};

class Opener {
public:
    Opener(const std::string& url, const std::string& userAgent, DWORD access, const std::array<int, 4>& timeouts)
        : target_(targetOf(url)), session_(sessionWith(userAgent, access, timeouts)),
          connection_(WinHttpConnect(session_.get(), target_.host.c_str(), target_.port, 0)) {}

    HINTERNET open(const std::string& method) const {
        return WinHttpOpenRequest(connection_.get(), toWide(method).c_str(), target_.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, target_.secure ? WINHTTP_FLAG_SECURE : 0);
    }
    bool secure() const { return target_.secure; }

private:
    struct Target {
        std::wstring host, path;
        INTERNET_PORT port = 0;
        bool secure = false;
    };

    static Target targetOf(const std::string& url) {
        const std::wstring wide = toWide(url);
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = DWORD(-1);
        parts.dwUrlPathLength = DWORD(-1);
        parts.dwExtraInfoLength = DWORD(-1);
        if (!WinHttpCrackUrl(wide.c_str(), DWORD(wide.size()), 0, &parts)) throw std::runtime_error("invalid URL: " + url);
        return {std::wstring(parts.lpszHostName, parts.dwHostNameLength),
                std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
                    std::wstring(parts.lpszExtraInfo ? parts.lpszExtraInfo : L"", parts.dwExtraInfoLength),
                parts.nPort, parts.nScheme == INTERNET_SCHEME_HTTPS};
    }

    static HINTERNET sessionWith(const std::string& userAgent, DWORD access, const std::array<int, 4>& timeouts) {
        const HINTERNET session =
            WinHttpOpen(toWide(userAgent).c_str(), access, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session) WinHttpSetTimeouts(session, timeouts[0], timeouts[1], timeouts[2], timeouts[3]);
        return session;
    }

    Target target_;
    Internet session_;
    Internet connection_;
};

void stayAtThisAddress(HINTERNET request) {
    DWORD redirects = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &redirects, sizeof(redirects));
}

unsigned statusOf(HINTERNET request) {
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status,
                        &size, WINHTTP_NO_HEADER_INDEX);
    return status;
}

} // namespace

std::optional<UrlParts> partsOfUrl(const std::string& url) {
    const std::wstring wide = toWide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = DWORD(-1);
    parts.dwUserNameLength = DWORD(-1);
    parts.dwPasswordLength = DWORD(-1);
    if (!WinHttpCrackUrl(wide.c_str(), DWORD(wide.size()), 0, &parts)) return std::nullopt;
    return UrlParts{parts.nScheme == INTERNET_SCHEME_HTTP, parts.dwUserNameLength != 0 || parts.dwPasswordLength != 0,
                    toUtf8(std::wstring_view(parts.lpszHostName, parts.dwHostNameLength))};
}

unsigned downloadOverHttp(const HttpDownload& download) {
    const Opener opener(download.url, download.userAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, {10000, 10000, 15000, 30000});
    const CancellableRequest request(opener.open(download.body.empty() ? "GET" : "POST"), download.cancelled);
    if (!download.headers.empty()) stayAtThisAddress(request.get());
    const std::wstring headers = toWide("Accept: " + download.accept + "\r\n" + download.headers);
    if (!WinHttpSendRequest(request.get(), headers.c_str(), DWORD(headers.size()), const_cast<char*>(download.body.data()),
                            DWORD(download.body.size()), DWORD(download.body.size()), 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        if (download.cancelled()) throw std::runtime_error("cancelled");
        fail("HTTP request");
    }
    const unsigned status = statusOf(request.get());
    wchar_t length[32] = {};
    DWORD size = sizeof(length);
    uint64_t total = 0;
    if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, length, &size,
                            WINHTTP_NO_HEADER_INDEX))
        total = _wcstoui64(length, nullptr, 10);
    if (download.onStart) download.onStart(status, total);
    std::vector<char> buffer(size_t{64} * 1024);
    for (;;) {
        if (download.cancelled()) throw std::runtime_error("cancelled");
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), DWORD(buffer.size()), &read)) {
            if (download.cancelled()) throw std::runtime_error("cancelled");
            fail("HTTP read");
        }
        if (read == 0) break;
        download.sink(buffer.data(), read);
    }
    return status;
}

LanHttpReply requestOnLan(const LanHttpRequest& lan) {
    const Opener opener(lan.url, lan.userAgent, WINHTTP_ACCESS_TYPE_NO_PROXY,
                        {lan.timeoutMs, lan.timeoutMs, lan.timeoutMs, lan.timeoutMs});
    const auto deadline = std::chrono::steady_clock::now() + 4 * std::chrono::milliseconds(lan.timeoutMs);
    const CancellableRequest request(opener.open(lan.method),
                                     [deadline] { return std::chrono::steady_clock::now() >= deadline; });
    stayAtThisAddress(request.get());
    if (opener.secure()) {
        DWORD acceptSelfSigned = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                                 SECURITY_FLAG_IGNORE_CERT_DATE_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(request.get(), WINHTTP_OPTION_SECURITY_FLAGS, &acceptSelfSigned, sizeof(acceptSelfSigned));
    }
    const std::wstring oneRequestPerConnection =
        toWide(lan.headers.empty() ? "Connection: close" : lan.headers + "\r\nConnection: close");
    if (!WinHttpSendRequest(request.get(), oneRequestPerConnection.c_str(), DWORD(oneRequestPerConnection.size()),
                            const_cast<char*>(lan.body.data()), DWORD(lan.body.size()), DWORD(lan.body.size()), 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        fail("HTTP request");
    LanHttpReply reply;
    reply.status = statusOf(request.get());
    DWORD size = 0;
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER,
                        &size, WINHTTP_NO_HEADER_INDEX);
    std::wstring head(size / sizeof(wchar_t), L'\0');
    if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, head.data(), &size,
                            WINHTTP_NO_HEADER_INDEX))
        reply.headers = toUtf8(head.substr(0, size / sizeof(wchar_t)));
    std::vector<char> buffer(size_t{16} * 1024);
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), DWORD(buffer.size()), &read)) fail("HTTP read");
        if (read == 0) break;
        if (reply.body.size() + read > lan.maxReplyBytes) throw std::runtime_error("HTTP response too large");
        reply.body.append(buffer.data(), read);
    }
    return reply;
}

} // namespace camel::platform
