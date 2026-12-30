// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Integration/ListenBrainz.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <nlohmann/json.hpp>
#include <thread>

#include "FakeHttp.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::server;
using namespace std::chrono_literals;
using nlohmann::json;

namespace {

constexpr const char* kSubmit = "/1/submit-listens";
constexpr const char* kValidate = "/1/validate-token";
constexpr const char* kValid = R"({"code":200,"message":"Token valid.","valid":true,"user_name":"listener"})";

bool eventually(const std::function<bool()>& check) {
    const auto end = std::chrono::steady_clock::now() + 15s;
    while (!check()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

Listen listen(const std::string& title, int64_t startedMs = 1'800'000'000'500) {
    return {title, "Lyon Strings", "Evening", startedMs, 200'000};
}

class ListenBrainzTest : public ::testing::Test {
protected:
    testutil::FakeHttp service;
    std::filesystem::path file =
        testutil::tempDir() / ("listenbrainz-" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));

    void SetUp() override {
        TearDown();
        service.route(kValidate, kValid);
        service.route(kSubmit, R"({"status":"ok"})");
    }
    void TearDown() override {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        std::filesystem::remove(std::filesystem::path(file).concat(".bad"), ignored);
    }
    ListenBrainzOptions options(std::chrono::milliseconds beforeRetry = 20ms, std::chrono::milliseconds between = 1ms) const {
        return {service.base(), between, beforeRetry};
    }
    std::vector<json> sent() const {
        std::vector<json> all;
        for (const auto& body : service.bodies(kSubmit)) all.push_back(json::parse(body));
        return all;
    }
    std::vector<std::string> titlesSent() const {
        std::vector<std::string> titles;
        for (const auto& request : sent())
            for (const auto& payload : request["payload"])
                titles.push_back(payload["track_metadata"]["track_name"].get<std::string>());
        return titles;
    }
};

TEST_F(ListenBrainzTest, WhatIsPlayingAndWhatWasHeardAreSentAsListenBrainzAsks) {
    ListenBrainz listenBrainz(file, options());
    listenBrainz.configure(true);
    EXPECT_EQ(listenBrainz.connect("a-token"), (ListenBrainzStatus{"listener", 0, ListenBrainzProblem::None}));
    EXPECT_NE(service.requests().front().find("Authorization: Token a-token"), std::string::npos);

    listenBrainz.started(listen("First"));
    ASSERT_TRUE(eventually([&] { return sent().size() == 1; }));
    listenBrainz.heard(listen("First"));
    ASSERT_TRUE(eventually([&] { return sent().size() == 2; }));
    EXPECT_TRUE(eventually([&] { return listenBrainz.status().waiting == 0; }));

    const auto requests = sent();
    const json track{{"artist_name", "Lyon Strings"}, {"track_name", "First"}, {"release_name", "Evening"}};
    EXPECT_EQ(requests[0]["listen_type"], "playing_now");
    EXPECT_FALSE(requests[0]["payload"][0].contains("listened_at"));
    EXPECT_EQ(requests[1]["listen_type"], "single");
    EXPECT_EQ(requests[1]["payload"][0]["listened_at"], 1'800'000'000);
    for (const auto& request : requests) {
        auto metadata = request["payload"][0]["track_metadata"];
        EXPECT_EQ(metadata["additional_info"]["duration_ms"], 200'000);
        EXPECT_EQ(metadata["additional_info"]["media_player"], "CamelPlayer");
        metadata.erase("additional_info");
        EXPECT_EQ(metadata, track);
    }
    const auto head = service.requests().back();
    EXPECT_TRUE(head.starts_with("POST ")) << head;
    EXPECT_NE(head.find("Authorization: Token a-token"), std::string::npos);
    EXPECT_NE(head.find("Content-Type: application/json"), std::string::npos);
    EXPECT_NE(head.find("CamelPlayer/"), std::string::npos);
}

TEST_F(ListenBrainzTest, ARedirectToAnotherHostDoesNotTakeTheTokenThere) {
    testutil::FakeHttp other;
    other.route(kValidate, kValid);
    service.route(kValidate, "http://localhost" + other.base().substr(other.base().rfind(':')) + kValidate, 302);
    ListenBrainz listenBrainz(file, options());
    listenBrainz.configure(true);
    listenBrainz.connect("a-token");

    ASSERT_FALSE(service.requests().empty());
    EXPECT_NE(service.requests().front().find("a-token"), std::string::npos);
    for (const auto& request : other.requests()) EXPECT_EQ(request.find("a-token"), std::string::npos) << request;
}

TEST_F(ListenBrainzTest, NothingIsSentWhileItIsOffOrNotConnected) {
    ListenBrainz listenBrainz(file, options());
    listenBrainz.heard(listen("Off"));
    listenBrainz.configure(true);
    listenBrainz.heard(listen("Not connected"));
    listenBrainz.connect("a-token");
    listenBrainz.configure(false);
    listenBrainz.started(listen("Off again"));
    listenBrainz.heard(listen("Off again"));
    listenBrainz.configure(true);
    listenBrainz.connect("");
    EXPECT_EQ(listenBrainz.status(), ListenBrainzStatus{});
    listenBrainz.heard(listen("Disconnected"));
    listenBrainz.connect("a-token");
    listenBrainz.heard(listen("On"));
    ASSERT_TRUE(eventually([&] { return !sent().empty(); }));
    EXPECT_EQ(titlesSent(), std::vector<std::string>{"On"});
}

TEST_F(ListenBrainzTest, TracksWithoutNamesOrShorterThanHalfAMinuteAreLeftOut) {
    ListenBrainz listenBrainz(file, options());
    listenBrainz.configure(true);
    listenBrainz.connect("a-token");
    auto untitled = listen(""), unnamed = listen("No artist"), brief = listen("Short"), unknown = listen("Unknown length");
    unnamed.artist.clear();
    brief.durationMs = 29'999;
    unknown.durationMs = 0;
    for (const auto& each : {untitled, unnamed, brief, unknown}) listenBrainz.heard(each);
    ASSERT_TRUE(eventually([&] { return !sent().empty(); }));
    EXPECT_EQ(titlesSent(), std::vector<std::string>{"Unknown length"});
    EXPECT_FALSE(sent()[0]["payload"][0]["track_metadata"]["additional_info"].contains("duration_ms"));
}

TEST_F(ListenBrainzTest, WhatCannotBeSentIsKeptThroughARestartAndSentTogether) {
    service.route(kSubmit, "{}", 503);
    {
        ListenBrainz listenBrainz(file, options(1h));
        listenBrainz.configure(true);
        listenBrainz.connect("a-token");
        listenBrainz.heard(listen("First", 1'800'000'000'000));
        ASSERT_TRUE(eventually([&] { return listenBrainz.status().problem == ListenBrainzProblem::Unreachable; }));
        listenBrainz.heard(listen("Second", 1'800'000'300'000));
        EXPECT_EQ(listenBrainz.status().waiting, 2);
    }
    std::ifstream in(file, std::ios::binary);
    const std::string stored{std::istreambuf_iterator<char>(in), {}};
    in.close();
    ASSERT_FALSE(stored.empty());
    EXPECT_EQ(stored.find("a-token"), std::string::npos) << "kept in the clear";

    const auto before = sent().size();
    service.route(kSubmit, "{}");
    ListenBrainz again(file, options());
    EXPECT_EQ(again.status(), (ListenBrainzStatus{"listener", 2, ListenBrainzProblem::None}));
    again.configure(true);
    ASSERT_TRUE(eventually([&] { return again.status().waiting == 0; }));
    ASSERT_EQ(sent().size(), before + 1);
    const auto last = sent().back();
    EXPECT_EQ(last["listen_type"], "import");
    ASSERT_EQ(last["payload"].size(), 2U);
    EXPECT_EQ(last["payload"][0]["listened_at"], 1'800'000'000);
    EXPECT_EQ(last["payload"][1]["listened_at"], 1'800'000'300);
}

TEST_F(ListenBrainzTest, AFailedRequestIsTriedAgainByItself) {
    service.route(kSubmit, "{}", 500);
    ListenBrainz listenBrainz(file, options());
    listenBrainz.configure(true);
    listenBrainz.connect("a-token");
    listenBrainz.heard(listen("First"));
    ASSERT_TRUE(eventually([&] { return sent().size() >= 3; }));
    EXPECT_EQ(listenBrainz.status().waiting, 1);
    service.route(kSubmit, "{}");
    EXPECT_TRUE(
        eventually([&] { return listenBrainz.status() == (ListenBrainzStatus{"listener", 0, ListenBrainzProblem::None}); }));
}

TEST_F(ListenBrainzTest, OneListenRefusedDoesNotHoldUpTheOthers) {
    service.route(kSubmit, "{}", 400);
    service.hold(kSubmit);
    ListenBrainz listenBrainz(file, options(20ms, 1s));
    listenBrainz.configure(true);
    listenBrainz.connect("a-token");
    listenBrainz.started(listen("Playing"));
    for (const char* title : {"First", "Second"}) listenBrainz.heard(listen(title));
    service.release();
    ASSERT_TRUE(eventually([&] { return listenBrainz.status().waiting == 1; }));
    service.route(kSubmit, "{}");
    EXPECT_TRUE(eventually([&] { return listenBrainz.status().waiting == 0; }));
    EXPECT_EQ(titlesSent().back(), "Second");
}

TEST_F(ListenBrainzTest, ATokenNoLongerAcceptedStopsSendingUntilANewOne) {
    service.route(kSubmit, "{}", 401);
    ListenBrainz listenBrainz(file, options());
    listenBrainz.configure(true);
    listenBrainz.connect("a-token");
    listenBrainz.heard(listen("First"));
    ASSERT_TRUE(eventually([&] { return listenBrainz.status().problem == ListenBrainzProblem::TokenRefused; }));
    listenBrainz.heard(listen("Second"));
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(sent().size(), 1U);
    EXPECT_EQ(listenBrainz.status().waiting, 2);

    service.route(kSubmit, "{}");
    EXPECT_EQ(listenBrainz.connect("another-token").problem, ListenBrainzProblem::None);
    ASSERT_TRUE(eventually([&] { return listenBrainz.status().waiting == 0; }));
    EXPECT_NE(service.requests().back().find("Authorization: Token another-token"), std::string::npos);
}

TEST_F(ListenBrainzTest, ATokenThatCannotBeUsedLeavesTheAccountAsItWas) {
    ListenBrainz listenBrainz(file, options());
    listenBrainz.connect("a-token");
    const auto asked = service.requests().size();
    EXPECT_EQ(listenBrainz.connect("two\r\nlines"), (ListenBrainzStatus{"listener", 0, ListenBrainzProblem::TokenRefused}));
    EXPECT_EQ(service.requests().size(), asked);
    service.route(kValidate, R"({"code":200,"message":"Token invalid.","valid":false})");
    EXPECT_EQ(listenBrainz.connect("wrong"), (ListenBrainzStatus{"listener", 0, ListenBrainzProblem::TokenRefused}));
    service.route(kValidate, "<html>", 200);
    EXPECT_EQ(listenBrainz.connect("another"), (ListenBrainzStatus{"listener", 0, ListenBrainzProblem::Unreachable}));
    service.route(kValidate, "{}", 502);
    EXPECT_EQ(listenBrainz.connect("another"), (ListenBrainzStatus{"listener", 0, ListenBrainzProblem::Unreachable}));
    EXPECT_EQ(listenBrainz.status(), (ListenBrainzStatus{"listener", 0, ListenBrainzProblem::None}));
}

TEST_F(ListenBrainzTest, WhatWaitsIsNeverSentToAnotherAccount) {
    service.route(kSubmit, "{}", 503);
    ListenBrainz listenBrainz(file, options(1h));
    listenBrainz.configure(true);
    listenBrainz.connect("a-token");
    listenBrainz.heard(listen("First"));
    ASSERT_TRUE(eventually([&] { return listenBrainz.status().problem == ListenBrainzProblem::Unreachable; }));
    listenBrainz.connect("");
    EXPECT_EQ(listenBrainz.connect("a-token").waiting, 1);
    service.route(kValidate, R"({"code":200,"valid":true,"user_name":"someone else"})");
    EXPECT_EQ(listenBrainz.connect("their-token"), (ListenBrainzStatus{"someone else", 0, ListenBrainzProblem::None}));
}

TEST_F(ListenBrainzTest, AFileThatCannotBeReadIsKeptAside) {
    std::ofstream(file, std::ios::binary) << "not sealed";
    {
        ListenBrainz listenBrainz(file, options());
        EXPECT_EQ(listenBrainz.status(), ListenBrainzStatus{});
        listenBrainz.connect("a-token");
    }
    std::ifstream bad(std::filesystem::path(file).concat(".bad"), std::ios::binary);
    EXPECT_EQ((std::string{std::istreambuf_iterator<char>(bad), {}}), "not sealed");
    EXPECT_EQ(ListenBrainz(file, options()).status().user, "listener");
}

TEST_F(ListenBrainzTest, ClosingDoesNotWaitForAnAnswer) {
    service.hold(kSubmit);
    const auto begun = [&] {
        ListenBrainz listenBrainz(file, options());
        listenBrainz.configure(true);
        listenBrainz.connect("a-token");
        listenBrainz.heard(listen("First"));
        EXPECT_TRUE(eventually([&] { return !sent().empty(); }));
        return std::chrono::steady_clock::now();
    }();
    EXPECT_LT(std::chrono::steady_clock::now() - begun, 5s);
    EXPECT_EQ(ListenBrainz(file, options()).status().waiting, 1);
}

} // namespace
