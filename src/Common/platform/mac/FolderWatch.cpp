// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FolderWatch.h"

#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

#include "Common/platform/Storage.h"

namespace camel::platform {

namespace {

// As many changes as Windows' 32 KB buffer holds for names of 80 or so characters; more are told as an overflow.
constexpr size_t kKept = 192;
constexpr CFTimeInterval kLatencySeconds = 0.05;
constexpr size_t kKnownAtMost = 4096;

std::string folderAsOnDisk(const std::filesystem::path& folder) {
    const int opened = open(folder.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    if (opened < 0) return {};
    char text[MAXPATHLEN]{};
    const bool found = fcntl(opened, F_GETPATH, text) == 0;
    close(opened);
    return found ? text : std::string();
}

struct Gathered {
    std::string root;
    std::mutex mutex;
    std::vector<FolderChange> named;
    std::unordered_set<std::string> known;
    bool overflowed = false, lost = false, pending = false;

    void tell(size_t count, const char* const* paths, const FSEventStreamEventFlags* flags) {
        constexpr FSEventStreamEventFlags kMissed =
            kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped | kFSEventStreamEventFlagKernelDropped;
        std::scoped_lock lock(mutex);
        for (size_t i = 0; i < count; i++) {
            if (flags[i] & kFSEventStreamEventFlagRootChanged) lost = true;
            if (flags[i] & kMissed) overflowed = true;
            const std::string_view path = paths[i];
            if (!path.starts_with(root) || path.size() <= root.size() + 1 || path[root.size()] != '/') continue;
            if (named.size() >= kKept) {
                overflowed = true;
                continue;
            }
            named.push_back({std::filesystem::path(path.substr(root.size() + 1)), kindOf(flags[i], paths[i])});
        }
    }

    // FSEvents keeps adding to the flags of a file it saw created or renamed in, so an edit soon after still says so;
    // only a path not told of before is taken to have appeared.
    FolderChangeKind kindOf(FSEventStreamEventFlags flags, const char* path) {
        struct stat info{};
        if (lstat(path, &info) != 0) {
            known.erase(path);
            return FolderChangeKind::Gone;
        }
        if (known.size() >= kKnownAtMost) known.clear();
        const bool told = !known.emplace(path).second;
        const bool arrived = flags & (kFSEventStreamEventFlagItemCreated | kFSEventStreamEventFlagItemRenamed);
        return arrived && !told ? FolderChangeKind::Appeared : FolderChangeKind::Modified;
    }
};

void told(ConstFSEventStreamRef, void* gathered, size_t count, void* paths, const FSEventStreamEventFlags flags[],
          const FSEventStreamEventId[]) {
    static_cast<Gathered*>(gathered)->tell(count, static_cast<const char* const*>(paths), flags);
}

} // namespace

struct FolderWatch::State {
    std::filesystem::path folder;
    FSEventStreamRef stream = nullptr;
    dispatch_queue_t queue = nullptr;
    Gathered gathered;
};

FolderWatch::FolderWatch(const std::filesystem::path& folder) : state_(std::make_unique<State>()) {
    state_->folder = folder;
}

FolderWatch::~FolderWatch() {
    auto& s = *state_;
    if (!s.stream) return;
    FSEventStreamStop(s.stream);
    FSEventStreamInvalidate(s.stream);
    dispatch_sync_f(s.queue, nullptr, [](void*) {});
    FSEventStreamRelease(s.stream);
    dispatch_release(s.queue);
}

// FSEvents sees only what this Mac changes on a network share, so a share is polled instead, as one Windows cannot
// watch is. The stream runs from the first start on; a start only asks for what it gathers to be taken.
bool FolderWatch::start() {
    auto& s = *state_;
    auto& g = s.gathered;
    if (!s.stream) {
        g.root = folderAsOnDisk(s.folder);
        if (g.root.empty() || isOnNetwork(s.folder)) return false;
        const void* root = CFStringCreateWithCString(nullptr, g.root.c_str(), kCFStringEncodingUTF8);
        const CFArrayRef roots = CFArrayCreate(nullptr, &root, 1, &kCFTypeArrayCallBacks);
        FSEventStreamContext context{.info = &g};
        s.stream = FSEventStreamCreate(nullptr, told, &context, roots, kFSEventStreamEventIdSinceNow, kLatencySeconds,
                                       kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot |
                                           kFSEventStreamCreateFlagNoDefer);
        CFRelease(roots);
        CFRelease(root);
        if (!s.stream) return false;
        s.queue = dispatch_queue_create("camel.folderwatch", DISPATCH_QUEUE_SERIAL);
        FSEventStreamSetDispatchQueue(s.stream, s.queue);
        if (!FSEventStreamStart(s.stream)) {
            FSEventStreamInvalidate(s.stream);
            FSEventStreamRelease(s.stream);
            s.stream = nullptr;
            dispatch_release(s.queue);
            return false;
        }
    }
    std::scoped_lock lock(g.mutex);
    if (g.lost) return false;
    g.pending = true;
    return true;
}

bool FolderWatch::started() const {
    std::scoped_lock lock(state_->gathered.mutex);
    return state_->gathered.pending;
}

std::optional<FolderChanges> FolderWatch::take() {
    auto& g = state_->gathered;
    std::scoped_lock lock(g.mutex);
    if (!g.pending || (g.named.empty() && !g.overflowed && !g.lost)) return std::nullopt;
    FolderChanges changes{.canBeWatchedOn = true}; // a lost folder too, by another watch once it is back
    if (!g.overflowed && !g.lost) changes.named = std::move(g.named);
    g.named.clear();
    g.overflowed = g.pending = false;
    return changes;
}

} // namespace camel::platform
