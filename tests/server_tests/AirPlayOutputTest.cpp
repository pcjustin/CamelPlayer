// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <numbers>
#include <thread>

#include "Common/platform/Paths.h"
#include "Common/util/Log.h"
#include "Common/util/ScopeExit.h"
#include "FakeAirPlayReceiver.h"
#include "Server/Network/AirPlayFinder.h"
#include "Server/Network/AirPlayOutput.h"
#include "Server/Network/AirPlayPairings.h"
#include "Server/Network/Rtsp.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Playback/Outputs.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::server;
using namespace std::chrono_literals;
using airplay::kFramesPerPacket;
using audio::DeviceFormat;
using audio::SampleType;
using testutil::FakeMdns;
using testutil::FakeReceiverRecord;
using testutil::FakeRtsp;
using testutil::pcmOfAlac;

namespace {

constexpr DeviceFormat kCd{44100, 2, SampleType::Int16};
constexpr uint64_t kSecond = 44100;

bool waitFor(const std::function<bool()>& check, std::chrono::milliseconds limit = 10s) {
    const auto deadline = std::chrono::steady_clock::now() + limit * testutil::kPairingSlowdown;
    while (std::chrono::steady_clock::now() < deadline) {
        if (check()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return check();
}

class CountingSource final : public audio::IRenderSource {
public:
    explicit CountingSource(uint64_t first, uint64_t second = 0) : first_(first), second_(second) {}

    size_t render(uint8_t* destination, size_t frames) noexcept override {
        boundary_ = kNoBoundary;
        if (held) return 0;
        const uint64_t at = at_.load();
        const size_t n = size_t(std::min<uint64_t>(frames, first_ + second_ - at));
        for (size_t i = 0; i < n * 4; ++i) destination[i] = byteAt(at * 4 + i);
        if (second_ && at < first_ && at + n >= first_) boundary_ = size_t(first_ - at);
        at_ += n;
        return n;
    }
    size_t boundaryInLastRender() const noexcept override { return boundary_; }
    bool renderEnded() const noexcept override { return at_.load() == first_ + second_; }
    audio::StreamTrack streamTrack() const override { return {L"first.flac", first_, 0, 1}; }
    std::optional<audio::StreamTrack> nextStreamTrack() const override {
        if (!second_) return std::nullopt;
        return audio::StreamTrack{L"second.flac", second_, 0, 2};
    }
    uint64_t rendered() const { return at_.load(); }

    std::atomic<bool> held = false;

    static uint8_t byteAt(uint64_t at) { return uint8_t(at * 7 >> 3); }

private:
    uint64_t first_, second_;
    std::atomic<uint64_t> at_ = 0;
    size_t boundary_ = kNoBoundary;
};

TrackDetails sampleDetails(const std::filesystem::path& file) {
    return {"Title", "Artist", "Album", file == L"first.flac" ? "jpeg bytes" : ""};
}

class AirPlayOutputTest : public ::testing::Test {
protected:
    airplay::Receiver receiver() const {
        airplay::Receiver r{"800A805D016B", "DMP-A6", "127.0.0.1", rtsp_.port(), "105.1", airplay::Support::Supported, others_};
        r.transient = transient_;
        r.airplay2 = airplay2_;
        r.mac = mac_;
        return r;
    }

    std::unique_ptr<audio::IOutput> output(std::function<std::optional<double>()> volume = {}) {
        AirPlayOutputOptions options;
        options.details = sampleDetails;
        options.volumeDb = std::move(volume);
        // Long enough that a computer with every processor busy answers in time (OP-R63); a receiver that stops
        // answering is still found within the tests' waits.
        options.requestTimeoutMs = 2000 * testutil::kPairingSlowdown;
        options.heartbeat = 50ms;
        options.closeSessionAfter = 300ms;
        options.closedVerdictAfter = 300ms;
        options.pairings = pairings_;
        options.commanded = [this](const std::string&, const airplay::ReceiverEvent& event) {
            std::scoped_lock lock(toldMutex_);
            told_.push_back(event);
        };
        options.askingUser = [this](const std::string& id, bool asking) {
            std::scoped_lock lock(toldMutex_);
            asked_.emplace_back(id, asking);
        };
        auto created = createAirPlayOutput(receiver(), options);
        created->setErrorHandler([this](const audio::Error& e) { error_ = int(e.code()) + 1; });
        return created;
    }

    bool packets(size_t count) {
        return waitFor([&] { return rtsp_.packetCount() >= count; });
    }

    std::vector<std::string> levels() const {
        std::vector<std::string> out;
        for (const auto& request : rtsp_.requestsOf("SET_PARAMETER"))
            if (const auto at = request.find("volume: "); at != std::string::npos)
                out.push_back(request.substr(at + 8, request.find("\r\n", at) - at - 8));
        return out;
    }

    FakeRtsp rtsp_;
    std::vector<airplay::Speaker> others_;
    bool transient_ = false;
    bool airplay2_ = false;
    bool mac_ = false;
    std::mutex toldMutex_;
    std::vector<airplay::ReceiverEvent> told_; // what the receiver asked, as the output told it
    std::vector<airplay::ReceiverEvent> told() {
        std::scoped_lock lock(toldMutex_);
        return told_;
    }
    std::vector<std::pair<std::string, bool>> asked_; // while a request waited for the receiver's user, and after
    std::vector<std::pair<std::string, bool>> asked() {
        std::scoped_lock lock(toldMutex_);
        return asked_;
    }
    std::shared_ptr<AirPlayPairings> pairings_ = std::make_shared<AirPlayPairings>();
    std::atomic<int> error_ = 0;
};

} // namespace

TEST_F(AirPlayOutputTest, TakesOnlyCdFormat) {
    auto out = output();
    EXPECT_TRUE(out->supports(kCd));
    EXPECT_FALSE(out->supports({48000, 2, SampleType::Int16}));
    EXPECT_FALSE(out->supports({44100, 2, SampleType::Int24}));
    EXPECT_FALSE(out->supports({44100, 1, SampleType::Int16}));
}

// The source outlasts the packets checked, however late a busy computer closes the output.
TEST_F(AirPlayOutputTest, FramesArriveBitForBitInOrder) {
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    out->close();

    const auto packets = rtsp_.packets();
    EXPECT_TRUE(packets.front().marker);
    for (size_t i = 0; i < packets.size(); ++i) {
        EXPECT_EQ(packets[i].sequence, uint16_t(packets.front().sequence + i));
        EXPECT_EQ(packets[i].rtpTime, uint32_t(packets.front().rtpTime + i * kFramesPerPacket));
        if (i) EXPECT_FALSE(packets[i].marker);
        const std::string pcm = pcmOfAlac(packets[i].alac);
        ASSERT_EQ(pcm.size(), 1408U);
        for (size_t b = 0; b < pcm.size(); ++b) ASSERT_EQ(uint8_t(pcm[b]), CountingSource::byteAt(i * 1408 + b)) << i << " " << b;
    }
}

TEST_F(AirPlayOutputTest, TheSessionStartsUnencryptedInOrder) {
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    const auto methods = rtsp_.methods();
    EXPECT_EQ(methods, (std::vector<std::string>{"OPTIONS", "ANNOUNCE", "SETUP", "RECORD"}));
    for (const auto& request : rtsp_.requests()) {
        EXPECT_EQ(request.find("Apple-Challenge"), std::string::npos);
        EXPECT_EQ(request.find("rsaaeskey"), std::string::npos);
        EXPECT_EQ(request.find("fpaeskey"), std::string::npos);
    }
    EXPECT_NE(rtsp_.requestsOf("SETUP").front().find("timing_port="), std::string::npos);
    EXPECT_NE(rtsp_.requestsOf("RECORD").front().find("Session: 1\r\n"), std::string::npos);
    EXPECT_NE(rtsp_.requestsOf("RECORD").front().find("RTP-Info: seq="), std::string::npos);
    out->close();
}

TEST_F(AirPlayOutputTest, RequestsCarryTheUserAgentHomePodsAccept) {
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    for (const auto& request : rtsp_.requests())
        EXPECT_NE(request.find("User-Agent: AirPlay/999.0.0 CamelPlayer\r\n"), std::string::npos) << request;
    out->close();
}

// A Mac names the sender in the notification that asks its user to accept it; the same ID on every connection lets it
// know CamelPlayer again.
TEST_F(AirPlayOutputTest, RequestsNameCamelPlayerToTheReceiver) {
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->close();
    out.reset();
    {
        airplay::RtspClient other("127.0.0.1", rtsp_.port(), 500);
        other.request("OPTIONS", "*");
    }
    const auto idOf = [](const std::string& request) {
        const std::string name = "X-Apple-Device-ID: ";
        const size_t at = request.find(name);
        return at == std::string::npos ? std::string()
                                       : request.substr(at + name.size(), request.find("\r\n", at) - at - name.size());
    };
    const auto requests = rtsp_.requests();
    ASSERT_GT(requests.size(), 4U);
    const std::string id = idOf(requests.front());
    ASSERT_EQ(id.size(), 14U) << id;
    EXPECT_TRUE(id.starts_with("0x")) << id;
    for (const auto& request : requests) {
        EXPECT_NE(request.find("X-Apple-Client-Name: CamelPlayer\r\n"), std::string::npos) << request;
        EXPECT_EQ(idOf(request), id) << request;
    }
}

// A Mac holds ANNOUNCE until its user accepts CamelPlayer, for up to 15 s.
TEST_F(AirPlayOutputTest, AReceiverThatAsksItsUserIsWaitedFor) {
    rtsp_.askUser(800ms); // past the fixture's 500 ms for a request
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    EXPECT_EQ(rtsp_.count("RECORD"), 1);
    out->close();
}

// A Mac answers 400 when its user declines CamelPlayer or does not answer.
TEST_F(AirPlayOutputTest, AReceiverWhoseUserDidNotAllowCamelPlayerSaysSo) {
    rtsp_.answer("ANNOUNCE", 400);
    CountingSource source(44100);
    auto out = output();
    try {
        out->open(kCd, &source);
        FAIL() << "opened";
    } catch (const audio::Error& e) {
        EXPECT_EQ(e.code(), audio::ErrorCode::AccessDenied);
        EXPECT_EQ(std::string_view(e.what()), airplay::kNotAllowedOnReceiver);
    }
}

TEST_F(AirPlayOutputTest, EachSpeakerOfAPairGetsTheSameStream) {
    FakeRtsp second;
    others_ = {{"127.0.0.1", second.port()}};
    CountingSource source(kSecond * 4);
    double wanted = -12;
    auto out = output([&]() -> std::optional<double> { return wanted; });
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    ASSERT_TRUE(waitFor([&] { return second.packetCount() >= 40; }));
    out->pause();
    ASSERT_TRUE(waitFor([&] { return rtsp_.count("FLUSH") == 1 && second.count("FLUSH") == 1; }));
    EXPECT_TRUE(waitFor([&] { return second.count("SET_PARAMETER") >= 1; }));
    EXPECT_EQ(rtsp_.requestsOf("SET_PARAMETER").front().find("volume: -12.000000") != std::string::npos,
              second.requestsOf("SET_PARAMETER").front().find("volume: -12.000000") != std::string::npos);
    out->close();
    EXPECT_TRUE(waitFor([&] { return rtsp_.count("TEARDOWN") == 1 && second.count("TEARDOWN") == 1; }));

    const auto first = rtsp_.packets();
    const auto other = second.packets();
    const size_t count = std::min(first.size(), other.size());
    ASSERT_GE(count, 40U);
    for (size_t i = 0; i < count; ++i) {
        EXPECT_EQ(first[i].sequence, other[i].sequence);
        EXPECT_EQ(first[i].rtpTime, other[i].rtpTime);
        EXPECT_EQ(first[i].alac, other[i].alac);
    }
    EXPECT_GE(second.controlPackets().size(), 1U);
}

TEST_F(AirPlayOutputTest, APairDoesNotOpenWhenASpeakerRefuses) {
    FakeRtsp second;
    second.answer("ANNOUNCE", 403);
    others_ = {{"127.0.0.1", second.port()}};
    CountingSource source(kSecond);
    auto out = output();
    EXPECT_THROW(out->open(kCd, &source), audio::Error);
    EXPECT_EQ(error_, 0);
}

TEST_F(AirPlayOutputTest, LosingEitherSpeakerOfAPairEndsTheStream) {
    FakeRtsp second;
    others_ = {{"127.0.0.1", second.port()}};
    CountingSource source(kSecond * 4);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return second.packetCount() >= 10; }));
    second.takeOver();
    EXPECT_TRUE(waitFor([&] { return error_ == int(audio::ErrorCode::DeviceInUse) + 1; }));
    out->close();
}

TEST_F(AirPlayOutputTest, ASyncPacketComesFirstAndEverySecond) {
    CountingSource source(kSecond * 3);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    EXPECT_TRUE(waitFor([&] { return rtsp_.controlPackets().size() >= 2; }));
    const auto syncs = rtsp_.controlPackets();
    ASSERT_EQ(syncs[0].size(), 20U);
    EXPECT_EQ(uint8_t(syncs[0][0]), 0x90);
    EXPECT_EQ(uint8_t(syncs[1][0]), 0x80);
    EXPECT_EQ(uint8_t(syncs[0][1]), 0xD4);
    const auto word = [](const std::string& p, size_t at) {
        return uint32_t(uint8_t(p[at])) << 24 | uint32_t(uint8_t(p[at + 1])) << 16 | uint32_t(uint8_t(p[at + 2])) << 8 |
               uint32_t(uint8_t(p[at + 3]));
    };
    EXPECT_EQ(word(syncs[0], 16) - word(syncs[0], 4), airplay::kSyncLatency);
    const uint32_t step = word(syncs[1], 16) - word(syncs[0], 16);
    EXPECT_NEAR(double(step), 44100.0, 8000.0);
    out->close();
}

TEST_F(AirPlayOutputTest, EverySyncPacketPutsTheStreamOnTheSameLineOfTime) {
    CountingSource source(kSecond * 8);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return rtsp_.controlPackets().size() >= 6; }));
    const auto syncs = rtsp_.controlPackets();
    const auto word = [](const std::string& p, size_t at) {
        return uint32_t(uint8_t(p[at])) << 24 | uint32_t(uint8_t(p[at + 1])) << 16 | uint32_t(uint8_t(p[at + 2])) << 8 |
               uint32_t(uint8_t(p[at + 3]));
    };
    const auto ntp = [&](const std::string& p) { return uint64_t(word(p, 8)) << 32 | word(p, 12); };
    for (size_t i = 1; i < syncs.size(); ++i) {
        const auto frames = double(word(syncs[i], 16) - word(syncs[0], 16));
        const double seconds = double(ntp(syncs[i]) - ntp(syncs[0])) / 4294967296.0;
        EXPECT_NEAR(frames, seconds * 44100.0, 1.0) << "sync " << i;
    }
    out->close();
}

TEST_F(AirPlayOutputTest, TimingIsAnsweredWhileTheSessionOpens) {
    rtsp_.timeBeforeSetup();
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    EXPECT_EQ(rtsp_.count("RECORD"), 1);
    out->close();
}

TEST_F(AirPlayOutputTest, TimingRequestsAreAnswered) {
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    std::string request("\x80\xD2\x00\x07", 4);
    request.resize(24, '\0');
    request += "ABCDEFGH";
    rtsp_.askTiming(request);
    ASSERT_TRUE(waitFor([&] { return !rtsp_.timingReplies().empty(); }));
    const auto reply = rtsp_.timingReplies().front();
    ASSERT_EQ(reply.size(), 32U);
    EXPECT_EQ(uint8_t(reply[1]), 0xD3);
    EXPECT_EQ(reply.substr(8, 8), "ABCDEFGH");
    out->close();
}

// The owner's Mac and Sony TV play only over AirPlay 2 (2026-11-18): the session's SETUP with NTP timing, its event
// channel, RECORD, the stream's SETUP and a FLUSH, then packets sealed under the stream's key.
TEST_F(AirPlayOutputTest, AnAirPlay2ReceiverGetsTheStreamSealedBitForBit) {
    airplay2_ = true;
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    out->close();

    auto methods = rtsp_.methods();
    ASSERT_GE(methods.size(), 2U);
    EXPECT_EQ(std::vector<std::string>(methods.begin(), methods.begin() + 2), (std::vector<std::string>{"POST", "POST"}))
        << "transient pairing first";
    EXPECT_GT(rtsp_.encryptedRequests(), 0);
    std::erase(methods, "POST");
    ASSERT_GE(methods.size(), 4U);
    EXPECT_EQ(std::vector<std::string>(methods.begin(), methods.begin() + 4),
              (std::vector<std::string>{"SETUP", "RECORD", "SETUP", "FLUSH"}));
    EXPECT_NE(rtsp_.requestsOf("FLUSH").front().find("RTP-Info: seq="), std::string::npos);
    EXPECT_TRUE(rtsp_.eventChannelOpened());
    const auto setups = rtsp_.setups();
    ASSERT_EQ(setups.size(), 2U);
    EXPECT_EQ(setups[0].find("timingProtocol")->text, "NTP");
    EXPECT_GT(setups[0].find("timingPort")->integer, 0);
    EXPECT_EQ(setups[0].find("name")->text, "CamelPlayer");
    const auto& stream = setups[1].find("streams")->items.at(0);
    EXPECT_EQ(stream.find("type")->integer, 96);
    EXPECT_EQ(stream.find("ct")->integer, 2);
    EXPECT_EQ(stream.find("audioFormat")->integer, 0x40000);
    EXPECT_EQ(stream.find("spf")->integer, 352);
    EXPECT_EQ(stream.find("sr")->integer, 44100);
    EXPECT_EQ(stream.find("shk")->text.size(), 32U);
    EXPECT_FALSE(stream.find("supportsDynamicStreamID")->boolean);
    EXPECT_NE(stream.find("streamConnectionID"), nullptr);

    EXPECT_EQ(rtsp_.unopenedPackets(), 0);
    const auto packets = rtsp_.packets();
    EXPECT_EQ(rtsp_.sealedPackets(), int(packets.size()));
    for (size_t i = 0; i < packets.size(); ++i) {
        const std::string pcm = pcmOfAlac(packets[i].alac);
        ASSERT_EQ(pcm.size(), 1408U) << i;
        for (size_t b = 0; b < pcm.size(); ++b) ASSERT_EQ(uint8_t(pcm[b]), CountingSource::byteAt(i * 1408 + b)) << i << " " << b;
    }
}

// A Mac with no password takes an AirPlay 1 session unpaired, but answers 400 at once to an AirPlay 2 SETUP that does not
// come over a paired connection (2026-11-18): it is paired transiently first.
TEST_F(AirPlayOutputTest, AnAirPlay2ReceiverIsPairedThoughAirPlay1NeedsNoPairing) {
    airplay2_ = true;
    rtsp_.demandPairing();
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    EXPECT_GT(rtsp_.encryptedRequests(), 0);
    EXPECT_EQ(rtsp_.setups().size(), 2U);
    out->close();
}

TEST_F(AirPlayOutputTest, ARefusedSessionIsTriedOnceMorePaired) {
    rtsp_.demandPairingForASession();
    CountingSource source(44100);
    {
        auto out = output();
        out->open(kCd, &source);
        out->start();
        EXPECT_TRUE(packets(10));
        out->close();
    }
    EXPECT_GT(rtsp_.encryptedRequests(), 0);
    EXPECT_EQ(rtsp_.count("ANNOUNCE"), 2);

    rtsp_.demandPairingForASession("1234");
    auto out = output();
    try {
        out->open(kCd, &source);
        FAIL() << "opened though the receiver does not pair";
    } catch (const audio::Error& e) {
        EXPECT_EQ(e.code(), audio::ErrorCode::AccessDenied);
    }
    EXPECT_EQ(rtsp_.count("ANNOUNCE"), 3);
}

// A Mac asks its user before it answers the session's SETUP and answers 400 to a refusal; a 400 at once is the request's.
TEST_F(AirPlayOutputTest, AnAirPlay2RefusalSaysWhetherTheReceiversUserRefused) {
    airplay2_ = true;
    rtsp_.answer("SETUP", 400);
    CountingSource source(44100);
    const auto codeOf = [&](std::string& what) {
        auto out = output();
        try {
            out->open(kCd, &source);
        } catch (const audio::Error& e) {
            what = e.what();
            return e.code();
        }
        return audio::ErrorCode::Other;
    };
    std::string what;
    EXPECT_EQ(codeOf(what), audio::ErrorCode::DriverError);
    EXPECT_NE(std::string_view(what), airplay::kNotAllowedOnReceiver);
    rtsp_.askUser(1200ms);
    EXPECT_EQ(codeOf(what), audio::ErrorCode::AccessDenied);
    EXPECT_EQ(std::string_view(what), airplay::kNotAllowedOnReceiver);
}

// A Mac set to allow AirPlay only for its current user answers OPTIONS and transient pair-setup with 403 (the owner's
// Mac, 2026-11-18): its refusal names the Mac's own setting, which another receiver's does not.
TEST_F(AirPlayOutputTest, AMacThatAllowsOnlyItsCurrentUserSaysSo) {
    airplay2_ = true;
    rtsp_.answer("OPTIONS", 403);
    rtsp_.answer("POST", 403);
    CountingSource source(44100);
    const auto refusal = [&] {
        auto out = output();
        try {
            out->open(kCd, &source);
        } catch (const audio::Error& e) {
            return std::pair(e.code(), std::string(e.what()));
        }
        return std::pair(audio::ErrorCode::Other, std::string());
    };
    mac_ = true;
    EXPECT_EQ(refusal(), std::pair(audio::ErrorCode::AccessDenied, std::string(airplay::kMacRefused)));
    transient_ = true; // as one that took a session only once paired, when its setting let CamelPlayer in
    EXPECT_EQ(refusal(), std::pair(audio::ErrorCode::AccessDenied, std::string(airplay::kMacRefused)));
    mac_ = false;
    const auto tv = refusal();
    EXPECT_EQ(tv.first, audio::ErrorCode::AccessDenied);
    EXPECT_NE(tv.second, airplay::kMacRefused);
}

// A Mac holds AirPlay 2's session SETUP, and AirPlay 1's ANNOUNCE, until its user answers: the output says it waits.
TEST_F(AirPlayOutputTest, ARequestWaitingForTheReceiversUserIsSaid) {
    const std::vector<std::pair<std::string, bool>> waited{{"800A805D016B", true}, {"800A805D016B", false}};
    rtsp_.askUser(300ms);
    CountingSource source(44100);
    {
        auto out = output();
        out->open(kCd, &source);
        EXPECT_EQ(asked(), waited) << "AirPlay 1";
        out->close();
    }
    asked_.clear();
    airplay2_ = true;
    auto out = output();
    out->open(kCd, &source);
    EXPECT_EQ(asked(), waited) << "AirPlay 2";
    out->close();
}

// The owner's TV and Mac (2026-11-18): play/pause, next and previous from the remote, a pause when turned off; each request
// is answered.
TEST_F(AirPlayOutputTest, AnAirPlay2ReceiversButtonsAreTold) {
    using airplay::ReceiverCommand;
    airplay2_ = true;
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(10));
    ASSERT_TRUE(waitFor([&] { return rtsp_.sendCommand("plps"); }));
    ASSERT_TRUE(rtsp_.sendCommand("nitm"));
    ASSERT_TRUE(rtsp_.sendCommand("pitm"));
    ASSERT_TRUE(rtsp_.sendCommand("xxxx")); // one CamelPlayer does not follow
    ASSERT_TRUE(rtsp_.sendCommand("pbpr"));
    ASSERT_TRUE(waitFor([&] { return told().size() >= 4; }));
    std::vector<ReceiverCommand> commands;
    for (const auto& event : told()) commands.push_back(event.command);
    EXPECT_EQ(commands, (std::vector<ReceiverCommand>{ReceiverCommand::TogglePause, ReceiverCommand::Next,
                                                      ReceiverCommand::Previous, ReceiverCommand::Pause}));
    EXPECT_TRUE(waitFor([&] { return rtsp_.eventAnswers() == 5; }));
    out->close();
}

// A reply the receiver sends on its event channel is not answered, and the answers to its later requests still open.
TEST_F(AirPlayOutputTest, AReplyOnTheEventChannelLeavesTheAnswersReadable) {
    airplay2_ = true;
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(10));
    ASSERT_TRUE(waitFor([&] { return rtsp_.sendCommand("plps"); }));
    ASSERT_TRUE(rtsp_.sendEventReply());
    ASSERT_TRUE(rtsp_.sendCommand("nitm"));
    EXPECT_TRUE(waitFor([&] { return rtsp_.eventAnswers() == 2; }));
    out->close();
}

// Its own volume is told, except after it asked for a pause until playing starts again: a TV turned off says it is muted.
TEST_F(AirPlayOutputTest, AnAirPlay2ReceiversVolumeIsToldExceptAfterItsPause) {
    using airplay::ReceiverCommand;
    airplay2_ = true;
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(10));
    ASSERT_TRUE(waitFor([&] { return rtsp_.sendCommand("dvlc", 0.21); }));
    ASSERT_TRUE(waitFor([&] { return told().size() == 1; }));
    EXPECT_EQ(told()[0], (airplay::ReceiverEvent{ReceiverCommand::Volume, 0.21, false}));
    ASSERT_TRUE(rtsp_.sendCommand("pbal"));
    ASSERT_TRUE(rtsp_.sendCommand("dvlc", 0.04, true));
    ASSERT_TRUE(waitFor([&] { return rtsp_.eventAnswers() == 3; }));
    std::this_thread::sleep_for(100ms);
    ASSERT_EQ(told().size(), 2U);
    EXPECT_EQ(told()[1].command, ReceiverCommand::Pause);
    out->pause();
    out->start();
    ASSERT_TRUE(rtsp_.sendCommand("dvlc", 0.3, true));
    ASSERT_TRUE(waitFor([&] { return told().size() == 3; }));
    EXPECT_EQ(told()[2], (airplay::ReceiverEvent{ReceiverCommand::Volume, 0.3, true}));
    out->close();
}

TEST_F(AirPlayOutputTest, AnAirPlay2SessionBeatsWithFeedbackAndEndsWithAnEmptyPlist) {
    airplay2_ = true;
    CountingSource source(44100);
    const auto beats = [&] {
        return std::ranges::count_if(rtsp_.requestsOf("POST"),
                                     [](const std::string& r) { return r.starts_with("POST /feedback "); });
    };
    {
        auto out = output();
        out->open(kCd, &source);
        out->start();
        ASSERT_TRUE(waitFor([&] { return beats() >= 1; }));
        out->close();
    }
    EXPECT_EQ(rtsp_.count("OPTIONS"), 0);
    const auto teardowns = rtsp_.requestsOf("TEARDOWN");
    ASSERT_EQ(teardowns.size(), 1U);
    EXPECT_NE(teardowns.front().find("Content-Type: application/x-apple-binary-plist\r\n"), std::string::npos);
}

TEST_F(AirPlayOutputTest, AResendToAnAirPlay2ReceiverIsSealedAsTheStreamIs) {
    airplay2_ = true;
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(10));
    const auto wanted = rtsp_.packets()[5];
    rtsp_.askResend(wanted.sequence, 1);
    std::string found;
    ASSERT_TRUE(waitFor([&] {
        for (const auto& packet : rtsp_.controlPackets())
            if (uint8_t(packet[1]) == 0xD6) found = packet;
        return !found.empty();
    }));
    EXPECT_EQ(rtsp_.openSealed(found.substr(4)), wanted.alac);
    out->close();
}

TEST_F(AirPlayOutputTest, AMissedPacketIsSentAgainFromHistory) {
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(10));
    const auto wanted = rtsp_.packets()[5];
    rtsp_.askResend(wanted.sequence, 1);
    std::string found;
    ASSERT_TRUE(waitFor([&] {
        for (const auto& packet : rtsp_.controlPackets())
            if (uint8_t(packet[1]) == 0xD6) found = packet;
        return !found.empty();
    }));
    EXPECT_EQ(uint16_t(uint8_t(found[2]) << 8 | uint8_t(found[3])), wanted.sequence);
    EXPECT_EQ(found.substr(16), wanted.alac);
    out->close();
}

TEST_F(AirPlayOutputTest, AStreamThatFallsBehindAndAPacketSentAgainAreToldInTheLog) {
    const auto directory = testutil::tempDir() / "airplay-late-log";
    std::filesystem::remove_all(directory);
    log::init(directory, "late");
    const ScopeExit restoreLog([] { log::init(testutil::tempDir() / "log-after-tests", "test"); });
    CountingSource source(kSecond * 60);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    source.held = true;
    std::this_thread::sleep_for(1600ms);
    source.held = false;
    const size_t before = rtsp_.packetCount();
    ASSERT_TRUE(packets(before + 40));
    rtsp_.askResend(rtsp_.packets()[before + 5].sequence, 1);
    ASSERT_TRUE(waitFor([&] {
        return std::ranges::any_of(rtsp_.controlPackets(), [](const std::string& packet) { return uint8_t(packet[1]) == 0xD6; });
    }));
    out->close();
    size_t wentOn = 0, summaries = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        std::ifstream lines(entry.path());
        for (std::string line; std::getline(lines, line);) {
            if (line.find("behind its time and goes on from now") != std::string::npos) ++wentOn;
            if (line.find("went on from now 1 time(s), 1 packet(s) sent again") != std::string::npos) ++summaries;
        }
    }
    EXPECT_EQ(wentOn, 1U);
    EXPECT_EQ(summaries, 1U);
}

#if defined(_WIN32)
TEST_F(AirPlayOutputTest, AResendIsSentOnlyToAReceiverOfTheSession) {
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(10));
    EXPECT_EQ(rtsp_.askResendFrom("127.0.0.2", rtsp_.packets()[5].sequence, 1, 300ms), 0U);
    out->close();
}
#endif

// A request for all the history there is, again and again, does not hold the stream up. Twenty such requests send about
// 6,000 packets again; the next hundred packets of the stream take no longer than the hundred before, give or take what
// a busy machine's scheduling adds now and then (one gap of 50-180 ms).
TEST_F(AirPlayOutputTest, ResendRequestsForEverythingDoNotDelayTheStream) {
    CountingSource source(30 * kSecond);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(300));
    const size_t before = rtsp_.packetCount();
    // From the oldest packet the history still holds, so that each request names all of it.
    const uint16_t oldest = rtsp_.packets()[before - 300].sequence;
    const auto asked = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) rtsp_.askResend(oldest, 0xFFFF);
    ASSERT_TRUE(packets(before + 100));
    const auto arrived = rtsp_.packets();
    const auto calm = arrived[before - 1].arrived - arrived[before - 101].arrived;
    const auto asking = arrived[before + 99].arrived - asked;
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(asking - calm).count(), 300);
    out->close();
}

TEST_F(AirPlayOutputTest, HeldFramesAreWhatTheReceiverHasNotPlayedYet) {
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(50));
    EXPECT_GT(out->status().heldFrames, 10000U);
    EXPECT_EQ(out->status().mode, "AirPlay · DMP-A6");
    out->close();
}

TEST_F(AirPlayOutputTest, WhatWasRenderedDrainsAfterTheLatency) {
    CountingSource source(4410);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return source.renderEnded(); }));
    EXPECT_GT(out->status().heldFrames, 0U);
    EXPECT_TRUE(waitFor([&] { return out->status().heldFrames == 0; }, 4s));
    out->close();
}

TEST_F(AirPlayOutputTest, TheLastPartOfATrackIsPaddedWithSilence) {
    CountingSource source(kFramesPerPacket + 100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(2));
    const auto pcm = pcmOfAlac(rtsp_.packets()[1].alac);
    ASSERT_EQ(pcm.size(), 1408U);
    for (size_t b = 0; b < 400; ++b) EXPECT_EQ(uint8_t(pcm[b]), CountingSource::byteAt(1408 + b));
    for (size_t b = 400; b < pcm.size(); ++b) EXPECT_EQ(pcm[b], '\0');
    out->close();
}

TEST_F(AirPlayOutputTest, APauseFlushesAndAResumeSendsWhatWasNotHeard) {
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    const auto held = out->status().heldFrames;
    EXPECT_GT(held, 0U);
    out->pause();
    ASSERT_EQ(rtsp_.count("FLUSH"), 1);
    const size_t sent = rtsp_.packetCount();
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(rtsp_.packetCount(), sent);

    out->start();
    ASSERT_TRUE(packets(sent + 1));
    const auto packets = rtsp_.packets();
    EXPECT_TRUE(packets[sent].marker);
    EXPECT_EQ(packets[sent].sequence, uint16_t(packets[sent - 1].sequence + 1));
    EXPECT_EQ(packets[sent].rtpTime, uint32_t(packets[sent - 1].rtpTime + kFramesPerPacket));
    const auto pcm = pcmOfAlac(packets[sent].alac);
    ASSERT_EQ(pcm.size(), 1408U);
    EXPECT_EQ(uint8_t(pcm[10]), CountingSource::byteAt(10)) << "nothing was heard yet, so it starts again from the start";
    EXPECT_EQ(rtsp_.count("SETUP"), 1);
    out->close();
}

TEST_F(AirPlayOutputTest, ASeekGoesOnInTheSameSession) {
    CountingSource first(kSecond * 10);
    CountingSource second(kSecond * 10);
    auto out = output();
    out->open(kCd, &first);
    out->start();
    ASSERT_TRUE(packets(10));
    out->close();
    EXPECT_EQ(rtsp_.count("FLUSH"), 1);
    const size_t sent = rtsp_.packetCount();
    out->open(kCd, &second);
    out->start();
    ASSERT_TRUE(packets(sent + 1));
    EXPECT_EQ(rtsp_.count("SETUP"), 1);
    EXPECT_TRUE(rtsp_.packets()[sent].marker);
    out->close();
}

TEST_F(AirPlayOutputTest, TheSessionClosesWhenNothingFollows) {
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(5));
    out->close();
    EXPECT_TRUE(waitFor([&] { return rtsp_.count("TEARDOWN") == 1; }));

    CountingSource again(44100);
    out->open(kCd, &again);
    EXPECT_EQ(rtsp_.count("SETUP"), 2);
    out->close();
}

TEST_F(AirPlayOutputTest, TheReceiversVolumeIsSentAtTheStartAndWhenItChanges) {
    std::atomic<double> db = -20.1;
    CountingSource source(44100);
    auto out = output([&]() -> std::optional<double> { return db.load(); });
    out->open(kCd, &source);
    const auto hasVolume = [&](const char* text) {
        return waitFor([&] {
            return std::ranges::any_of(rtsp_.requestsOf("SET_PARAMETER"),
                                       [&](const std::string& r) { return r.find(text) != std::string::npos; });
        });
    };
    EXPECT_TRUE(hasVolume("volume: -20.100000\r\n"));
    db = airplay::kMutedDb;
    EXPECT_TRUE(hasVolume("volume: -144.000000\r\n"));
    out->close();
}

TEST_F(AirPlayOutputTest, TheLevelIsSentAgainForAMomentAfterItIsSet) {
    std::atomic<double> db = -20.1;
    CountingSource source(44100);
    auto out = output([&]() -> std::optional<double> { return db.load(); });
    out->open(kCd, &source);
    const auto keepsOn = [&](const std::string& level) {
        if (!waitFor([&] { return std::ranges::count(levels(), level) >= 1; })) return false;
        std::this_thread::sleep_for(1s);
        const auto then = std::ranges::count(levels(), level);
        return waitFor([&] { return std::ranges::count(levels(), level) > then; }, 400ms);
    };
    EXPECT_TRUE(keepsOn("-20.100000"));
    db = -15.0;
    EXPECT_TRUE(keepsOn("-15.000000"));
    std::this_thread::sleep_for(1500ms);
    const auto settled = levels().size();
    std::this_thread::sleep_for(500ms);
    EXPECT_EQ(levels().size(), settled);
    out->close();
}

TEST_F(AirPlayOutputTest, AMuteIsSentAgainAfterAFaintLevelAtEachStart) {
    CountingSource source(44100);
    auto out = output([]() -> std::optional<double> { return airplay::kMutedDb; });
    for (int start = 0; start < 2; ++start) {
        out->open(kCd, &source);
        out->start();
        ASSERT_TRUE(waitFor([&] { return levels().size() > 1 && levels().back() == "-29.000000"; }));
        ASSERT_TRUE(waitFor([&] { return levels().back() == "-144.000000"; }));
        const auto settled = levels().size();
        std::this_thread::sleep_for(1s);
        EXPECT_EQ(levels().size(), settled);
        out->close();
    }
}

TEST_F(AirPlayOutputTest, AMuteWhilePlayingIsSentAtOnceWithNoFaintLevel) {
    std::atomic<double> db = -20.1;
    CountingSource source(kSecond * 20);
    auto out = output([&]() -> std::optional<double> { return db.load(); });
    out->open(kCd, &source);
    out->start();
    std::this_thread::sleep_for(1500ms);
    db = airplay::kMutedDb;
    ASSERT_TRUE(waitFor([&] { return levels().back() == "-144.000000"; }));
    std::this_thread::sleep_for(1s);
    EXPECT_EQ(std::ranges::count(levels(), "-29.000000"), 0);
    EXPECT_EQ(levels().back(), "-144.000000");
    out->close();
}

TEST_F(AirPlayOutputTest, AFixedVolumeSendsNoLevel) {
    CountingSource source(44100);
    auto out = output([]() -> std::optional<double> { return std::nullopt; });
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(10));
    for (const auto& request : rtsp_.requestsOf("SET_PARAMETER")) EXPECT_EQ(request.find("volume"), std::string::npos);
    out->close();
}

TEST_F(AirPlayOutputTest, EachTrackSendsItsTagsCoverAndProgressAtItsOwnRtpTime) {
    CountingSource source(8000, 44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    const auto tags = [&] {
        std::vector<std::string> found;
        for (const auto& request : rtsp_.requestsOf("SET_PARAMETER"))
            if (request.find("application/x-dmap-tagged") != std::string::npos) found.push_back(request);
        return found;
    };
    ASSERT_TRUE(waitFor([&] { return tags().size() == 2; }));
    EXPECT_TRUE(waitFor([&] { return rtsp_.packetCount() > 30; }));
    const auto first = rtsp_.packets().front().rtpTime;
    const auto sent = tags();
    EXPECT_NE(sent[0].find("Title"), std::string::npos);
    EXPECT_NE(sent[0].find("RTP-Info: rtptime=" + std::to_string(first) + "\r\n"), std::string::npos);
    EXPECT_NE(sent[1].find("RTP-Info: rtptime=" + std::to_string(first + 8000) + "\r\n"), std::string::npos);
    const auto all = rtsp_.requestsOf("SET_PARAMETER");
    EXPECT_EQ(std::ranges::count_if(all, [](const std::string& r) { return r.find("image/jpeg") != std::string::npos; }), 1);
    EXPECT_TRUE(std::ranges::any_of(all, [&](const std::string& r) {
        return r.find("progress: " + std::to_string(first) + "/" + std::to_string(first) + "/" + std::to_string(first + 8000)) !=
               std::string::npos;
    }));
    out->close();
}

TEST_F(AirPlayOutputTest, FramesRunStraightAcrossATrackChange) {
    CountingSource source(8000, 44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    const auto packets = rtsp_.packets();
    for (size_t i = 0; i < 40; ++i) {
        const std::string pcm = pcmOfAlac(packets[i].alac);
        ASSERT_EQ(pcm.size(), 1408U);
        for (size_t b = 0; b < pcm.size(); ++b) ASSERT_EQ(uint8_t(pcm[b]), CountingSource::byteAt(i * 1408 + b));
    }
    out->close();
}

TEST_F(AirPlayOutputTest, AnotherSenderTakingTheReceiverIsInUse) {
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(5));
    rtsp_.takeOver();
    EXPECT_TRUE(waitFor([&] { return error_ == int(audio::ErrorCode::DeviceInUse) + 1; }));
    out->close();
}

TEST_F(AirPlayOutputTest, AReceiverThatStopsAnsweringIsNotConnected) {
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(5));
    rtsp_.stopAnswering();
    EXPECT_TRUE(waitFor([&] { return error_ == int(audio::ErrorCode::DeviceLost) + 1; }));
    out->close();
}

TEST_F(AirPlayOutputTest, ARefusalIsTheReceiverRefusingThisComputer) {
    rtsp_.answer("ANNOUNCE", 403);
    CountingSource source(44100);
    auto out = output();
    try {
        out->open(kCd, &source);
        FAIL() << "opened";
    } catch (const audio::Error& e) {
        EXPECT_EQ(e.code(), audio::ErrorCode::AccessDenied);
    }
}

// A receiver that takes a session only once paired: the session runs encrypted and the stream is the same as ever.
TEST_F(AirPlayOutputTest, AReceiverThatNeedsPairingIsPairedAndPlayedBitForBit) {
    rtsp_.demandPairing();
    transient_ = true;
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    out->close();

    const auto methods = rtsp_.methods();
    ASSERT_GE(methods.size(), 6U);
    EXPECT_EQ(std::vector(methods.begin(), methods.begin() + 6),
              (std::vector<std::string>{"POST", "POST", "OPTIONS", "ANNOUNCE", "SETUP", "RECORD"}));
    EXPECT_EQ(rtsp_.encryptedRequests(), int(methods.size()) - 2);
    const auto packets = rtsp_.packets();
    for (size_t i = 0; i < packets.size(); ++i) {
        const std::string pcm = pcmOfAlac(packets[i].alac);
        ASSERT_EQ(pcm.size(), 1408U);
        for (size_t b = 0; b < pcm.size(); ++b) ASSERT_EQ(uint8_t(pcm[b]), CountingSource::byteAt(i * 1408 + b)) << i << " " << b;
    }
}

// One paired with a code before opens each session with pair-verify alone.
TEST_F(AirPlayOutputTest, AReceiverPairedWithACodePlaysAfterPairVerifyBitForBit) {
    rtsp_.demandPairing("4821");
    rtsp_.pairOnlyWithKeys();
    {
        airplay::RtspClient client("127.0.0.1", rtsp_.port(), 1000 * testutil::kPairingSlowdown);
        airplay::PairedReceiver keys;
        ASSERT_EQ(client.pairSetup("4821", pairings_->identity(), keys), airplay::PairOutcome::Paired);
        pairings_->save("800A805D016B", {{}, keys});
    }
    CountingSource source(44100);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(packets(40));
    out->close();
    const auto methods = rtsp_.methods();
    ASSERT_GE(methods.size(), 8U); // pair-setup took M1, M3 and M5
    EXPECT_EQ(std::vector(methods.begin() + 3, methods.begin() + 8),
              (std::vector<std::string>{"POST", "POST", "OPTIONS", "ANNOUNCE", "SETUP"}));
    EXPECT_TRUE(rtsp_.requests()[3].starts_with("POST /pair-verify "));
    const auto packets = rtsp_.packets();
    for (size_t i = 0; i < packets.size(); ++i) {
        const std::string pcm = pcmOfAlac(packets[i].alac);
        ASSERT_EQ(pcm.size(), 1408U);
        for (size_t b = 0; b < pcm.size(); ++b) ASSERT_EQ(uint8_t(pcm[b]), CountingSource::byteAt(i * 1408 + b)) << i << " " << b;
    }
}

TEST_F(AirPlayOutputTest, AReceiverThatDoesNotPairRefusesThisComputer) {
    rtsp_.demandPairing("1234");
    transient_ = true;
    CountingSource source(44100);
    auto out = output();
    try {
        out->open(kCd, &source);
        FAIL() << "opened";
    } catch (const audio::Error& e) {
        EXPECT_EQ(e.code(), audio::ErrorCode::AccessDenied);
    }
    EXPECT_EQ(rtsp_.count("ANNOUNCE"), 0);
}

TEST_F(AirPlayOutputTest, ABusyReceiverIsInUse) {
    rtsp_.answer("SETUP", 453);
    CountingSource source(44100);
    auto out = output();
    try {
        out->open(kCd, &source);
        FAIL() << "opened";
    } catch (const audio::Error& e) {
        EXPECT_EQ(e.code(), audio::ErrorCode::DeviceInUse);
    }
}

TEST(AirPlayPacketTest, TheSlidersLevelsBecomeTheReceiversScale) {
    EXPECT_DOUBLE_EQ(airplay::volumeDb(100, false), 0.0);
    EXPECT_DOUBLE_EQ(airplay::volumeDb(50, false), -15.0);
    EXPECT_NEAR(airplay::volumeDb(33, false), -20.1, 1e-9);
    EXPECT_DOUBLE_EQ(airplay::volumeDb(0, false), airplay::kMutedDb);
    EXPECT_DOUBLE_EQ(airplay::volumeDb(50, true), airplay::kMutedDb);
}

namespace {

// Plays through the whole Server to a fake on the network, found the way a real receiver is.
class AirPlayStreamingTest : public ::testing::Test {
protected:
    std::unique_ptr<LocalServer> serverFor(Settings settings = {}, std::chrono::milliseconds searchInterval = 100ms) {
        FakeReceiverRecord record;
        record.deviceId = "800A805D016B";
        record.name = "DMP-A6";
        record.host = "dmp";
        record.port = rtsp_.port();
        if (!raopTxt_.empty()) record.raopTxt = raopTxt_;
        mdns_.add(record);
        settings.autoplay = false;
        auto server = std::make_unique<LocalServer>(settings);
        AirPlayFinderOptions options;
        options.queryHost = "127.0.0.1";
        options.queryPort = mdns_.port();
        options.groupPort = 0; // the fakes only, none of the network's receivers
        options.searchInterval = searchInterval;
        options.retryInterval = 50ms;
        server->setAirPlayFinderOptions(options);
        EXPECT_TRUE(waitFor([&] {
            Command again;
            again.kind = CommandKind::RefreshDevices;
            server->submit(std::move(again));
            server->waitIdle();
            return !server->snapshot().devices.airplay.empty();
        }));
        auto chosen = nativeSettings(server->snapshot().settings);
        selectOutput(chosen, Backend::AirPlay, "800A805D016B", server->snapshot().devices);
        Command apply;
        apply.kind = CommandKind::ApplySettings;
        apply.settings = settingsDto(chosen);
        server->submit(std::move(apply));
        server->waitIdle();
        return server;
    }

    static Command queue(const std::vector<std::filesystem::path>& files) {
        Command replace;
        replace.kind = CommandKind::QueueReplace;
        for (const auto& file : files) replace.sources.emplace_back(utf8Of(file));
        return replace;
    }

    std::string receivedPcm(size_t skipPackets = 0) const {
        std::string pcm;
        const auto packets = rtsp_.packets();
        for (size_t i = skipPackets; i < packets.size(); ++i) pcm += pcmOfAlac(packets[i].alac);
        return pcm;
    }

    std::vector<std::string> raopTxt_; // the record's, when the test gives one
    FakeRtsp rtsp_;
    FakeMdns mdns_;
};

} // namespace

// Refused by its access setting, a receiver says how to let this computer in, and the Play the message asks for then plays
// once the user has, without its turning on again in Settings or waiting for the next search.
TEST_F(AirPlayStreamingTest, AReceiverLetInAgainPlaysAtThePlayItsRefusalAsksFor) {
    const auto file = testutil::generatedFile({"airplay-let-in", 44100, 16, 2, 6.0});
    auto server = serverFor({}, std::chrono::minutes(10));
    mdns_.announce("800A805D016B", {"deviceid=80:0A:80:5D:01:6B", "acl=1"});
    Command refresh;
    refresh.kind = CommandKind::RefreshDevices;
    ASSERT_TRUE(waitFor([&] {
        server->submit(refresh);
        server->waitIdle();
        const auto found = server->snapshot().devices.airplay;
        return !found.empty() && found.front().unsupported == "home"; // its access setting keeps it from this computer
    }));
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return server->snapshot().playback.error.has_value(); }));
    EXPECT_EQ(server->snapshot().playback.error, audio::ErrorCode::AccessDenied);
    EXPECT_EQ(rtsp_.packetCount(), 0U);
    mdns_.announce("800A805D016B", {"deviceid=80:0A:80:5D:01:6B", "acl=0"});
    Command play;
    play.kind = CommandKind::Play;
    server->submit(play);
    EXPECT_TRUE(waitFor([&] { return rtsp_.packetCount() > 20; }, 8s)) << server->snapshot().playback.errorDetail;
    server->shutdown();
}

// The owner's Mac set to allow AirPlay only for its current user refuses OPTIONS and transient pair-setup, so the finder
// takes it for refused before the Play connects: the Play's refusal names the Mac's own setting (2026-11-18).
TEST_F(AirPlayStreamingTest, PlayToAMacThatRefusesThisComputerNamesItsSetting) {
    raopTxt_ = {"am=Mac14,2", "cn=0,1", "et=0,3,5", "vs=1005.13.5"};
    rtsp_.answer("OPTIONS", 403);
    rtsp_.answer("POST", 403);
    const auto file = testutil::generatedFile({"airplay-mac-refuses", 44100, 16, 2, 2.0});
    auto server = serverFor({}, 100ms * testutil::kPairingSlowdown); // listed still while the finder pairs
    ASSERT_TRUE(waitFor([&] { return rtsp_.count("POST") > 0; })) << "the finder's transient pairing";
    // Its verdict, which the Server then follows.
    ASSERT_TRUE(waitFor([&] {
        Command refresh;
        refresh.kind = CommandKind::RefreshDevices;
        server->submit(refresh);
        server->waitIdle();
        const auto found = server->snapshot().devices.airplay;
        return !found.empty() && found.front().unsupported == "refused";
    })) << "the receiver in use says that it refuses this computer";
    const int pairings = rtsp_.count("POST");
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return server->snapshot().playback.error.has_value(); }, 20s));
    EXPECT_EQ(server->snapshot().playback.error, audio::ErrorCode::AccessDenied);
    EXPECT_EQ(server->snapshot().playback.errorDetail, airplay::kMacRefused);
    EXPECT_GT(rtsp_.count("POST"), pairings) << "asked again at the Play";
    EXPECT_EQ(rtsp_.count("SETUP"), 0);
    server->shutdown();
}

// A receiver just chosen is asked for a session by the finder while the Play that follows opens one. The DMP-A6 closed the
// Play's connection as it served the check, and the Play failed with "not connected" (2026-11-17 and -18).
TEST_F(AirPlayStreamingTest, PlayRightAfterChoosingAReceiverPlays) {
    rtsp_.dropOtherConnections();
    rtsp_.askUser(500ms); // the check holds the receiver while the Play's connection arrives
    const auto file = testutil::generatedFile({"airplay-right-after", 44100, 16, 2, 0.5});
    auto server = serverFor();
    ASSERT_TRUE(waitFor([&] { return rtsp_.count("ANNOUNCE") == 1; })) << "the check of the receiver just chosen";
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() > 10 || server->snapshot().playback.error.has_value(); }, 20s));
    EXPECT_FALSE(server->snapshot().playback.error.has_value()) << server->snapshot().playback.errorDetail;
    EXPECT_GT(rtsp_.packetCount(), 10U);
    server->shutdown();
}

// While a Mac waits for its user to allow CamelPlayer, the snapshot names it, so that the Control point can say where to
// accept; once it plays, it does not.
TEST_F(AirPlayStreamingTest, TheSnapshotNamesAReceiverWhileItWaitsForItsUser) {
    raopTxt_ = {"am=Mac14,2", "cn=0,1", "et=0,3,5", "vs=1005.13.5"};
    rtsp_.askUser(2500ms);
    const auto file = testutil::generatedFile({"airplay-asking", 44100, 16, 2, 4.0});
    auto server = serverFor();
    server->submit(queue({file}));
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.receiverAsking == "DMP-A6"; }));
    EXPECT_TRUE(waitFor([&] { return rtsp_.packetCount() > 10 && server->snapshot().playback.receiverAsking.empty(); }))
        << server->snapshot().playback.errorDetail;
    server->shutdown();
}

// A Mac or TV, over AirPlay 2: its remote's pause and being turned off act as CamelPlayer's own pause, and its volume
// becomes the level CamelPlayer shows for it.
TEST_F(AirPlayStreamingTest, AnAirPlay2ReceiversPauseAndVolumeAreFollowed) {
    raopTxt_ = {"am=Mac14,2", "cn=0,1", "et=0,3,5", "vs=1005.13.5"};
    const auto file = testutil::generatedFile({"airplay2-commands", 44100, 16, 2, 10.0});
    auto server = serverFor();
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() > 20; })) << server->snapshot().playback.errorDetail;
    EXPECT_GT(rtsp_.sealedPackets(), 0);
    ASSERT_TRUE(waitFor([&] { return rtsp_.sendCommand("dvlc", 0.37); }));
    EXPECT_TRUE(waitFor([&] {
        const auto receivers = server->snapshot().playback.receivers;
        return !receivers.empty() && receivers.front().level == 37;
    }));
    ASSERT_TRUE(rtsp_.sendCommand("pbpr"));
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.state == PlaybackState::Paused; }));
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, ATrackReachesTheReceiverBitForBit) {
    const auto file = testutil::generatedFile({"airplay-bitperfect", 44100, 16, 2, 0.5});
    const auto reference = audio::testaudio::referenceDecode(file);
    auto server = serverFor();
    server->submit(queue({file}));
    const size_t bytes = reference.samples.size() * 2;
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() * 1408 >= bytes; })) << server->snapshot().playback.errorDetail;
    const std::string pcm = receivedPcm();
    ASSERT_GE(pcm.size(), bytes);
    for (size_t i = 0; i < reference.samples.size(); ++i)
        ASSERT_EQ(int32_t(*reinterpret_cast<const int16_t*>(pcm.data() + i * 2)), reference.samples[i]) << i;
    EXPECT_TRUE(server->snapshot().playback.bitPerfect());
    EXPECT_EQ(server->snapshot().playback.activeBackend, Backend::AirPlay);
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, MatchingTracksRunTogetherWithoutAGap) {
    const auto first = testutil::generatedFile({"airplay-gapless-a", 44100, 16, 2, 0.6});
    const auto second = testutil::generatedFile({"airplay-gapless-b", 44100, 16, 2, 0.4});
    auto expected = audio::testaudio::referenceDecode(first).samples;
    const auto rest = audio::testaudio::referenceDecode(second).samples;
    expected.insert(expected.end(), rest.begin(), rest.end());
    auto server = serverFor();
    server->submit(queue({first, second}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() * 1408 >= expected.size() * 2; }))
        << server->snapshot().playback.errorDetail;
    EXPECT_EQ(rtsp_.count("FLUSH"), 0);
    const std::string pcm = receivedPcm();
    for (size_t i = 0; i < expected.size(); ++i)
        ASSERT_EQ(int32_t(*reinterpret_cast<const int16_t*>(pcm.data() + i * 2)), expected[i]) << i;
    EXPECT_TRUE(waitFor([&] { return server->snapshot().queueEntryId == server->snapshot().queue.entries.back().id; }));
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, ThePositionShowsWhatIsHeardNotWhatWasSent) {
    const auto file = testutil::generatedFile({"airplay-position", 44100, 16, 2, 6.0});
    auto server = serverFor();
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() > 100; })) << server->snapshot().playback.errorDetail;
    EXPECT_LT(server->snapshot().playback.position, 4410U);
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.position > 22050; }, 5s));
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, ASeekFlushesAndSendsTheNewPosition) {
    const auto file = testutil::generatedFile({"airplay-seek", 44100, 16, 2, 3.0});
    const auto reference = audio::testaudio::referenceDecode(file);
    auto server = serverFor();
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() > 20; })) << server->snapshot().playback.errorDetail;
    const size_t before = rtsp_.packetCount() + 200;
    Command seek;
    seek.kind = CommandKind::Seek;
    seek.frame = 88200;
    server->submit(std::move(seek));
    ASSERT_TRUE(waitFor([&] { return rtsp_.count("FLUSH") == 1; }));
    ASSERT_TRUE(waitFor([&] {
        const auto packets = rtsp_.packets();
        return std::ranges::count_if(packets, &testutil::FakeRtp::marker) == 2 && packets.size() > before / 4;
    }));
    const auto packets = rtsp_.packets();
    const auto restart = std::find_if(packets.begin() + 1, packets.end(), [](const auto& p) { return p.marker; });
    ASSERT_NE(restart, packets.end());
    const std::string pcm = pcmOfAlac(restart->alac);
    ASSERT_EQ(pcm.size(), 1408U);
    for (size_t i = 0; i < 704; ++i)
        ASSERT_EQ(int32_t(*reinterpret_cast<const int16_t*>(pcm.data() + i * 2)), reference.samples[size_t{88200} * 2 + i]) << i;
    EXPECT_EQ(rtsp_.count("SETUP"), 1);
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, TheSlidersLevelIsKeptForEachReceiverAndSent) {
    const auto file = testutil::generatedFile({"airplay-volume", 44100, 16, 2, 2.0});
    auto server = serverFor();
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.playerVolume == 33U; }));
    server->submit(queue({file}));
    const auto sent = [&](const char* text) {
        return waitFor([&] {
            return std::ranges::any_of(rtsp_.requestsOf("SET_PARAMETER"),
                                       [&](const std::string& r) { return r.find(text) != std::string::npos; });
        });
    };
    EXPECT_TRUE(sent("volume: -20.100000"));
    Command level;
    level.kind = CommandKind::SetPlayerVolume;
    level.playerVolume = 50;
    server->submit(std::move(level));
    EXPECT_TRUE(sent("volume: -15.000000"));
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.playerVolume == 50U; }));
    Command mute;
    mute.kind = CommandKind::SetPlayerMute;
    mute.playerMute = true;
    server->submit(std::move(mute));
    EXPECT_TRUE(sent("volume: -144.000000"));
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.playerMuted; }));
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, ACrossfadeRunsInTheOneStream) {
    const auto first = testutil::generatedFile({"airplay-fade-a", 44100, 16, 2, 2.0});
    const auto second = testutil::generatedFile({"airplay-fade-b", 44100, 16, 2, 2.0});
    Settings settings;
    settings.crossfade.enabled = true;
    settings.crossfade.seconds = 1.0;
    auto server = serverFor(settings);
    server->submit(queue({first, second}));
    EXPECT_TRUE(waitFor([&] {
        const auto now = server->snapshot();
        return now.queue.entries.size() == 2 && now.queueEntryId == now.queue.entries.back().id;
    })) << server->snapshot().playback.errorDetail;
    EXPECT_EQ(rtsp_.count("FLUSH"), 0);
    EXPECT_EQ(rtsp_.count("SETUP"), 1);
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, ADspChangeKeepsTheStreamGoing) {
    const auto file = testutil::generatedFile({"airplay-dsp", 44100, 16, 2, 4.0});
    auto server = serverFor();
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() > 20; })) << server->snapshot().playback.errorDetail;
    auto changed = nativeSettings(server->snapshot().settings);
    changed.crossfeed.enabled = !changed.crossfeed.enabled;
    Command apply;
    apply.kind = CommandKind::ApplySettings;
    apply.settings = settingsDto(changed);
    server->submit(std::move(apply));
    server->waitIdle();
    const size_t sent = rtsp_.packetCount();
    EXPECT_TRUE(waitFor([&] { return rtsp_.packetCount() > sent + 20; }));
    EXPECT_EQ(rtsp_.count("FLUSH"), 0);
    EXPECT_FALSE(server->snapshot().playback.bitPerfect());
    server->shutdown();
}

TEST_F(AirPlayStreamingTest, OtherFormatsGoThroughTheConversionRule) {
    const auto file = testutil::generatedFile({"airplay-convert-4s", 48000, 24, 2, 4.0});
    auto server = serverFor();
    server->submit(queue({file}));
    EXPECT_TRUE(waitFor([&] { return rtsp_.packetCount() > 10; })) << server->snapshot().playback.errorDetail;
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.activeBackend == Backend::AirPlay; }))
        << server->snapshot().playback.errorDetail;
    EXPECT_FALSE(server->snapshot().playback.bitPerfect());
    server->shutdown();
}

TEST(AirPlaySettingsTest, LevelsSurviveInTheSettingsFile) {
    Settings s;
    s.airplayLevels["800A805D016B"] = {12, true};
    const Settings read = fromJson(toJson(s));
    ASSERT_TRUE(read.airplayLevels.contains("800A805D016B"));
    EXPECT_EQ(read.airplayLevels.at("800A805D016B"), (AirPlayLevel{12, true}));
    EXPECT_TRUE(fromJson(toJson(Settings{})).airplayLevels.empty());
}

namespace {

// Receivers grouped in one stream, as the Server asks for them.
class AirPlayGroupOutputTest : public ::testing::Test {
protected:
    static AirPlayMember member(const FakeRtsp& rtsp, const std::string& id, AirPlayChannels channels = AirPlayChannels::Stereo,
                                std::optional<double> db = {}) {
        return {id, airplay::Receiver{id, id, "127.0.0.1", rtsp.port(), "105.1", airplay::Support::Supported, {}}, channels, db};
    }

    void want(std::vector<AirPlayMember> members) {
        std::scoped_lock lock(mutex_);
        members_ = std::move(members);
    }

    std::vector<std::pair<std::string, audio::ErrorCode>> left() {
        std::scoped_lock lock(mutex_);
        return left_;
    }

    std::unique_ptr<audio::IOutput> output() {
        AirPlayOutputOptions options;
        options.details = sampleDetails;
        options.members = [this] {
            std::scoped_lock lock(mutex_);
            return members_;
        };
        options.memberLeft = [this](const std::string& id, const audio::Error& e) {
            std::scoped_lock lock(mutex_);
            left_.emplace_back(id, e.code());
        };
        // No receiver here goes silent: a longer wait only keeps a loaded computer from taking one for not connected.
        options.requestTimeoutMs = 2000 * testutil::kPairingSlowdown;
        options.heartbeat = 50ms;
        options.closeSessionAfter = 300ms;
        options.closedVerdictAfter = 300ms;
        options.lookAgain = [this] { ++lookedAgain_; };
        auto created = createAirPlayGroupOutput(options);
        created->setErrorHandler([this](const audio::Error& e) { error_ = int(e.code()) + 1; });
        return created;
    }

    static bool sameStream(const FakeRtsp& one, const FakeRtsp& other) {
        const auto a = one.packets();
        const auto b = other.packets();
        size_t matched = 0;
        for (const auto& packet : b) {
            const auto same = std::ranges::find(a, packet.sequence, &testutil::FakeRtp::sequence);
            if (same == a.end()) continue;
            if (same->rtpTime != packet.rtpTime || same->alac != packet.alac) return false;
            ++matched;
        }
        return matched >= 10;
    }

    static bool told(const FakeRtsp& rtsp, const std::string& text) {
        return waitFor([&] {
            return std::ranges::any_of(rtsp.requestsOf("SET_PARAMETER"),
                                       [&](const std::string& r) { return r.find(text) != std::string::npos; });
        });
    }

    FakeRtsp a_, b_;
    std::mutex mutex_;
    std::vector<AirPlayMember> members_;
    std::vector<std::pair<std::string, audio::ErrorCode>> left_;
    std::atomic<int> error_ = 0;
    std::atomic<int> lookedAgain_ = 0;
};

bool oneChannel(const testutil::FakeRtp& p) {
    const std::string pcm = pcmOfAlac(p.alac);
    for (size_t at = 0; at + 4 <= pcm.size(); at += 4)
        if (pcm[at] != pcm[at + 2] || pcm[at + 1] != pcm[at + 3]) return false;
    return !pcm.empty();
}

} // namespace

// The owner's TV, over AirPlay 2, with an AirPlay 1 receiver: the same frames at the same times, sealed only for the TV.
TEST_F(AirPlayGroupOutputTest, AnAirPlay2ReceiverPlaysInStepWithAnAirPlay1One) {
    auto tv = member(b_, "TV");
    tv.receiver->airplay2 = true;
    want({member(a_, "A"), tv});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() >= 40 && b_.packetCount() >= 40; }));
    EXPECT_TRUE(sameStream(a_, b_));
    EXPECT_EQ(a_.sealedPackets(), 0);
    EXPECT_GE(b_.sealedPackets(), 40);
    EXPECT_EQ(b_.unopenedPackets(), 0);
    EXPECT_EQ(a_.count("ANNOUNCE"), 1);
    EXPECT_EQ(b_.count("ANNOUNCE"), 0);
    out->close();
}

TEST_F(AirPlayGroupOutputTest, AReceiverAddedWhilePlayingJoinsTheSameStream) {
    want({member(a_, "A")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() >= 40; }));
    EXPECT_EQ(b_.count("RECORD"), 0);
    want({member(a_, "A"), member(b_, "B")});
    ASSERT_TRUE(waitFor([&] { return b_.packetCount() >= 40; }));
    EXPECT_EQ(a_.count("SETUP"), 1);
    EXPECT_EQ(a_.count("FLUSH"), 0);
    const auto joined = b_.packets();
    EXPECT_TRUE(joined.front().marker);
    // Packets sent while it was joining come after the sequence its RECORD named; it asks for those again.
    const std::string record = b_.requestsOf("RECORD").front();
    const size_t seq = record.find("RTP-Info: seq=");
    ASSERT_NE(seq, std::string::npos);
    const auto named = uint16_t(std::stoul(record.substr(seq + 14)));
    EXPECT_LT(uint16_t(joined.front().sequence - named), 50);
    EXPECT_TRUE(sameStream(a_, b_));
    ASSERT_FALSE(b_.controlPackets().empty());
    EXPECT_EQ(uint8_t(b_.controlPackets().front()[0]), 0x90);
    EXPECT_EQ(error_, 0);
    out->close();
}

TEST_F(AirPlayGroupOutputTest, APairedReceiverAndAnUnpairedOnePlayTheSameStream) {
    a_.demandPairing();
    auto paired = member(a_, "A");
    paired.receiver->transient = true;
    want({paired, member(b_, "B")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() >= 40 && b_.packetCount() >= 40; }));
    EXPECT_GT(a_.encryptedRequests(), 0);
    EXPECT_EQ(b_.encryptedRequests(), 0);
    EXPECT_TRUE(sameStream(a_, b_));
    EXPECT_EQ(error_, 0);
    out->close();
}

// A receiver that joins while a track plays is told that track, not left without a title until the next one.
TEST_F(AirPlayGroupOutputTest, AReceiverAddedWhilePlayingIsToldTheTrack) {
    want({member(a_, "A")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(told(a_, "application/x-dmap-tagged"));
    want({member(a_, "A"), member(b_, "B")});
    ASSERT_TRUE(waitFor([&] { return b_.packetCount() >= 40; }));
    EXPECT_TRUE(told(b_, "application/x-dmap-tagged"));
    EXPECT_TRUE(told(b_, "image/jpeg"));
    out->close();
}

TEST_F(AirPlayGroupOutputTest, EveryReceiverIsSentTheSameClock) {
    want({member(a_, "A"), member(b_, "B")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.controlPackets().size() >= 3 && b_.controlPackets().size() >= 3; }));
    out->close();
    const auto a = a_.controlPackets();
    const auto b = b_.controlPackets();
    for (size_t i = 0; i < 3; ++i) {
        ASSERT_EQ(a[i].size(), 20U);
        EXPECT_EQ(a[i].substr(4), b[i].substr(4)) << i; // the same frame at the same NTP time
    }
    EXPECT_TRUE(sameStream(a_, b_));
}

TEST_F(AirPlayGroupOutputTest, AReceiverTakenOutIsLetGoAndTheOthersPlayOn) {
    want({member(a_, "A"), member(b_, "B")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return b_.packetCount() >= 20; }));
    want({member(a_, "A")});
    ASSERT_TRUE(waitFor([&] { return b_.count("TEARDOWN") == 1; }));
    const size_t sent = a_.packetCount();
    EXPECT_TRUE(waitFor([&] { return a_.packetCount() > sent + 20; }));
    EXPECT_EQ(a_.count("TEARDOWN"), 0);
    EXPECT_EQ(error_, 0);
    out->close();
}

TEST_F(AirPlayGroupOutputTest, LeftAndRightEachFillBothChannels) {
    want({member(a_, "A", AirPlayChannels::Left), member(b_, "B", AirPlayChannels::Right)});
    CountingSource source(kSecond * 4);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() >= 20 && b_.packetCount() >= 20; }));
    out->close();
    const auto left = a_.packets(), right = b_.packets();
    for (size_t i = 0; i < 20; ++i) {
        const std::string l = pcmOfAlac(left[i].alac), r = pcmOfAlac(right[i].alac);
        ASSERT_EQ(l.size(), 1408U);
        ASSERT_EQ(r.size(), 1408U);
        for (size_t frame = 0; frame < 352; ++frame) {
            const uint64_t at = i * 1408 + frame * 4;
            for (size_t b = 0; b < 2; ++b) {
                ASSERT_EQ(uint8_t(l[frame * 4 + b]), CountingSource::byteAt(at + b)) << i << " " << frame;
                ASSERT_EQ(uint8_t(l[frame * 4 + 2 + b]), CountingSource::byteAt(at + b)) << i << " " << frame;
                ASSERT_EQ(uint8_t(r[frame * 4 + b]), CountingSource::byteAt(at + 2 + b)) << i << " " << frame;
                ASSERT_EQ(uint8_t(r[frame * 4 + 2 + b]), CountingSource::byteAt(at + 2 + b)) << i << " " << frame;
            }
        }
    }
}

TEST_F(AirPlayGroupOutputTest, AChannelChangeWhilePlayingReachesThatReceiverAlone) {
    want({member(a_, "A"), member(b_, "B")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return b_.packetCount() >= 10; }));
    want({member(a_, "A"), member(b_, "B", AirPlayChannels::Left)});
    ASSERT_TRUE(waitFor([&] { return oneChannel(b_.packets().back()); }));
    EXPECT_FALSE(oneChannel(a_.packets().back()));
    EXPECT_EQ(b_.count("FLUSH"), 0);
    EXPECT_EQ(b_.count("SETUP"), 1);
    out->close();
}

TEST_F(AirPlayGroupOutputTest, APairPlaysBothChannelsWhateverItIsSet) {
    FakeRtsp second;
    AirPlayMember pair = member(a_, "PAIR", AirPlayChannels::Left);
    pair.receiver->others = {{"127.0.0.1", second.port()}};
    want({pair});
    CountingSource source(kSecond * 4);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() >= 10 && second.packetCount() >= 10; }));
    out->close();
    const std::string pcm = pcmOfAlac(a_.packets().front().alac);
    ASSERT_EQ(pcm.size(), 1408U);
    for (size_t b = 0; b < pcm.size(); ++b) ASSERT_EQ(uint8_t(pcm[b]), CountingSource::byteAt(b)) << b;
}

TEST_F(AirPlayGroupOutputTest, EachReceiverIsToldItsOwnLevel) {
    want({member(a_, "A", AirPlayChannels::Stereo, -10.0), member(b_, "B", AirPlayChannels::Stereo, -20.1)});
    CountingSource source(kSecond * 4);
    auto out = output();
    out->open(kCd, &source);
    EXPECT_TRUE(told(a_, "volume: -10.000000"));
    EXPECT_TRUE(told(b_, "volume: -20.100000"));
    for (const auto& request : a_.requestsOf("SET_PARAMETER")) EXPECT_EQ(request.find("-20.1"), std::string::npos);
    out->close();
}

TEST_F(AirPlayGroupOutputTest, AReceiverTakenByAnotherSourceLeavesAndTheOthersPlayOn) {
    want({member(a_, "A"), member(b_, "B")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return b_.packetCount() >= 10; }));
    b_.takeOver();
    ASSERT_TRUE(waitFor([&] { return !left().empty(); }));
    EXPECT_EQ(left().front(), std::make_pair(std::string("B"), audio::ErrorCode::DeviceInUse));
    const size_t sent = a_.packetCount();
    EXPECT_TRUE(waitFor([&] { return a_.packetCount() > sent + 20; }));
    EXPECT_EQ(error_, 0);
    out->close();
}

TEST_F(AirPlayGroupOutputTest, AReceiverThatCannotJoinIsToldAsLeaving) {
    b_.answer("SETUP", 453);
    want({member(a_, "A")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() >= 10; }));
    want({member(a_, "A"), member(b_, "B")});
    ASSERT_TRUE(waitFor([&] { return !left().empty(); }));
    EXPECT_EQ(left().front(), std::make_pair(std::string("B"), audio::ErrorCode::DeviceInUse));
    EXPECT_EQ(error_, 0);
    out->close();
}

// A HomePod whose Home app access is set to people sharing its home closes the connection, and says so a moment later in
// its announcement: the stream ends with the refusal, not as taken by another source.
TEST_F(AirPlayGroupOutputTest, AReceiverItsAccessSettingNowKeepsOutRefusesRatherThanIsInUse) {
    want({member(a_, "A")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() > 5; }));
    a_.takeOver();
    EXPECT_TRUE(waitFor([&] { return lookedAgain_ > 0; })) << "the announcements were not asked again";
    auto homeOnly = member(a_, "A");
    homeOnly.receiver.reset();
    homeOnly.support = airplay::Support::HomeOnly;
    want({homeOnly});
    EXPECT_TRUE(waitFor([&] { return error_ != 0; }));
    EXPECT_EQ(error_, int(audio::ErrorCode::AccessDenied) + 1);
    out->close();
}

// Speakers paired or separated in the Home app close the connection and are no longer found as they were: the stream ends
// as the receiver changed, not as taken by another source.
TEST_F(AirPlayGroupOutputTest, AReceiverNoLongerFoundAsItClosedHasChanged) {
    want({member(a_, "A")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() > 5; }));
    a_.takeOver();
    std::this_thread::sleep_for(100ms);
    auto gone = member(a_, "A");
    gone.receiver.reset();
    want({gone});
    EXPECT_TRUE(waitFor([&] { return error_ != 0; }));
    EXPECT_EQ(error_, int(audio::ErrorCode::DeviceChanged) + 1);
    out->close();
}

TEST_F(AirPlayGroupOutputTest, OnlyTheLastReceiverLostEndsTheStream) {
    want({member(a_, "A"), member(b_, "B")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return b_.packetCount() >= 10; }));
    b_.takeOver();
    ASSERT_TRUE(waitFor([&] { return !left().empty(); }));
    EXPECT_EQ(error_, 0);
    want({member(a_, "A")});
    a_.takeOver();
    EXPECT_TRUE(waitFor([&] { return error_ == int(audio::ErrorCode::DeviceInUse) + 1; }));
    out->close();
}

// A receiver that joins can take seconds to answer, as a Mac waits for its user: a pause meanwhile does not wait for it.
TEST_F(AirPlayGroupOutputTest, APauseDoesNotWaitForAReceiverThatIsJoining) {
    want({member(a_, "A")});
    CountingSource source(kSecond * 10);
    auto out = output();
    out->open(kCd, &source);
    out->start();
    ASSERT_TRUE(waitFor([&] { return a_.packetCount() >= 40; }));
    b_.askUser(3000ms);
    want({member(a_, "A"), member(b_, "B")});
    ASSERT_TRUE(waitFor([&] { return b_.count("ANNOUNCE") == 1; }));
    const auto before = std::chrono::steady_clock::now();
    out->pause();
    EXPECT_LT(std::chrono::steady_clock::now() - before, 1000ms);
    EXPECT_TRUE(waitFor([&] { return a_.count("FLUSH") == 1; }));
    out->close();
}

namespace {

// Two receivers found on the network, grouped through the Server.
class AirPlayGroupStreamingTest : public AirPlayStreamingTest {
protected:
    std::unique_ptr<LocalServer> groupServer(Settings settings = {}) {
        FakeReceiverRecord record;
        record.deviceId = "FAE2708FA125";
        record.name = "Bedroom (2)";
        record.host = "bedroom2";
        record.port = second_.port();
        mdns_.add(record);
        auto server = serverFor(std::move(settings));
        EXPECT_TRUE(waitFor([&] {
            Command again;
            again.kind = CommandKind::RefreshDevices;
            server->submit(std::move(again));
            server->waitIdle();
            return server->snapshot().devices.airplay.size() == 2;
        }));
        return server;
    }

    static void change(LocalServer& server, const std::function<void(Settings&, const DeviceCatalog&)>& edit) {
        auto s = nativeSettings(server.snapshot().settings);
        edit(s, server.snapshot().devices);
        Command apply;
        apply.kind = CommandKind::ApplySettings;
        apply.settings = settingsDto(s);
        server.submit(std::move(apply));
        server.waitIdle();
    }

    static Command volume(uint32_t level, std::string receiver = {}) {
        Command c;
        c.kind = receiver.empty() ? CommandKind::SetPlayerVolume : CommandKind::SetReceiverVolume;
        c.playerVolume = level;
        c.receiver = std::move(receiver);
        return c;
    }

    static bool told(const FakeRtsp& rtsp, const std::string& text) {
        return waitFor([&] {
            return std::ranges::any_of(rtsp.requestsOf("SET_PARAMETER"),
                                       [&](const std::string& r) { return r.find(text) != std::string::npos; });
        });
    }

    FakeRtsp second_;
};

} // namespace

// Paired in the Home app while one of them plays, two speakers go on as the pair, from where the one stopped.
TEST_F(AirPlayGroupStreamingTest, SpeakersPairedWhileOnePlaysGoOnAsThePair) {
    const auto file = testutil::generatedFile({"airplay-paired-playing", 44100, 16, 2, 20.0});
    auto server = groupServer();
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() > 300; })) << server->snapshot().playback.errorDetail;
    const uint64_t before = server->snapshot().playback.position;
    mdns_.announce("800A805D016B", {"deviceid=80:0A:80:5D:01:6B", "tsid=PAIR", "gpn=Pair", "igl=0"});
    mdns_.announce("FAE2708FA125", {"deviceid=FA:E2:70:8F:A1:25", "tsid=PAIR", "gpn=Pair", "igl=1"});
    rtsp_.takeOver();
    std::optional<audio::ErrorCode> seen;
    EXPECT_TRUE(waitFor(
        [&] {
            const auto snapshot = server->snapshot();
            if (snapshot.playback.error) seen = snapshot.playback.error;
            return second_.packetCount() > 20;
        },
        20s))
        << server->snapshot().playback.errorDetail;
    EXPECT_NE(seen, audio::ErrorCode::DeviceInUse);
    EXPECT_EQ(nativeSettings(server->snapshot().settings).airplay.deviceId, "PAIR");
    EXPECT_GT(server->snapshot().playback.position, before); // from where the speaker stopped, not the start
    server->shutdown();
}

TEST_F(AirPlayGroupStreamingTest, BothReceiversPlayTheGroupAndItIsRemembered) {
    const auto file = testutil::generatedFile({"airplay-group", 44100, 16, 2, 4.0});
    auto server = groupServer();
    change(*server, [](Settings& s, const DeviceCatalog& d) { setInAirPlayGroup(s, "FAE2708FA125", true, d); });
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return rtsp_.packetCount() > 40 && second_.packetCount() > 40; }))
        << server->snapshot().playback.errorDetail;
    const auto playback = server->snapshot().playback;
    ASSERT_EQ(playback.receivers.size(), 2U);
    EXPECT_EQ(playback.receivers[0].id, "800A805D016B");
    EXPECT_EQ(playback.receivers[1].name, "Bedroom (2)");
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.outputMode.find("DMP-A6 + Bedroom (2)") != std::string::npos; }))
        << server->snapshot().playback.outputMode;
    EXPECT_EQ(nativeSettings(server->snapshot().settings).airplayGroup,
              (std::vector<std::string>{"800A805D016B", "FAE2708FA125"}));
    server->shutdown();
}

TEST_F(AirPlayGroupStreamingTest, TheGroupSliderMovesEveryReceiverInProportion) {
    const auto file = testutil::generatedFile({"airplay-group-volume", 44100, 16, 2, 4.0});
    auto server = groupServer();
    change(*server, [](Settings& s, const DeviceCatalog& d) { setInAirPlayGroup(s, "FAE2708FA125", true, d); });
    server->submit(volume(40, "800A805D016B"));
    server->submit(volume(20, "FAE2708FA125"));
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.playerVolume == 40U; }));
    server->submit(volume(80));
    ASSERT_TRUE(waitFor([&] {
        const auto r = server->snapshot().playback.receivers;
        return r.size() == 2 && r[0].level == 80 && r[1].level == 40;
    }));
    EXPECT_EQ(server->snapshot().playback.playerVolume, 80U);
    server->submit(queue({file}));
    EXPECT_TRUE(told(rtsp_, std::format("volume: {:.6f}", airplay::volumeDb(80, false))));
    EXPECT_TRUE(told(second_, std::format("volume: {:.6f}", airplay::volumeDb(40, false))));
    server->shutdown();
}

TEST_F(AirPlayGroupStreamingTest, ADragInManyStepsKeepsTheProportions) {
    auto server = groupServer();
    change(*server, [](Settings& s, const DeviceCatalog& d) { setInAirPlayGroup(s, "FAE2708FA125", true, d); });
    server->submit(volume(10, "800A805D016B"));
    server->submit(volume(5, "FAE2708FA125"));
    for (uint32_t level = 11; level <= 20; ++level) server->submit(volume(level));
    ASSERT_TRUE(waitFor([&] {
        const auto r = server->snapshot().playback.receivers;
        return r.size() == 2 && r[0].level == 20;
    }));
    EXPECT_EQ(server->snapshot().playback.receivers[1].level, 10U);
    server->shutdown();
}

TEST_F(AirPlayGroupStreamingTest, AReceiverTakenLeavesTheGroupSayingWhyAndTheOtherPlaysOn) {
    const auto file = testutil::generatedFile({"airplay-group-leave", 44100, 16, 2, 16.0});
    auto server = groupServer();
    change(*server, [](Settings& s, const DeviceCatalog& d) { setInAirPlayGroup(s, "FAE2708FA125", true, d); });
    server->submit(queue({file}));
    ASSERT_TRUE(waitFor([&] { return second_.packetCount() > 20; })) << server->snapshot().playback.errorDetail;
    second_.takeOver();
    ASSERT_TRUE(waitFor([&] { return server->snapshot().playback.receiverLeft.has_value(); }));
    const auto left = *server->snapshot().playback.receiverLeft;
    EXPECT_EQ(left.name, "Bedroom (2)");
    EXPECT_EQ(left.code, audio::ErrorCode::DeviceInUse);
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.receivers.size() == 1; }));
    EXPECT_EQ(nativeSettings(server->snapshot().settings).airplayGroup, (std::vector<std::string>{"800A805D016B"}));
    const size_t sent = rtsp_.packetCount();
    EXPECT_TRUE(waitFor([&] { return rtsp_.packetCount() > sent + 20; }));
    EXPECT_EQ(server->snapshot().playback.state, PlaybackState::Playing);
    server->shutdown();
}

TEST_F(AirPlayGroupStreamingTest, ChoosingAReceiverOfTheLastGroupPlaysToThemAll) {
    const auto file = testutil::generatedFile({"airplay-group-restore", 44100, 16, 2, 4.0});
    Settings settings;
    settings.airplayGroup = {"FAE2708FA125", "800A805D016B"};
    auto server = groupServer(settings);
    EXPECT_EQ(nativeSettings(server->snapshot().settings).airplayGroup.size(), 2U);
    server->submit(queue({file}));
    EXPECT_TRUE(waitFor([&] { return rtsp_.packetCount() > 20 && second_.packetCount() > 20; }))
        << server->snapshot().playback.errorDetail;
    server->shutdown();
}

// Another maker's receiver found on this network and played over AirPlay: the owner's Eversolo DMP-A6, a quiet tone at
// its own default level. Opt in with --gtest_also_run_disabled_tests --gtest_filter=AirPlayHardware.*
TEST(AirPlayHardware, DISABLED_PlaysToTheDmpA6) {
    const auto file = testutil::generatedFile({"airplay-hardware-tone", 44100, 16, 2, 6.0, true, -30});
    auto server = std::make_unique<LocalServer>(Settings{});
    std::string id;
    ASSERT_TRUE(waitFor(
        [&] {
            Command refresh;
            refresh.kind = CommandKind::RefreshDevices;
            server->submit(std::move(refresh));
            server->waitIdle();
            for (const auto& device : server->snapshot().devices.airplay)
                if (device.name.find("DMP-A6") != std::string::npos) id = device.id;
            return !id.empty();
        },
        20s));
    auto chosen = nativeSettings(server->snapshot().settings);
    selectOutput(chosen, Backend::AirPlay, id, server->snapshot().devices);
    Command apply;
    apply.kind = CommandKind::ApplySettings;
    apply.settings = settingsDto(chosen);
    server->submit(std::move(apply));
    server->waitIdle();
    // One Play at once: the finder's check of the receiver just chosen no longer makes it fail (OP-R31).
    Command play;
    play.kind = CommandKind::OpenAndPlay;
    play.source.emplace(utf8Of(file));
    server->submit(std::move(play));
    const bool played =
        waitFor([&] { return server->snapshot().playback.position > 44100 || server->snapshot().playback.error.has_value(); },
                20s) &&
        !server->snapshot().playback.error;
    const auto seen = server->snapshot();
    ASSERT_TRUE(played) << "state " << int(seen.playback.state) << ", position " << seen.playback.position << ", error "
                        << (seen.playback.error ? int(*seen.playback.error) : -1) << " " << seen.playback.errorDetail << ", "
                        << (seen.commandError ? seen.commandError->detail : std::string()) << ", output "
                        << seen.playback.outputMode;
    const auto s = server->snapshot();
    EXPECT_FALSE(s.playback.error) << s.playback.errorDetail;
    EXPECT_EQ(s.playback.backend, Backend::AirPlay);
    std::printf("DMP-A6 over AirPlay: %s, state %d, %.1f s played\n", s.playback.outputMode.c_str(), int(s.playback.state),
                double(s.playback.position) / 44100);
    Command stop;
    stop.kind = CommandKind::Stop;
    server->submit(std::move(stop));
    server->waitIdle();
}

namespace {

// A 440 Hz tone at -30 dBFS, for a receiver heard in the room.
class ToneSource final : public audio::IRenderSource {
public:
    size_t render(uint8_t* destination, size_t frames) noexcept override {
        constexpr double kLevel = 0.0316 * 32767;
        for (size_t i = 0; i < frames; ++i, ++at_) {
            const auto sample = int16_t(kLevel * std::sin(2 * std::numbers::pi * 440 * double(at_) / 44100));
            for (size_t channel = 0; channel < 2; ++channel) {
                destination[4 * i + 2 * channel] = uint8_t(sample & 0xFF);
                destination[4 * i + 2 * channel + 1] = uint8_t(uint16_t(sample) >> 8);
            }
        }
        return frames;
    }
    size_t boundaryInLastRender() const noexcept override { return kNoBoundary; }
    bool renderEnded() const noexcept override { return false; }
    audio::StreamTrack streamTrack() const override { return {L"tone.flac", kSecond * 60, 0, 1}; }
    std::optional<audio::StreamTrack> nextStreamTrack() const override { return std::nullopt; }
    uint64_t rendered() const { return at_.load(); }

private:
    std::atomic<uint64_t> at_ = 0;
};

} // namespace

// The HomePod pair and the KECES take transient pairing (AP2-R08): each is paired and played alone, then both paired
// with the DMP-A6 unpaired in one group.
TEST(AirPlayHardware, DISABLED_PairsAndPlaysTheReceiversThatTakeIt) {
    std::mutex mutex;
    std::vector<airplay::Receiver> found;
    AirPlayFinder finder({}, nullptr);
    const auto byName = [&](const std::string& part) -> std::optional<airplay::Receiver> {
        for (const auto& r : finder.receivers())
            if (r.name.find(part) != std::string::npos) return r;
        return std::nullopt;
    };
    const std::vector<std::string> wanted{"\xE4\xB8\xBB\xE8\x87\xA5", "Essential Bravo", "DMP-A6"};
    ASSERT_TRUE(waitFor([&] { return std::ranges::all_of(wanted, [&](const auto& n) { return byName(n).has_value(); }); }, 20s));

    const auto play = [&](std::vector<AirPlayMember> members, std::chrono::seconds length) {
        std::vector<std::pair<std::string, audio::ErrorCode>> left;
        std::atomic<int> error = 0;
        AirPlayOutputOptions options;
        options.details = sampleDetails;
        options.members = [&] {
            std::scoped_lock lock(mutex);
            return members;
        };
        options.memberLeft = [&](const std::string& id, const audio::Error& e) {
            std::scoped_lock lock(mutex);
            left.emplace_back(id, e.code());
        };
        auto out = createAirPlayGroupOutput(options);
        out->setErrorHandler([&](const audio::Error& e) { error = int(e.code()) + 1; });
        ToneSource source;
        const auto started = std::chrono::steady_clock::now();
        out->open(kCd, &source);
        const auto opened = std::chrono::steady_clock::now();
        out->start();
        std::this_thread::sleep_for(length);
        out->close();
        std::string names;
        for (const auto& m : members) names += m.receiver->name + (m.receiver->transient ? " (paired) " : " ");
        std::printf("%s: opened in %lld ms, %.1f s rendered, error %d, %zu left\n", names.c_str(),
                    (long long)std::chrono::duration_cast<std::chrono::milliseconds>(opened - started).count(),
                    double(source.rendered()) / 44100, error.load(), left.size());
        EXPECT_EQ(error, 0);
        EXPECT_TRUE(left.empty());
        EXPECT_GT(source.rendered(), kSecond * (length.count() - 1));
    };
    const auto member = [&](const std::string& name, bool paired) {
        auto r = *byName(name);
        r.transient = paired;
        return AirPlayMember{r.id, r, AirPlayChannels::Stereo, -30.0};
    };
    for (const auto& name : {wanted[0], wanted[1]}) {
        auto r = *byName(name);
        airplay::RtspClient client(r.address, r.port, 3000);
        ASSERT_EQ(client.pairTransiently(), airplay::PairOutcome::Paired) << r.name;
        EXPECT_EQ(client.request("OPTIONS", "*").status, 200) << r.name;
        play({member(name, true)}, 5s);
    }
    play({member(wanted[0], true), member(wanted[1], true), member(wanted[2], false)}, 8s);
}
