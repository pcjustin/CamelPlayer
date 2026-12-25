// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "MacApp/Bridge/UpdateBridge.h"

#include <fstream>
#include <iterator>
#include <mutex>

#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/util/Log.h"
#include "Common/util/ReasonedError.h"
#include "Common/Version.h"

namespace camel::mac {

namespace update = server::update;

namespace {

// `call` gives an optional, whose nothing is the outcome's.
template <class Call> auto found(const char* what, const Call& call) noexcept -> Outcome<typename decltype(call())::value_type> {
    try {
        return {call(), {}};
    } catch (const std::exception& e) {
        log::warn("%s: %s", what, e.what());
        const auto* known = dynamic_cast<const ReasonedError*>(&e);
        return {std::nullopt, {FaultKind::Other, e.what(), failureKey(known ? known->reason : std::string())}};
    }
}

// Before the first download can be there; a later one may be waiting to be installed.
void cleanTempOnce() {
    static std::once_flag cleaned;
    std::call_once(cleaned, [] { update::cleanTemp(dataDirectory()); });
}

} // namespace

DoneOutcome cleanDownload() noexcept {
    return found("update", [] {
        cleanTempOnce();
        return std::optional(true);
    });
}

ReleaseOutcome newerRelease() noexcept {
    return found("update check", [] {
        cleanTempOnce();
        return update::check(CAMEL_VERSION_STRING);
    });
}

ReleaseOutcome sameRelease() noexcept {
    return found("repair", [] {
        cleanTempOnce();
        return update::releaseOf(CAMEL_VERSION_STRING);
    });
}

PreparedOutcome Download::run(const update::Release& release) const noexcept {
    const auto state = state_;
    auto prepared = found("update download", [&] {
        return std::optional(update::prepare(
            release,
            [state](uint64_t done, uint64_t total) {
                if (total > 0) state->percent = int(done * 100 / total);
            },
            state->token));
    });
    if (state->token.cancelled()) prepared = {std::nullopt, {FaultKind::Cancelled, {}, {}}};
    return prepared;
}

bool mayReplaceApp() {
    return platform::mayWriteIn(update::programDirectory().parent_path());
}

DoneOutcome startUpdater(const update::Release& release, const update::Prepared& prepared) noexcept {
    return found("update", [&] {
        update::startUpdater(update::programDirectory(), prepared, dataDirectory(), release.version, CAMEL_VERSION_STRING);
        log::info("update: CamelUpdater takes over to install %s", release.version.c_str());
        return std::optional(true);
    });
}

CheckOutcome checkInstallation(bool full) noexcept {
    return found("installation check", [&] {
        const auto data = dataDirectory();
        full = full || !update::verified(data, CAMEL_VERSION_STRING);
        auto check = update::checkInstallation(update::programDirectory(), full);
        if (check && !check->intact())
            log::warn("installation check: %zu of %zu files missing, %zu damaged", check->missing.size(), check->files,
                      check->damaged.size());
        else if (check && full)
            update::markVerified(data, CAMEL_VERSION_STRING);
        return check;
    });
}

std::string fileLines(const update::InstallCheck& check, const std::string& missing, const std::string& damaged) {
    std::string text;
    for (const auto& path : check.missing) text += missing + "  " + utf8Of(path) + "\n";
    for (const auto& path : check.damaged) text += damaged + "  " + utf8Of(path) + "\n";
    return text;
}

std::optional<update::Result> updateResult(bool installedOnly) {
    const auto data = dataDirectory();
    auto result = update::readResult(data);
    if (!result) return std::nullopt;
    const bool installed = result->kind == update::Result::Kind::Installed;
    if (installedOnly && !installed) return std::nullopt;
    if (installed && result->version == CAMEL_VERSION_STRING && update::signalStarted(data)) return result;
    update::removeResult(data);
    return installed ? std::nullopt : result;
}

void signalStarting() {
    update::signalStarting(dataDirectory());
}

std::string changesSince(const std::string& previous) {
    std::ifstream in(update::programDirectory() / "Contents/Resources/CHANGELOG.md", std::ios::binary);
    const std::string changelog{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return update::changelogSince(changelog, previous, CAMEL_VERSION_STRING);
}

} // namespace camel::mac
