// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <wil/resource.h>
#endif

#include "Server/Network/AirPlayPairings.h"
#include "Server/Remote/Pairings.h"
#include "Server/Remote/ServerTokens.h"
#include "TestUtil.h"
#include "UnwritableFile.h"

using namespace camel::server;

namespace {
constexpr int64_t kNow = 1'800'000'000'000;
}

// TC-R02: an ownerless Server is claimed without a code; every later device gives a code a paired device was shown,
// once, within five minutes.
TEST(Pairings, TheFirstClaimsTheServerAndLaterOnesNeedACode) {
    Pairings pairings({});
    EXPECT_FALSE(pairings.owned());
    const auto first = pairings.pair("Study PC", "", kNow);
    ASSERT_FALSE(first.token.empty()) << first.error;
    EXPECT_TRUE(pairings.owned());
    pairings.requireCode(true);
    EXPECT_EQ(pairings.deviceOf(first.token)->name, "Study PC");

    EXPECT_EQ(pairings.pair("Laptop", "", kNow).error, "codeNeeded");
    EXPECT_EQ(pairings.pair("Laptop", "123456", kNow).error, "wrongCode");
    const auto code = pairings.newCode(kNow);
    EXPECT_EQ(code.size(), 6u);
    const auto second = pairings.pair("Laptop", code, kNow + 1000);
    ASSERT_FALSE(second.token.empty()) << second.error;
    EXPECT_NE(second.token, first.token);
    // A code pairs once.
    EXPECT_EQ(pairings.pair("Tablet", code, kNow + 2000).error, "wrongCode");
    // A code is good for five minutes.
    const auto late = pairings.newCode(kNow);
    EXPECT_EQ(pairings.pair("Tablet", late, kNow + Pairings::kCodeLifetimeMs + 1).error, "wrongCode");
    EXPECT_EQ(pairings.devices().size(), 2u);
}

// Five wrong codes stop pairing for five minutes, the right code included; the fifth says so, so the paired devices
// are told.
TEST(Pairings, FiveWrongCodesStopPairingForFiveMinutes) {
    Pairings pairings({});
    ASSERT_FALSE(pairings.pair("Study PC", "", kNow).token.empty());
    pairings.requireCode(true);
    const auto code = pairings.newCode(kNow);
    for (int i = 1; i < Pairings::kWrongCodes; ++i) EXPECT_FALSE(pairings.pair("Laptop", "000000", kNow).stoppedNow);
    const auto fifth = pairings.pair("Laptop", "000000", kNow);
    EXPECT_TRUE(fifth.stoppedNow);
    EXPECT_EQ(fifth.stoppedUntil, kNow + Pairings::kStoppedForMs);
    const auto refused = pairings.pair("Laptop", code, kNow + 1000);
    EXPECT_EQ(refused.error, "stopped");
    EXPECT_EQ(refused.stoppedUntil, kNow + Pairings::kStoppedForMs);
    const auto fresh = pairings.newCode(kNow + Pairings::kStoppedForMs);
    EXPECT_FALSE(pairings.pair("Laptop", fresh, kNow + Pairings::kStoppedForMs).token.empty());
}

// No two paired devices share a name: the device is asked for another, "<name> (2)" offered.
TEST(Pairings, ResetOwnerEndsTheStopAfterWrongCodes) {
    Pairings pairings({});
    ASSERT_FALSE(pairings.pair("Study PC", "", kNow).token.empty());
    pairings.requireCode(true);
    for (int i = 0; i < Pairings::kWrongCodes; ++i) pairings.pair("Laptop", "000000", kNow);
    ASSERT_EQ(pairings.pair("Laptop", "", kNow).error, "stopped");
    pairings.resetOwner();
    EXPECT_FALSE(pairings.pair("Laptop", "", kNow).token.empty());
}

TEST(Pairings, ANameAPairedDeviceHasIsAskedToChange) {
    Pairings pairings({});
    ASSERT_FALSE(pairings.pair("Study PC", "", kNow).token.empty());
    pairings.requireCode(true);
    EXPECT_EQ(pairings.pair("study pc", "", kNow).error, "codeNeeded") << "the names are told only with a code";
    const auto taken = pairings.pair("study pc", pairings.newCode(kNow), kNow);
    EXPECT_EQ(taken.error, "nameTaken");
    EXPECT_EQ(taken.suggestion, "study pc (2)");
    ASSERT_FALSE(pairings.pair("Study PC (2)", pairings.newCode(kNow), kNow).token.empty());
    EXPECT_EQ(pairings.pair("Study PC", pairings.newCode(kNow), kNow).suggestion, "Study PC (3)");
    // A name taken does not use the code up.
    const auto code = pairings.newCode(kNow);
    EXPECT_EQ(pairings.pair("Study PC", code, kNow).error, "nameTaken");
    EXPECT_FALSE(pairings.pair("Laptop", code, kNow).token.empty());
}

TEST(Pairings, RevokedTokensStopAndResetOwnerOpensTheServerToAClaim) {
    const auto file = testutil::tempDir() / ("pairings-" + std::to_string(camel::platform::processId()) + ".json");
    std::filesystem::remove(file);
    std::string first, second;
    {
        Pairings pairings(file);
        first = pairings.pair("Study PC", "", kNow).token;
        second = pairings.pair("Laptop", pairings.newCode(kNow), kNow).token;
    }
    // Kept across a restart, tokens only as their hashes.
    {
        std::ifstream in(file);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        EXPECT_EQ(text.find(first), std::string::npos);
    }
    Pairings pairings(file);
    ASSERT_TRUE(pairings.deviceOf(first));
    EXPECT_TRUE(pairings.revoke(pairings.deviceOf(second)->id));
    EXPECT_FALSE(pairings.deviceOf(second));
    EXPECT_FALSE(pairings.deviceOf("not a token"));
    EXPECT_FALSE(pairings.deviceOf(""));
    pairings.resetOwner();
    EXPECT_FALSE(pairings.owned());
    EXPECT_FALSE(pairings.deviceOf(first));
    EXPECT_FALSE(pairings.pair("Tablet", "", kNow).token.empty());

    // A file it cannot read leaves the Server owned: pairing needs a code, never a claim.
    std::ofstream(file, std::ios::trunc) << "{ damaged";
    Pairings damaged(file);
    EXPECT_TRUE(damaged.owned());
    EXPECT_TRUE(damaged.codeRequired());
    EXPECT_EQ(damaged.pair("Laptop", "", kNow).error, "codeNeeded");
    EXPECT_FALSE(damaged.pair("Laptop", damaged.newCode(kNow), kNow).token.empty());
    std::filesystem::remove(file);
}

// A Control point keeps each Server's token encrypted with DPAPI for the Windows user, by the Server's ID.
TEST(ServerTokens, AreKeptEncryptedByServer) {
    const auto file = testutil::tempDir() / ("server-tokens-" + std::to_string(camel::platform::processId()) + ".dat");
    std::filesystem::remove(file);
    {
        ServerTokens tokens(file);
        EXPECT_FALSE(tokens.token("server-1"));
        tokens.set("server-1", "a-secret-token-0123456789");
        tokens.set("server-2", "another");
    }
    {
        std::ifstream in(file, std::ios::binary);
        const std::string sealed{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        EXPECT_EQ(sealed.find("a-secret-token"), std::string::npos);
    }
    ServerTokens tokens(file);
    EXPECT_EQ(tokens.token("server-1"), "a-secret-token-0123456789");
    tokens.forget("server-1");
    EXPECT_FALSE(ServerTokens(file).token("server-1"));
    EXPECT_EQ(ServerTokens(file).token("server-2"), "another");
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "not sealed";
    EXPECT_FALSE(ServerTokens(file).token("server-2"));
    std::filesystem::remove(file);
}

#if defined(_WIN32)
namespace {

struct KeptFile {
    const char* name;
    void (*add)(const std::filesystem::path& file, const std::string& entry);
};

void addPairedDevice(const std::filesystem::path& file, const std::string& entry) {
    Pairings(file).pair(entry, "", kNow, {}, true);
}

void addServerToken(const std::filesystem::path& file, const std::string& entry) {
    ServerTokens(file).set(entry, "token");
}

void addAirPlayPassword(const std::filesystem::path& file, const std::string& entry) {
    AirPlayPairings(file).save(entry, {"password", std::nullopt});
}

std::string contentOf(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

wil::unique_hfile heldAgainstReplacing(const std::filesystem::path& file) {
    return wil::unique_hfile(
        CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
}

class FileHeldByAnother : public testing::TestWithParam<KeptFile> {
protected:
    void SetUp() override {
        std::filesystem::remove_all(folder_);
        std::filesystem::create_directories(folder_);
        GetParam().add(file_, "first");
        before_ = contentOf(file_);
        ASSERT_FALSE(before_.empty());
    }
    void TearDown() override { std::filesystem::remove_all(folder_); }

    ptrdiff_t filesLeft() const {
        return std::distance(std::filesystem::directory_iterator(folder_), std::filesystem::directory_iterator());
    }

    const std::filesystem::path folder_ = testutil::tempDir() / ("held-pairings-" + std::to_string(camel::platform::processId()));
    const std::filesystem::path file_ = folder_ / "kept";
    std::string before_;
};

} // namespace

TEST_P(FileHeldByAnother, ForAMomentIsStillReplaced) {
    auto held = heldAgainstReplacing(file_);
    ASSERT_TRUE(held);
    std::thread release([&held] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        held.reset();
    });
    EXPECT_NO_THROW(GetParam().add(file_, "second"));
    release.join();
    EXPECT_FALSE(contentOf(file_) == before_);
    EXPECT_EQ(filesLeft(), 1);
}

TEST_P(FileHeldByAnother, ForGoodIsToldAndLeftAsItWas) {
    const auto held = heldAgainstReplacing(file_);
    ASSERT_TRUE(held);
    EXPECT_THROW(GetParam().add(file_, "second"), std::runtime_error);
    EXPECT_TRUE(contentOf(file_) == before_);
    EXPECT_EQ(filesLeft(), 1);
}

INSTANTIATE_TEST_SUITE_P(Kept, FileHeldByAnother,
                         testing::Values(KeptFile{"PairedDevices", addPairedDevice}, KeptFile{"ServerTokens", addServerToken},
                                         KeptFile{"AirPlayPairings", addAirPlayPassword}),
                         [](const testing::TestParamInfo<KeptFile>& kept) { return std::string(kept.param.name); });
#endif

TEST(Pairings, TheNewestPairingOfAServerGivesItsProof) {
    Pairings pairings({});
    pairings.pair("Study PC", "", kNow, "id-b");
    const auto second = pairings.pair("Study PC (2)", "", kNow + 1, "id-b");
    ASSERT_FALSE(second.token.empty()) << second.error;
    EXPECT_EQ(pairings.proofFor("id-b"), Pairings::proofOf(second.token));
}

#if defined(_WIN32)
TEST(Pairings, DevicesThatCannotBeWrittenLeaveTheSavedOnes) {
    const auto dir = testutil::tempDir() / "pairings-unwritable";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = Pairings::fileIn(dir);
    Pairings pairings(file);
    const auto first = pairings.pair("Study PC", "", kNow);
    ASSERT_FALSE(first.token.empty()) << first.error;
    {
        const testutil::UnwritableFile full(std::filesystem::path(file).concat(L".tmp"));
        EXPECT_THROW(pairings.pair("Laptop", "", kNow + 1), std::runtime_error);
    }
    EXPECT_EQ(pairings.devices().size(), 1u);
    EXPECT_TRUE(Pairings(file).deviceOf(first.token));
}

TEST(ServerTokens, TokensThatCannotBeWrittenLeaveTheSavedOnes) {
    const auto dir = testutil::tempDir() / "tokens-unwritable";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "servers.dat";
    ServerTokens tokens(file);
    tokens.set("first", "token-1");
    {
        const testutil::UnwritableFile full(std::filesystem::path(file).concat(L".tmp"));
        EXPECT_THROW(tokens.set("second", "token-2"), std::runtime_error);
    }
    EXPECT_EQ(ServerTokens(file).token("first"), "token-1");
}
#endif

TEST(Pairings, RevokingTheLastDeviceLeavesTheServerOwned) {
    const auto file = testutil::tempDir() / "revoked-last" / "pairings.json";
    std::filesystem::remove_all(file.parent_path());
    std::filesystem::create_directories(file.parent_path());
    {
        Pairings pairings(file);
        const auto first = pairings.pair("Study PC", "", kNow);
        ASSERT_FALSE(first.token.empty()) << first.error;
        pairings.requireCode(true);
        ASSERT_TRUE(pairings.revoke(first.device));
        EXPECT_TRUE(pairings.owned());
        EXPECT_EQ(pairings.pair("Study PC", "", kNow).error, "codeNeeded");
    }
    {
        Pairings pairings(file);
        EXPECT_TRUE(pairings.owned());
        EXPECT_EQ(pairings.pair("Study PC", "", kNow).error, "codeNeeded");
        EXPECT_FALSE(pairings.pair("Study PC", pairings.newCode(kNow), kNow).token.empty());
        pairings.resetOwner();
        EXPECT_FALSE(pairings.owned());
    }
    Pairings pairings(file);
    EXPECT_FALSE(pairings.owned());
    EXPECT_FALSE(pairings.pair("Laptop", "", kNow).token.empty());
}

TEST(Pairings, NoComputerNeedsACodeUntilOneIsRequired) {
    const auto file = testutil::tempDir() / "pairing-without-code" / "pairings.json";
    std::filesystem::remove_all(file.parent_path());
    std::filesystem::create_directories(file.parent_path());
    {
        Pairings pairings(file);
        EXPECT_FALSE(pairings.codeRequired());
        EXPECT_FALSE(pairings.pair("Study PC", "", kNow).token.empty());
        EXPECT_FALSE(pairings.pair("Laptop", "", kNow).token.empty());
        EXPECT_FALSE(pairings.pair("Tablet", "000000", kNow).token.empty());
        EXPECT_EQ(pairings.pair("laptop", "", kNow).suggestion, "laptop (2)");
        pairings.requireCode(true);
        EXPECT_EQ(pairings.pair("Phone", "", kNow).error, "codeNeeded");
    }
    {
        Pairings pairings(file);
        EXPECT_TRUE(pairings.codeRequired());
        EXPECT_EQ(pairings.devices().size(), 3u);
        for (int i = 0; i < Pairings::kWrongCodes; ++i) pairings.pair("Phone", "000000", kNow);
        ASSERT_EQ(pairings.pair("Phone", "", kNow).error, "stopped");
        pairings.requireCode(false);
        EXPECT_FALSE(pairings.pair("Phone", "", kNow).token.empty());
    }
    EXPECT_FALSE(Pairings(file).codeRequired());
}

TEST(Pairings, ARequiredCodeIsAskedOfTheFirstComputerTooUntilTheOwnerIsReset) {
    Pairings pairings({});
    pairings.requireCode(true);
    EXPECT_EQ(pairings.pair("Study PC", "", kNow).error, "codeNeeded");
    EXPECT_FALSE(pairings.pair("Study PC", pairings.newCode(kNow), kNow).token.empty());
    pairings.resetOwner();
    EXPECT_TRUE(pairings.codeRequired());
    EXPECT_FALSE(pairings.pair("Laptop", "", kNow).token.empty());
    EXPECT_EQ(pairings.pair("Phone", "", kNow).error, "codeNeeded");
}

TEST(Pairings, PairingsKeptBeforeTheChoiceNeedNoCodeAndDamagedOnesDoUntilItIsTurnedOff) {
    const auto file = testutil::tempDir() / "pairings-before-choice" / "pairings.json";
    std::filesystem::remove_all(file.parent_path());
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << R"({"devices":[],"owned":true})";
    EXPECT_FALSE(Pairings(file).pair("Laptop", "", kNow).token.empty());

    std::ofstream(file, std::ios::trunc) << "{ damaged";
    Pairings damaged(file);
    EXPECT_EQ(damaged.pair("Laptop", "", kNow).error, "codeNeeded");
    damaged.requireCode(false);
    EXPECT_FALSE(damaged.codeRequired());
    EXPECT_FALSE(damaged.pair("Laptop", "", kNow).token.empty());
    EXPECT_FALSE(Pairings(file).codeRequired());
}
