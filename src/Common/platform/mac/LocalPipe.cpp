// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/LocalPipe.h"

#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace camel::platform {

namespace {

// The thread each open pipe belongs to, so that joinEndingItsPipeWaits can end the waits of one thread.
struct Owners {
    std::mutex mutex;
    std::map<int, std::thread::id> pipes;
    std::set<std::thread::id> ending;
};

Owners& owners() {
    static Owners owners;
    return owners;
}

int fdOf(void* handle) {
    return int(reinterpret_cast<intptr_t>(handle));
}

} // namespace

// Where Discord and its client libraries look, in their order.
std::string localPipeName(const std::string& name) {
    std::string folder = "/tmp";
    for (const char* variable : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"})
        if (const char* value = std::getenv(variable); value && *value) {
            folder = value;
            break;
        }
    while (folder.size() > 1 && folder.back() == '/') folder.pop_back();
    return folder + "/" + name;
}

std::unique_ptr<LocalPipe> LocalPipe::open(const std::string& name) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (name.size() >= sizeof(address.sun_path)) return nullptr;
    std::memcpy(address.sun_path, name.c_str(), name.size() + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return nullptr;
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
    auto& all = owners();
    std::lock_guard lock(all.mutex);
    if (all.ending.contains(std::this_thread::get_id()) ||
        connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        close(fd);
        return nullptr;
    }
    all.pipes[fd] = std::this_thread::get_id();
    return std::unique_ptr<LocalPipe>(new LocalPipe(reinterpret_cast<void*>(intptr_t(fd))));
}

LocalPipe::~LocalPipe() {
    auto& all = owners();
    std::lock_guard lock(all.mutex);
    all.pipes.erase(fdOf(handle_));
    close(fdOf(handle_));
}

bool LocalPipe::write(std::string_view data) {
    while (!data.empty()) {
        const auto sent = send(fdOf(handle_), data.data(), data.size(), 0);
        if (sent <= 0) return false;
        data.remove_prefix(size_t(sent));
    }
    return true;
}

bool LocalPipe::readExactly(char* data, size_t size) {
    while (size > 0) {
        const auto got = recv(fdOf(handle_), data, size, 0);
        if (got <= 0) return false;
        data += got;
        size -= size_t(got);
    }
    return true;
}

std::optional<size_t> LocalPipe::bytesWaitingUnlessClosed() const {
    int bytes = 0;
    if (ioctl(fdOf(handle_), FIONREAD, &bytes) != 0) return std::nullopt;
    if (bytes > 0) return size_t(bytes);
    pollfd one{fdOf(handle_), POLLIN, 0};
    const int readable = poll(&one, 1, 0);
    if (readable == 0) return 0;
    // Readable with nothing to read is the other end closed; bytes may also have come since they were counted.
    if (readable < 0 || ioctl(fdOf(handle_), FIONREAD, &bytes) != 0 || bytes == 0) return std::nullopt;
    return size_t(bytes);
}

// Like Windows' CancelSynchronousIo loop, the thread gets a moment to end by itself first.
void joinEndingItsPipeWaits(std::jthread& thread) {
    const auto id = thread.get_id();
    auto& all = owners();
    std::jthread ender([&all, id](const std::stop_token& stop) {
        constexpr std::chrono::milliseconds kGrace{50};
        std::mutex mutex;
        std::condition_variable_any idle;
        std::unique_lock wait(mutex);
        if (idle.wait_for(wait, stop, kGrace, [&] { return stop.stop_requested(); })) return;
        std::lock_guard lock(all.mutex);
        all.ending.insert(id);
        for (const auto& [fd, owner] : all.pipes)
            if (owner == id) shutdown(fd, SHUT_RDWR);
    });
    thread.join();
    ender = {};
    std::lock_guard lock(all.mutex);
    all.ending.erase(id);
}

} // namespace camel::platform
