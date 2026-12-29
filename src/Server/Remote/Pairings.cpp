// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Remote/Pairings.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <utility>

#include "Common/platform/Hashes.h"
#include "Common/platform/RandomBytes.h"
#include "Common/util/HeldFiles.h"
#include "Common/util/Log.h"

namespace camel::server {
namespace {

using nlohmann::json;

std::string hex(const uint8_t* bytes, size_t size) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < size; ++i) {
        out += kDigits[bytes[i] >> 4];
        out += kDigits[bytes[i] & 15];
    }
    return out;
}

template <size_t N> std::array<uint8_t, N> randomBytes() {
    std::array<uint8_t, N> bytes{};
    platform::fillWithRandomBytes(bytes.data(), N);
    return bytes;
}

std::string sha256(const std::string& text) {
    const auto digest = platform::sha256Of(text);
    return hex(digest.data(), digest.size());
}

std::string lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

} // namespace

Pairings::Pairings(std::filesystem::path file) : file_(std::move(file)) {
    std::error_code ec;
    if (file_.empty() || !std::filesystem::exists(file_, ec)) return;
    try {
        std::ifstream in(file_, std::ios::binary);
        const auto saved = json::parse(in);
        for (const auto& d : saved.at("devices"))
            stored_.push_back({{d.at("id").get<std::string>(), d.at("name").get<std::string>(), d.value("server", std::string()),
                                d.at("paired").get<int64_t>()},
                               d.at("token").get<std::string>()});
        owned_ = saved.value("owned", !stored_.empty());
        codeRequired_ = saved.value("codeRequired", false);
    } catch (const std::exception& e) {
        // A file it cannot read leaves the Server owned, pairing by a code its own window shows, never open to a claim.
        log::warn("pairing: %s cannot be read: %s", file_.filename().string().c_str(), e.what());
        stored_.clear();
        damaged_ = true;
    }
}

void Pairings::save() const {
    if (file_.empty()) return;
    json devices = json::array();
    for (const auto& s : stored_) {
        json device{{"id", s.device.id}, {"name", s.device.name}, {"paired", s.device.paired}, {"token", s.tokenHash}};
        if (!s.device.server.empty()) device["server"] = s.device.server;
        devices.push_back(std::move(device));
    }
    const auto partial = std::filesystem::path(file_).concat(L".tmp");
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        out << json{{"devices", devices}, {"owned", owned_}, {"codeRequired", codeRequired_}}.dump(2);
        out.close();
        if (!out) {
            std::error_code ignored;
            std::filesystem::remove(partial, ignored);
            throw std::runtime_error("pairing: cannot write the paired devices");
        }
    }
    if (!replacedOnceNotHeld(partial, file_)) throw std::runtime_error("pairing: cannot replace the paired devices");
}

bool Pairings::owned() const {
    std::lock_guard lock(mutex_);
    return damaged_ || owned_;
}

bool Pairings::codeRequired() const {
    std::lock_guard lock(mutex_);
    return damaged_ || codeRequired_;
}

void Pairings::requireCode(bool required) {
    std::lock_guard lock(mutex_);
    codeRequired_ = required;
    owned_ = owned_ || required;
    damaged_ = false;
    if (!required) {
        code_.reset();
        wrong_ = 0;
        stoppedUntil_ = 0;
    }
    save();
}

Pairings::Answer Pairings::rename(const std::string& device, const std::string& name) {
    std::lock_guard lock(mutex_);
    Answer answer;
    const auto taken = [&](const std::string& n) {
        return std::ranges::any_of(stored_,
                                   [&](const Stored& s) { return s.device.id != device && lower(s.device.name) == lower(n); });
    };
    const auto own = std::ranges::find(stored_, device, [](const Stored& s) { return s.device.id; });
    if (own == stored_.end()) {
        answer.error = "notPaired";
        return answer;
    }
    if (name.empty() || taken(name)) {
        answer.error = "nameTaken";
        const std::string base = name.empty() ? own->device.name : name;
        answer.suggestion = base;
        for (int n = 2; taken(answer.suggestion); ++n) answer.suggestion = base + " (" + std::to_string(n) + ")";
        return answer;
    }
    own->device.name = name;
    answer.device = device;
    save();
    return answer;
}

Pairings::Answer Pairings::pair(const std::string& name, const std::string& code, int64_t now, const std::string& server,
                                bool trusted) {
    std::lock_guard lock(mutex_);
    Answer answer;
    if (now < stoppedUntil_) {
        answer.error = "stopped";
        answer.stoppedUntil = stoppedUntil_;
        return answer;
    }
    // The code first: a device that may not pair is not told which names the paired ones have.
    const bool needsCode = (damaged_ || (owned_ && codeRequired_)) && !trusted;
    if (needsCode) {
        if (code.empty()) {
            answer.error = "codeNeeded";
            return answer;
        }
        if (!code_ || code != code_->first || now > code_->second) {
            answer.error = "wrongCode";
            if (++wrong_ >= kWrongCodes) {
                wrong_ = 0;
                code_.reset();
                stoppedUntil_ = now + kStoppedForMs;
                answer.stoppedUntil = stoppedUntil_;
                answer.stoppedNow = true;
            }
            return answer;
        }
    }
    const auto taken = [this](const std::string& n) {
        return std::ranges::any_of(stored_, [&](const Stored& s) { return lower(s.device.name) == lower(n); });
    };
    if (name.empty() || taken(name)) {
        answer.error = "nameTaken";
        const std::string base = name.empty() ? std::string("Control point") : name;
        answer.suggestion = base;
        for (int n = 2; taken(answer.suggestion); ++n) answer.suggestion = base + " (" + std::to_string(n) + ")";
        return answer;
    }
    if (needsCode) code_.reset();
    wrong_ = 0;
    const auto id = randomBytes<8>();
    const auto token = randomBytes<32>();
    answer.device = hex(id.data(), id.size());
    answer.token = hex(token.data(), token.size());
    stored_.push_back({{answer.device, name, server, now}, sha256(answer.token)});
    const bool wasDamaged = std::exchange(damaged_, false), wasOwned = std::exchange(owned_, true);
    try {
        save();
    } catch (...) {
        stored_.pop_back();
        damaged_ = wasDamaged;
        owned_ = wasOwned;
        throw;
    }
    return answer;
}

std::string Pairings::newCode(int64_t now) {
    const auto bytes = randomBytes<4>();
    const uint32_t value = (uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3]) % 1'000'000;
    char text[8] = {};
    std::snprintf(text, sizeof(text), "%06u", value);
    std::lock_guard lock(mutex_);
    code_ = {text, now + kCodeLifetimeMs};
    return text;
}

std::optional<PairedDevice> Pairings::deviceOf(const std::string& token) const {
    if (token.empty()) return std::nullopt;
    const auto hash = sha256(token);
    std::lock_guard lock(mutex_);
    const auto found = std::ranges::find(stored_, hash, &Stored::tokenHash);
    if (found == stored_.end()) return std::nullopt;
    return found->device;
}

std::vector<PairedDevice> Pairings::devices() const {
    std::lock_guard lock(mutex_);
    std::vector<PairedDevice> out;
    out.reserve(stored_.size());
    for (const auto& s : stored_) out.push_back(s.device);
    return out;
}

bool Pairings::revoke(const std::string& device) {
    std::lock_guard lock(mutex_);
    const auto erased = std::erase_if(stored_, [&](const Stored& s) { return s.device.id == device; });
    if (erased) save();
    return erased > 0;
}

std::optional<std::string> Pairings::proofFor(const std::string& server) const {
    if (server.empty()) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto newest =
        std::ranges::find(stored_.rbegin(), stored_.rend(), server, [](const Stored& s) { return s.device.server; });
    if (newest == stored_.rend()) return std::nullopt;
    return newest->tokenHash;
}

std::string Pairings::proofOf(const std::string& token) {
    return sha256(token);
}

std::string Pairings::challenge() {
    const auto bytes = randomBytes<16>();
    return hex(bytes.data(), bytes.size());
}

std::string Pairings::answerTo(const std::string& challenge, const std::string& proof) {
    const auto digest = platform::hmacSha256Of(proof, challenge);
    return hex(digest.data(), digest.size());
}

std::filesystem::path Pairings::fileIn(const std::filesystem::path& data) {
    return data / L"pairings.json";
}

void Pairings::resetOwner() {
    std::lock_guard lock(mutex_);
    stored_.clear();
    damaged_ = false;
    owned_ = false;
    code_.reset();
    wrong_ = 0;
    stoppedUntil_ = 0;
    save();
}

} // namespace camel::server
