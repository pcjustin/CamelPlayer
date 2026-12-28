// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// API versions and Server updates from a Control point (docs/Plan.md §17.8).
#include <gtest/gtest.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "Common/platform/Paths.h"
#include "Common/util/Log.h"
#include "Common/util/ReasonedError.h"
#include "FakeHttp.h"
#include "OutputBridge/CaptureOutput.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Remote/RemoteAccess.h"
#include "Server/Remote/RemoteServer.h"
#include "Server/Support/Updates.h"
#include "TestUtil.h"
#include "UpdatePackage.h"

using namespace camel;
using namespace camel::server;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

std::string readText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Points the update check at a fake GitHub and the downloads into the test's folder.
#if defined(_WIN32)
class Redirected {
public:
    Redirected(const testutil::FakeHttp& github, const fs::path& temp) {
        const std::string base = github.base();
        SetEnvironmentVariableW(L"CAMELPLAYER_UPDATE_URL", std::wstring(base.begin(), base.end()).c_str());
        GetEnvironmentVariableW(L"TMP", oldTemp_, DWORD(std::size(oldTemp_)));
        fs::create_directories(temp);
        SetEnvironmentVariableW(L"TMP", (temp.wstring() + L"\\").c_str());
    }
    ~Redirected() {
        SetEnvironmentVariableW(L"CAMELPLAYER_UPDATE_URL", nullptr);
        SetEnvironmentVariableW(L"TMP", oldTemp_);
    }
    Redirected(const Redirected&) = delete;
    Redirected& operator=(const Redirected&) = delete;

private:
    wchar_t oldTemp_[MAX_PATH] = {};
};

bool elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated;
}
#else
class Redirected {
public:
    Redirected(const testutil::FakeHttp& github, const fs::path& temp) {
        setenv("CAMELPLAYER_UPDATE_URL", github.base().c_str(), 1);
        if (const char* old = std::getenv("TMPDIR")) oldTemp_ = old;
        fs::create_directories(temp);
        setenv("TMPDIR", temp.c_str(), 1);
    }
    ~Redirected() {
        unsetenv("CAMELPLAYER_UPDATE_URL");
        if (oldTemp_)
            setenv("TMPDIR", oldTemp_->c_str(), 1);
        else
            unsetenv("TMPDIR");
    }
    Redirected(const Redirected&) = delete;
    Redirected& operator=(const Redirected&) = delete;

private:
    std::optional<std::string> oldTemp_;
};

bool elevated() {
    return geteuid() == 0;
}
#endif

class ServerUpdateTest : public ::testing::Test {
protected:
    fs::path dir;
    std::unique_ptr<LocalServer> local;
    std::unique_ptr<RemoteAccess> access;
    std::vector<std::unique_ptr<RemoteServer>> points;
    testutil::FakeHttp github;
    std::optional<Redirected> redirected;
    std::mutex mutex;
    std::optional<std::pair<update::Release, update::Prepared>> installed;

    void SetUp() override {
        dir = testutil::tempDir() / "server-update" /
              (std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + "-" +
               std::to_string(camel::platform::processId()) + "-" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir / "data");
        redirected.emplace(github, dir / "temp");
    }

    void TearDown() override {
        points.clear();
        if (access) access->stop();
        access.reset();
        if (local) local->shutdown();
        local.reset();
        redirected.reset();
    }

    void start(const fs::path& programDirectory) {
        Settings s;
        s.autoplay = false;
        s.allowControl = true;
        s.wasapi.deviceId = "zone-1";
        SavedOutput output;
        output.backend = Backend::Wasapi;
        output.id = output.wasapi.deviceId = "zone-1";
        output.name = "Zone 1";
        output.enabled = true;
        output.zone.autoplay = false;
        s.outputs.push_back(output);
        local = std::make_unique<LocalServer>(fromJson(toJson(s)), fs::path{}, [this](const Settings&) {
            audio::CaptureOptions options;
            options.file = dir / "zone.raw";
            options.accepts = [](const audio::DeviceFormat& f) { return f.type == audio::SampleType::Int32; };
            options.realtime = true;
            return audio::createCaptureOutput(options);
        });
        RemoteAccess::Options options;
        options.data = dir / "data";
        options.name = "Test PC";
        options.port = 0;
        options.loopbackOnly = true;
        options.announce = false;
        options.appVersion = "0.6.0";
        options.programDirectory = programDirectory;
        access = std::make_unique<RemoteAccess>(*local, options);
        access->setInstall([this](const update::Release& release, const update::Prepared& prepared) {
            std::lock_guard lock(mutex);
            installed.emplace(release, prepared);
        });
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!access->port() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
        ASSERT_TRUE(access->port());
    }

    RemoteServer& connect() {
        const auto name = "Control " + std::to_string(points.size() + 1);
        const auto port = *access->port();
        const auto paired = RemoteServer::pair("127.0.0.1", port, name, points.empty() ? "" : access->pairingCode());
        RemoteServer::Options options;
        options.host = "127.0.0.1";
        options.port = port;
        options.cache = dir / "cache";
        options.token = paired.token;
        options.appVersion = "0.6.0";
        points.push_back(std::make_unique<RemoteServer>(options));
        return *points.back();
    }

    void publish(const std::string& version) {
        const auto base = github.base();
        github.route("/repos/pcjustin/CamelPlayer/releases/latest",
                     R"({"tag_name":"v)" + version + R"(","draft":false,"prerelease":false,"body":"Notes","assets":[)" +
                         R"({"name":"CamelPlayer-)" + version + update::kPackage + R"(","browser_download_url":")" + base +
                         R"(/zip"},{"name":"CamelPlayer-)" + version + update::kSums + R"(","browser_download_url":")" + base +
                         R"(/sums"}]})");
        const auto zipFile = dir / "release.zip";
        github.route("/zip", testutil::makePackage(zipFile, {{testutil::packageEntry(updatefiles::kPlayer), "new"},
                                                             {testutil::packageEntry(updatefiles::kManifest), "the list"}}));
        github.route("/sums", update::sha256File(zipFile) + "  CamelPlayer-" + version + update::kPackage + "\n");
    }
};

} // namespace

// A Control point inside the Server's range of API versions connects; outside it, it is told which side needs an
// update.
TEST(ApiVersionTest, AControlPointOutsideTheServersVersionsIsToldWhichSideToUpdate) {
    const auto dir = testutil::tempDir() / ("api-versions-" + std::to_string(camel::platform::processId()));
    fs::create_directories(dir);
    LocalServer local(Settings{}, fs::path{});
    ApiServer::Options served;
    served.port = 0;
    served.loopbackOnly = true;
    served.apiMin = 2;
    served.apiMax = 3;
    served.appVersion = "0.7.0";
    ApiServer api(local, served);
    const auto paired = RemoteServer::pair("127.0.0.1", api.port(), "Control", "");
    const auto open = [&](uint32_t version) {
        RemoteServer::Options options;
        options.host = "127.0.0.1";
        options.port = api.port();
        options.cache = dir / "cache";
        options.token = paired.token;
        options.apiVersion = version;
        options.appVersion = "0.7.0";
        return std::make_unique<RemoteServer>(options);
    };
    for (const uint32_t inside : {2U, 3U}) {
        const auto point = open(inside);
        EXPECT_EQ(point->link(), IServer::Link::Connected);
        EXPECT_EQ(point->serverVersion(), "0.7.0");
    }
    try {
        open(4);
        ADD_FAILURE() << "a newer Control point connected";
    } catch (const VersionMismatch& e) {
        EXPECT_TRUE(e.serverOlder);
        EXPECT_EQ(e.serverVersion, "0.7.0");
    }
    try {
        open(1);
        ADD_FAILURE() << "an older Control point connected";
    } catch (const VersionMismatch& e) {
        EXPECT_FALSE(e.serverOlder);
    }
    local.shutdown();
}

// Update Server: the Server finds the release itself and says what stops, the zones playing and the other Control
// points, then installs it, verified, through its own way out.
TEST_F(ServerUpdateTest, AControlPointHasTheServerFindAndInstallTheRelease) {
    start(dir / "program");
    fs::create_directories(dir / "program");
    auto& asking = connect();
    connect();
    publish("0.6.1");
    Command play;
    play.kind = CommandKind::QueueReplace;
    play.sources.emplace_back(utf8Of(testutil::testFile("16-44.1k")));
    local->submit(play);
    local->waitIdle();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (local->snapshot().playback.state != PlaybackState::Playing && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(20ms);

    const auto state = asking.serverUpdate();
    EXPECT_EQ(state["version"], "0.6.0");
    EXPECT_EQ(state["release"]["version"], "0.6.1");
    EXPECT_EQ(state["administrator"], false);
    EXPECT_EQ(state["playing"], nlohmann::json::array({"Zone 1"}));
    EXPECT_EQ(state["connected"], nlohmann::json::array({"Control 2"})) << "the others, not the one asking";

    EXPECT_EQ(asking.updateServer(), "0.6.1");
    const auto until = std::chrono::steady_clock::now() + 10s;
    for (;;) {
        {
            std::lock_guard lock(mutex);
            if (installed || std::chrono::steady_clock::now() > until) break;
        }
        std::this_thread::sleep_for(20ms);
    }
    std::lock_guard lock(mutex);
    ASSERT_TRUE(installed);
    EXPECT_EQ(installed->first.version, "0.6.1");
    EXPECT_EQ(readText(installed->second.files / camel::updatefiles::kPlayer), "new") << "downloaded and checked on the Server";
}

TEST_F(ServerUpdateTest, AServerOfAnotherReleaseIsNotControlledButCanBeUpdated) {
    start(dir / "program");
    RemoteServer::Options options;
    options.host = "127.0.0.1";
    options.port = *access->port();
    options.cache = dir / "cache";
    options.token = RemoteServer::pair("127.0.0.1", options.port, "Control", "").token;
    for (const auto& [own, serverOlder] : {std::pair{"0.6.1", true}, std::pair{"0.5.9", false}}) {
        options.appVersion = own;
        try {
            RemoteServer controls(options);
            ADD_FAILURE() << own << " controls 0.6.0";
        } catch (const VersionMismatch& e) {
            EXPECT_EQ(e.serverOlder, serverOlder) << own;
            EXPECT_EQ(e.serverVersion, "0.6.0");
        }
    }
    options.anyVersion = true;
    RemoteServer updates(options);
    EXPECT_EQ(updates.link(), IServer::Link::Connected);
    publish("0.6.1");
    EXPECT_EQ(updates.updateServer(), "0.6.1");
}

TEST_F(ServerUpdateTest, AServerUpToDateHasNothingToInstall) {
    start(dir / "program");
    auto& asking = connect();
    publish("0.6.0");
    EXPECT_TRUE(asking.serverUpdate()["release"].is_null());
    EXPECT_THROW(asking.updateServer(), std::invalid_argument);
    std::lock_guard lock(mutex);
    EXPECT_FALSE(installed);
}

TEST_F(ServerUpdateTest, AControlPointIsToldWhyTheServerFoundNoRelease) {
    start(dir / "program");
    auto& asking = connect();
    github.route("/repos/pcjustin/CamelPlayer/releases/latest", "busy", 503);
    try {
        asking.serverUpdate();
        FAIL();
    } catch (const ReasonedError& e) {
        EXPECT_EQ(e.reason, "answer") << e.what();
    }
}

TEST_F(ServerUpdateTest, AnUpdateAskedForThatFailsIsLoggedByTheServer) {
    start(dir / "program");
    auto& asking = connect();
    publish("0.6.1");
    github.route("/sums", std::string(64, '0') + "  CamelPlayer-0.6.1-damaged\n");
    log::init(dir / "logs", "update");
    EXPECT_THROW(asking.updateServer(), ReasonedError);
    log::init(testutil::tempDir() / "log-after-tests", "test");
    std::string text;
    for (const auto& entry : fs::directory_iterator(dir / "logs")) {
        std::ifstream file(entry.path());
        text.append(std::istreambuf_iterator<char>(file), {});
    }
    EXPECT_NE(text.find("[warn]"), std::string::npos) << text;
    EXPECT_NE(text.find("updateServer: the checksum file does not list"), std::string::npos) << text;
}

// A Server in a folder only an administrator may change is updated at its own computer.
TEST_F(ServerUpdateTest, AServerThatNeedsAnAdministratorIsNotUpdatedFromAfar) {
    if (elevated()) GTEST_SKIP() << "this process may change any folder";
#if defined(_WIN32)
    wchar_t windows[MAX_PATH] = {};
    GetWindowsDirectoryW(windows, MAX_PATH);
    start(windows);
#else
    start("/Library");
#endif
    auto& asking = connect();
    publish("0.6.1");
    const auto state = asking.serverUpdate();
    EXPECT_EQ(state["administrator"], true);
    EXPECT_EQ(state["release"]["version"], "0.6.1");
    EXPECT_THROW(asking.updateServer(), std::logic_error);
    std::lock_guard lock(mutex);
    EXPECT_FALSE(installed);
}

class ServerUpdateStoppedTest : public ServerUpdateTest {
protected:
    std::jthread updating;

    void TearDown() override {
        github.release();
        if (updating.joinable()) updating.join();
        ServerUpdateTest::TearDown();
    }
    void startUpdate() {
        start(dir / "program");
        fs::create_directories(dir / "program");
        auto& asking = connect();
        publish("0.6.1");
        github.hold("/zip");
        updating = std::jthread([&asking] {
            try {
                asking.updateServer();
            } catch (const std::exception&) {
            }
        });
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        const auto asked = [&] {
            for (const auto& request : github.requests())
                if (request.starts_with("GET /zip")) return true;
            return false;
        };
        while (!asked() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(10ms);
        ASSERT_TRUE(asked());
    }
    bool installs() {
        github.release();
        std::this_thread::sleep_for(3s);
        std::lock_guard lock(mutex);
        return installed.has_value();
    }
};

TEST_F(ServerUpdateStoppedTest, StoppingTheServerDoesNotWaitForTheDownload) {
    startUpdate();
    std::jthread late([&] {
        std::this_thread::sleep_for(6s);
        github.release();
    });
    const auto start = std::chrono::steady_clock::now();
    access->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 3s);
}

TEST_F(ServerUpdateStoppedTest, TurningControlOffCancelsTheUpdate) {
    startUpdate();
    Command off;
    off.kind = CommandKind::ApplySettings;
    off.settings = local->snapshot().settings;
    off.settings->allowControl = false;
    local->submit(off);
    local->waitIdle();
    std::this_thread::sleep_for(500ms);
    EXPECT_FALSE(installs());
}

TEST_F(ServerUpdateStoppedTest, AnUpdateADeviceAskedForIsNotInstalledOnceItIsRevoked) {
    startUpdate();
    ASSERT_TRUE(access->revokeDevice(access->pairedDevices()[0]["id"].get<std::string>()));
    EXPECT_FALSE(installs());
}
