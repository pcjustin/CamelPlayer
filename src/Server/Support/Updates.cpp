// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Support/Updates.h"

#include <nlohmann/json.hpp>

#if defined(__APPLE__)
#include <Security/Security.h>
#include <copyfile.h>
#endif

#include <algorithm>
#include <charconv>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "Common/platform/ChildProcess.h"
#include "Common/platform/Environment.h"
#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Process.h"
#include "Common/platform/Sha256.h"
#include "Common/platform/TextEncoding.h"
#include "Common/util/ReasonedError.h"
#include "Common/util/Zip.h"
#include "Server/Support/Http.h"
#include "Updater/UpdateFiles.h"

namespace camel::server::update {

namespace {

namespace files = camel::updatefiles;

constexpr char kGitHubApi[] = "https://api.github.com";
constexpr char kLatestPath[] = "/repos/pcjustin/CamelPlayer/releases/latest";
constexpr char kTagPath[] = "/repos/pcjustin/CamelPlayer/releases/tags/v";

class NotFound : public ReasonedError {
public:
    NotFound() : ReasonedError("answer", "HTTP 404") {}
};

std::string versionText(const Version& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

void fail(const char* what, uint32_t error) {
    throw std::runtime_error(std::string(what) + " failed (" + std::to_string(error) + ")");
}

// Streams the body of a successful GET to `sink`; `onLength` receives Content-Length (0 when the server sends none).
void get(const std::string& url, const char* accept, const CancellationToken& token,
         const std::function<void(uint64_t)>& onLength, const std::function<void(const char*, size_t)>& sink) {
    try {
        http::get(
            url, accept, token,
            [&](unsigned status, uint64_t length) {
                if (status == 404) throw NotFound();
                if (status != 200) throw ReasonedError("answer", "HTTP " + std::to_string(status));
                if (onLength) onLength(length);
            },
            sink);
    } catch (const ReasonedError&) {
        throw;
    } catch (const std::exception& e) {
        throw ReasonedError("network", e.what());
    }
}

// The entry name as a relative path below the target folder; refuses absolute paths, drives and "..".
std::filesystem::path entryPath(const std::string& name, bool utf8) {
    std::string text = utf8 ? name : platform::utf8FromDosEncoding(name);
    std::ranges::replace(text, '\\', '/');
    if (text.empty() || text.front() == '/' || text.find(':') != std::string::npos)
        throw std::runtime_error("zip: unsafe entry name " + name);
    std::filesystem::path path;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = std::min(text.find('/', start), text.size());
        const std::string part = text.substr(start, end - start);
        if (part == "..") throw std::runtime_error("zip: unsafe entry name " + name);
        if (!part.empty() && part != ".") path /= pathFromUtf8(part);
        start = end + 1;
    }
    return path;
}

} // namespace

std::optional<Version> parseVersion(std::string_view text) {
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.remove_prefix(1);
    Version v;
    int* fields[] = {&v.major, &v.minor, &v.patch};
    const char* at = text.data();
    const char* end = text.data() + text.size();
    for (size_t i = 0; i < std::size(fields); ++i) {
        if (i > 0) {
            if (at == end || *at != '.') return std::nullopt;
            ++at;
        }
        if (at == end || *at < '0' || *at > '9') return std::nullopt;
        const auto [next, error] = std::from_chars(at, end, *fields[i]);
        if (error != std::errc()) return std::nullopt;
        at = next;
    }
    if (at != end) return std::nullopt;
    return v;
}

namespace {

// GitHub answers null for a field it has nothing for, as the notes of a release without them.
std::string textOf(const nlohmann::json& j, const char* key) {
    const auto found = j.find(key);
    return found != j.end() && found->is_string() ? found->get<std::string>() : std::string();
}

bool flagOf(const nlohmann::json& j, const char* key) {
    const auto found = j.find(key);
    return found != j.end() && found->is_boolean() && found->get<bool>();
}

// The stable release `json` describes when `wanted` accepts its version and it has the zip and the sums.
std::optional<Release> releaseFrom(const std::string& json, bool allowHttp, const std::function<bool(const Version&)>& wanted) {
    const auto j = nlohmann::json::parse(json, nullptr, false);
    if (j.is_discarded()) throw ReasonedError("answer", "the answer is not GitHub's"); // as a hotel's sign-in page is
    if (flagOf(j, "draft") || flagOf(j, "prerelease")) return std::nullopt;
    const auto tagged = parseVersion(textOf(j, "tag_name"));
    if (!tagged || !wanted(*tagged)) return std::nullopt;
    Release release;
    release.version = versionText(*tagged);
    release.notes = textOf(j, "body");
    release.zipName = "CamelPlayer-" + release.version + kPackage;
    const std::string sumsName = "CamelPlayer-" + release.version + kSums;
    const auto usable = [allowHttp](const std::string& url) {
        return url.starts_with("https://") || (allowHttp && url.starts_with("http://"));
    };
    if (const auto assets = j.find("assets"); assets != j.end() && assets->is_array())
        for (const auto& asset : *assets) {
            const auto name = textOf(asset, "name");
            const auto url = textOf(asset, "browser_download_url");
            if (!usable(url)) continue;
            if (name == release.zipName) release.zipUrl = url;
            if (name == sumsName) release.sumsUrl = url;
        }
    if (release.zipUrl.empty() || release.sumsUrl.empty()) return std::nullopt;
    return release;
}

} // namespace

std::optional<Release> newerRelease(const std::string& json, std::string_view current, bool allowHttp) {
    const auto installed = parseVersion(current);
    return releaseFrom(json, allowHttp, [&](const Version& v) { return installed && *installed < v; });
}

std::optional<Release> exactRelease(const std::string& json, std::string_view version, bool allowHttp) {
    const auto wanted = parseVersion(version);
    return releaseFrom(json, allowHttp, [&](const Version& v) { return wanted && *wanted == v; });
}

std::optional<std::string> checksumFor(std::string_view sums, std::string_view fileName) {
    std::istringstream lines{std::string(sums)};
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string hash, name;
        fields >> hash >> name;
        if (!name.empty() && name.front() == '*') name.erase(0, 1); // binary-mode marker of sha256sum
        if (name != fileName || hash.size() != 64) continue;
        for (auto& c : hash) c = char(tolower(uint8_t(c)));
        if (hash.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
        return hash;
    }
    return std::nullopt;
}

std::string sha256File(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + utf8Of(file.filename()));
    platform::Sha256 hash;
    std::vector<char> buffer(1 << 20);
    while (in) {
        in.read(buffer.data(), std::streamsize(buffer.size()));
        if (in.gcount() > 0) hash.update(buffer.data(), size_t(in.gcount()));
    }
    std::string hex;
    for (const auto byte : hash.finish()) {
        constexpr char kDigits[] = "0123456789abcdef";
        hex += kDigits[byte >> 4];
        hex += kDigits[byte & 15];
    }
    return hex;
}

void extractZip(const std::filesystem::path& zip, const std::filesystem::path& directory) {
    std::ifstream in(zip, std::ios::binary);
    if (!in) throw std::runtime_error("zip: cannot open the file");
    const std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    // One entry inflated at a time: all of them at once held the release twice over in memory, unpacked and zipped. A
    // damaged entry still leaves no folder behind.
    try {
        for (const auto& item : listZip(data)) {
            const auto target = directory / entryPath(item.name, item.utf8);
            if (item.directory) {
                std::filesystem::create_directories(target);
                continue;
            }
            const std::string bytes = zipData(data, item);
            std::filesystem::create_directories(target.parent_path());
            std::ofstream file(target, std::ios::binary | std::ios::trunc);
            file.write(bytes.data(), std::streamsize(bytes.size()));
            file.close();
            if (!file) throw ReasonedError("write", "zip: cannot write " + item.name);
        }
    } catch (...) {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
        throw;
    }
}

std::string apiBase() {
    if (auto named = platform::environmentText("CAMELPLAYER_UPDATE_URL")) {
        std::string base = std::move(*named);
        while (base.ends_with('/')) base.pop_back();
        if (base.starts_with("http://127.0.0.1:") || base.starts_with("http://localhost:")) return base;
    }
    return kGitHubApi;
}

std::string latestReleaseUrl() {
    return apiBase() + kLatestPath;
}

std::string httpGet(const std::string& url, const CancellationToken& token) {
    std::string body;
    get(url, "application/vnd.github+json", token, {}, [&body](const char* data, size_t size) { body.append(data, size); });
    return body;
}

void download(const std::string& url, const std::filesystem::path& file, const Progress& progress,
              const CancellationToken& token) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) throw ReasonedError("write", "cannot create " + utf8Of(file.filename()));
    uint64_t total = 0, done = 0;
    get(
        url, "application/octet-stream", token, [&total](uint64_t length) { total = length; },
        [&](const char* data, size_t size) {
            out.write(data, std::streamsize(size));
            done += size;
            if (progress) progress(done, total);
        });
    out.close();
    if (!out) throw ReasonedError("write", "cannot write " + utf8Of(file.filename()));
}

std::optional<Release> check(std::string_view current, const CancellationToken& token) {
    std::string body;
    try {
        body = httpGet(latestReleaseUrl(), token);
    } catch (const NotFound&) {
        return std::nullopt; // no release published yet
    }
    return newerRelease(body, current, apiBase() != kGitHubApi);
}

std::optional<Release> releaseOf(std::string_view version) {
    std::string body;
    try {
        body = httpGet(apiBase() + kTagPath + std::string(version));
    } catch (const NotFound&) {
        return std::nullopt;
    }
    return exactRelease(body, version, apiBase() != kGitHubApi);
}

std::filesystem::path tempDirectory() {
    const auto temp = platform::temporaryFolder();
    if (temp.empty()) throw std::runtime_error("no temp folder");
    return temp / L"CamelPlayer-update";
}

#if defined(__APPLE__)
namespace {

// Copies the app out of the disk image to `app`.
void unpackImage(const std::filesystem::path& image, const std::filesystem::path& app) {
    const auto disk = app.parent_path() / "disk";
    const auto hdiutil = [](const std::string& arguments) {
        const auto finished = platform::runForItsOutput("/usr/bin/hdiutil " + arguments);
        return finished && finished->exitCode == 0;
    };
    const std::string quotedDisk = "\"" + utf8Of(disk) + "\"";
    std::filesystem::create_directories(disk);
    hdiutil("detach -quiet -force " + quotedDisk); // left by one that was ended midway
    if (!hdiutil("attach -quiet -nobrowse -readonly -noautoopen -mountpoint " + quotedDisk + " \"" + utf8Of(image) + "\""))
        throw std::runtime_error("the disk image cannot be opened");
    const bool copied =
        copyfile((disk / "CamelPlayer.app").c_str(), app.c_str(), nullptr, COPYFILE_ALL | COPYFILE_RECURSIVE) == 0;
    hdiutil("detach -quiet -force " + quotedDisk);
    if (!copied) throw ReasonedError("write", "CamelPlayer.app cannot be copied from the disk image");
}

// Whether the program is as it was signed; the manifest covers the other files.
bool signatureHolds(const std::filesystem::path& app) {
    const std::string path = utf8Of(app);
    const CFURLRef url =
        CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(path.data()), CFIndex(path.size()), true);
    SecStaticCodeRef code = nullptr;
    bool holds = false;
    if (SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) == errSecSuccess) {
        holds = SecStaticCodeCheckValidity(code, kSecCSDoNotValidateResources | kSecCSCheckAllArchitectures, nullptr) ==
                errSecSuccess;
        CFRelease(code);
    }
    CFRelease(url);
    return holds;
}

} // namespace
#endif

Prepared prepare(const Release& release, const Progress& progress, const CancellationToken& token) try {
    const auto folder = tempDirectory() / pathFromUtf8(release.version);
    std::filesystem::create_directories(folder);
    const auto zip = folder / pathFromUtf8(release.zipName);
    const auto sums = folder / L"SHA256SUMS.txt";
    download(release.sumsUrl, sums, {}, token);
    download(release.zipUrl, zip, progress, token);
    std::ifstream sumsFile(sums, std::ios::binary);
    const std::string sumsText{std::istreambuf_iterator<char>(sumsFile), std::istreambuf_iterator<char>()};
    sumsFile.close();
    const auto expected = checksumFor(sumsText, release.zipName);
    std::error_code error;
    if (!expected || sha256File(zip) != *expected) {
        std::filesystem::remove_all(folder, error);
        throw std::runtime_error(expected ? "the download does not match its SHA-256 checksum"
                                          : "the checksum file does not list " + release.zipName);
    }
    const auto files = folder / L"files";
    std::filesystem::remove_all(files, error);
#if defined(__APPLE__)
    unpackImage(zip, files);
#else
    extractZip(zip, files);
#endif
    for (const auto* needed : {files::kPlayer, files::kManifest})
        if (!std::filesystem::exists(files / needed, error))
            throw std::runtime_error("the package has no " + utf8Of(std::filesystem::path(needed).filename()));
    return {files, sha256File(files / files::kManifest)};
} catch (const ReasonedError&) {
    throw;
} catch (const std::filesystem::filesystem_error& e) {
    throw ReasonedError("write", e.what());
} catch (const std::exception& e) {
    throw ReasonedError("download", e.what()); // not what was published, or not a package
}

void startUpdater(const std::filesystem::path& programDirectory, const Prepared& prepared,
                  const std::filesystem::path& dataDirectory, std::string_view version, std::string_view current) {
    const auto updater = tempDirectory() / std::filesystem::path(files::kUpdater).filename();
    std::filesystem::copy_file(programDirectory / files::kUpdater, updater, std::filesystem::copy_options::overwrite_existing);
    const auto quoted = [](const std::filesystem::path& path) {
        std::string text = utf8Of(path);
        while (text.size() > 3 && (text.back() == '\\' || text.back() == '/')) text.pop_back();
        return "\"" + text + "\"";
    };
    const std::string command = quoted(updater) + " --pid " + std::to_string(platform::processId()) + " --app " +
                                quoted(programDirectory) + " --files " + quoted(prepared.files) + " --data " +
                                quoted(dataDirectory) + " --version " + std::string(version) + " --from " + std::string(current) +
                                " --manifest " + prepared.manifestSha256;
    if (const auto error = platform::startProgram(updater, command, updater.parent_path())) fail("starting the updater", *error);
}

void cleanTemp(const std::filesystem::path& dataDirectory) {
    std::error_code error;
    if (std::filesystem::exists(dataDirectory / files::kResult, error)) return;
    // The only whole copy of data that a roll-back could not put back.
    if (std::filesystem::exists(tempDirectory() / files::kDataBackup, error)) return;
    std::filesystem::remove_all(tempDirectory(), error);
}

std::optional<Result> readResult(const std::filesystem::path& dataDirectory) {
    std::ifstream in(dataDirectory / files::kResult);
    std::string kind, version, previous;
    if (!(in >> kind >> version)) return std::nullopt;
    in >> previous;
    if (kind == "installed") return Result{Result::Kind::Installed, version, previous};
    if (kind == "failed") return Result{Result::Kind::Failed, version, {}};
    if (kind == "undone") return Result{Result::Kind::Undone, version, {}};
    if (kind == "cancelled") return Result{Result::Kind::Cancelled, version, {}};
    return std::nullopt;
}

void removeResult(const std::filesystem::path& dataDirectory) {
    std::error_code error;
    std::filesystem::remove(dataDirectory / files::kResult, error);
}

void signalStarting(const std::filesystem::path& dataDirectory) {
    const auto result = readResult(dataDirectory);
    if (result && result->kind == Result::Kind::Installed) std::ofstream(dataDirectory / files::kStarting) << 1;
}

bool signalStarted(const std::filesystem::path& dataDirectory) {
    std::error_code error;
    std::filesystem::remove(dataDirectory / files::kStarting, error);
    if (std::filesystem::exists(dataDirectory / files::kStarted, error)) {
        std::filesystem::remove(dataDirectory / files::kStarted, error);
        removeResult(dataDirectory);
        return false;
    }
    std::ofstream(dataDirectory / files::kStarted) << 1;
    return true;
}

std::filesystem::path programDirectory() {
    const auto folder = platform::programPath().parent_path();
#if defined(__APPLE__)
    if (const auto app = folder.parent_path().parent_path(); app.extension() == ".app") return app;
#endif
    return folder;
}

std::vector<ManifestEntry> parseManifest(std::string_view text) {
    std::vector<ManifestEntry> entries;
    std::istringstream lines{std::string(text)};
    std::string line;
    while (std::getline(lines, line)) {
        if (line.ends_with('\r')) line.pop_back();
        if (line.empty()) continue;
        const auto hashEnd = line.find("  ");
        const auto sizeEnd = hashEnd == std::string::npos ? hashEnd : line.find("  ", hashEnd + 2);
        if (sizeEnd == std::string::npos || hashEnd != 64) throw std::runtime_error("manifest: malformed line " + line);
        ManifestEntry entry;
        entry.sha256 = line.substr(0, 64);
        if (entry.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
            throw std::runtime_error("manifest: malformed line " + line);
        const char* first = line.data() + hashEnd + 2;
        const char* last = line.data() + sizeEnd;
        if (const auto [end, error] = std::from_chars(first, last, entry.size); error != std::errc() || end != last)
            throw std::runtime_error("manifest: malformed line " + line);
        try {
            entry.path = entryPath(line.substr(sizeEnd + 2), true);
        } catch (const std::runtime_error&) {
            throw std::runtime_error("manifest: unsafe path " + line);
        }
        if (entry.path.empty()) throw std::runtime_error("manifest: malformed line " + line);
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::optional<InstallCheck> checkInstallation(const std::filesystem::path& programDirectory, bool full) {
    std::error_code error;
    const auto manifest = programDirectory / files::kManifest;
    if (!std::filesystem::exists(manifest, error)) return std::nullopt;
    std::ifstream in(manifest, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + utf8Of(manifest.filename()));
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    InstallCheck check;
    for (const auto& entry : parseManifest(text)) {
        ++check.files;
        const auto file = programDirectory / entry.path;
        const auto size = std::filesystem::file_size(file, error);
        if (error) {
            check.missing.push_back(entry.path);
            continue;
        }
        bool same = size == entry.size;
        if (same && full) {
            try {
                same = sha256File(file) == entry.sha256;
            } catch (const std::runtime_error&) {
                same = false;
            }
        }
        if (!same) check.damaged.push_back(entry.path);
    }
#if defined(__APPLE__)
    if (programDirectory.extension() == ".app") {
        ++check.files;
        if (!std::filesystem::exists(programDirectory / files::kPlayer, error))
            check.missing.emplace_back(files::kPlayer);
        else if (full && !signatureHolds(programDirectory))
            check.damaged.emplace_back(files::kPlayer);
    }
#endif
    return check;
}

bool verified(const std::filesystem::path& dataDirectory, std::string_view version) {
    std::ifstream in(dataDirectory / files::kVerified);
    std::string stored;
    return in >> stored && stored == version;
}

void markVerified(const std::filesystem::path& dataDirectory, std::string_view version) {
    std::ofstream(dataDirectory / files::kVerified) << version << '\n';
}

std::string describeInstallation(const std::filesystem::path& programDirectory) {
    std::optional<InstallCheck> check;
    try {
        check = checkInstallation(programDirectory, true);
    } catch (const std::exception& e) {
        return std::string("The installation could not be checked: ") + e.what() + "\n";
    }
    if (!check) return "No install-manifest.txt: a development build, or the list was removed.\n";
    std::string text = std::to_string(check->files) + " files listed, " + std::to_string(check->missing.size()) + " missing, " +
                       std::to_string(check->damaged.size()) + " damaged.\n";
    const auto generic = [](const std::filesystem::path& path) {
        auto spelled = utf8Of(path);
        std::ranges::replace(spelled, '\\', '/');
        return spelled;
    };
    for (const auto& path : check->missing) text += "missing: " + generic(path) + "\n";
    for (const auto& path : check->damaged) text += "damaged: " + generic(path) + "\n";
    return text;
}

std::string changelogSince(const std::string& changelog, std::string_view previous, std::string_view version) {
    const auto to = parseVersion(version);
    if (!to) return {};
    const auto from = parseVersion(previous);
    const auto wanted = [&](const Version& v) { return from ? *from < v && v <= *to : v == *to; };
    const auto trimmed = [](const std::string& text) {
        const auto first = text.find_first_not_of('\n');
        const auto last = text.find_last_not_of('\n');
        return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
    };
    std::vector<std::pair<std::string, std::string>> sections;
    std::istringstream lines(changelog);
    std::string line;
    bool inside = false;
    while (std::getline(lines, line)) {
        if (line.ends_with('\r')) line.pop_back();
        if (line.starts_with("## ")) {
            const std::string heading = line.substr(3, line.find(' ', 3) - 3);
            const auto v = parseVersion(heading);
            inside = v && wanted(*v);
            if (inside) sections.emplace_back(heading, std::string());
            continue;
        }
        if (inside) sections.back().second += line + "\n";
    }
    if (sections.size() == 1) return trimmed(sections.front().second);
    std::string text;
    for (const auto& [heading, body] : sections) text += (text.empty() ? "" : "\n\n") + heading + "\n" + trimmed(body);
    return text;
}

} // namespace camel::server::update
