// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Network/NetworkOutput.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "Common/platform/Paths.h"
#include "Common/platform/Sockets.h"
#include "Common/util/Log.h"
#include "OutputBridge/OutputChoices.h"
#include "Server/Support/Http.h"

namespace camel::server {

namespace {

using audio::DeviceFormat;
using audio::Error;
using audio::ErrorCode;
using audio::IRenderSource;
using audio::OutputStatus;
using audio::SampleType;
using audio::StreamTrack;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr size_t kChunkFrames = 2048;
constexpr size_t kRetainBytes = size_t{16} << 20; // what a player that reconnects can ask for again
constexpr uint64_t kUnknownLength = uint64_t{1} << 31;
constexpr size_t kDsfBlock = 4096;
constexpr size_t kDsfHeader = 92;
constexpr size_t kDsfMetadata = 128;
constexpr uint8_t kDsfSilence = 0x96; // the DSD idle pattern 0x69, least significant bit first
constexpr size_t kWavHeader = 44;
constexpr auto kPatience = milliseconds(1500);
constexpr auto kPatienceOncePlaying = milliseconds(3000);
constexpr auto kAcceptAgain = milliseconds(10);
constexpr uint64_t kNearStartMs = 2000, kNearEndMs = 3000, kClockSlackMs = 2000, kReportAgeMs = 1500;
constexpr int64_t kSlowStartMs = 3000;
constexpr auto kChangeSettles = milliseconds(3000);
constexpr uint64_t kBarelyAheadMs = 1000;

void putLe(std::string& out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(char((value >> (8 * i)) & 0xFF));
}

// A stream past what the 32-bit sizes hold says 0xFFFFFFFF for both, which players take for a size unknown, rather than
// a size it does not have.
std::string wavHeader(const DeviceFormat& format, uint64_t dataBytes) {
    const bool fits = dataBytes <= 0xFFFFFFFFULL - 36;
    const uint64_t data = fits ? dataBytes : 0xFFFFFFFFULL;
    const uint32_t blockAlign = format.bytesPerFrame();
    std::string header = "RIFF";
    putLe(header, fits ? 36ULL + data : 0xFFFFFFFFULL, 4);
    header += "WAVEfmt ";
    putLe(header, 16, 4);
    putLe(header, 1, 2); // PCM
    putLe(header, format.channels, 2);
    putLe(header, format.sampleRate, 4);
    putLe(header, uint64_t{format.sampleRate} * blockAlign, 4);
    putLe(header, blockAlign, 2);
    putLe(header, uint64_t{audio::bytesPerSample(format.type)} * 8, 2);
    header += "data";
    putLe(header, data, 4);
    return header;
}

// DSD interleaved a byte per channel, the oldest sample in each byte's top bit, becomes blocks of one channel with the
// oldest sample in the bottom bit.
std::string dsfHeader(const DeviceFormat& format, uint64_t frames, uint64_t metadataBytes) {
    const uint64_t blocks = (frames + kDsfBlock - 1) / kDsfBlock;
    const uint64_t dataBytes = blocks * kDsfBlock * format.channels;
    std::string header = "DSD ";
    putLe(header, 28, 8);
    putLe(header, kDsfHeader + dataBytes + metadataBytes, 8);
    putLe(header, metadataBytes ? kDsfHeader + dataBytes : 0, 8);
    header += "fmt ";
    putLe(header, 52, 8);
    putLe(header, 1, 4); // format version
    putLe(header, 0, 4); // DSD raw
    putLe(header, 2, 4); // stereo
    putLe(header, format.channels, 4);
    putLe(header, uint64_t{format.sampleRate} * 8, 4);
    putLe(header, 1, 4); // one bit per sample
    putLe(header, frames * 8, 8);
    putLe(header, kDsfBlock, 4);
    putLe(header, 0, 4);
    header += "data";
    putLe(header, 12 + dataBytes, 8);
    return header;
}

// The metadata a DSF's header points to, an ID3v2.3 tag of padding alone. HQPlayer Desktop 6.3.3 on Windows stopped at
// the end of every DSF whose header pointed to none, and moved on to the next track from those that had it (2026-11-19).
std::string dsfMetadata() {
    std::string tag = "ID3";
    tag += {char(3), char(0), char(0), char(0), char(0), char(0), char(kDsfMetadata - 10)};
    tag.resize(kDsfMetadata, '\0');
    return tag;
}

uint8_t reverseBits(uint8_t value) {
    value = uint8_t((value & 0xF0) >> 4 | (value & 0x0F) << 4);
    value = uint8_t((value & 0xCC) >> 2 | (value & 0x33) << 2);
    return uint8_t((value & 0xAA) >> 1 | (value & 0x55) << 1);
}

// A UPnP AV or OpenHome player: what its ConnectionManager declares, whether its AVTransport takes a next track, and
// its control through PlayerLink.
class UpnpStreamPlayer final : public StreamPlayer {
public:
    UpnpStreamPlayer(upnp::PlayerDescription player, LinkOptions options) : player_(std::move(player)), options_(options) {}

    std::string name() const override { return player_.name; }
    std::string mode() const override { return "UPnP · " + player_.name; }

    upnp::PlayerFormats formats(bool& known) override {
        upnp::PlayerFormats formats;
        known = false;
        try {
            if (const auto* manager = player_.service("ConnectionManager")) {
                const auto parsed = upnp::call(*manager, "GetProtocolInfo", {}, options_.requestTimeoutMs);
                if (const auto sink = parsed.values.find("Sink"); sink != parsed.values.end())
                    formats = upnp::parseProtocolInfo(sink->second);
                known = parsed.ok;
            } else {
                known = true;
            }
        } catch (const std::exception& e) {
            log::warn("network player %s: %s", player_.name.c_str(), e.what());
        }
        if (player_.protocol == upnp::PlayerProtocol::OpenHome && !formats.wav && !formats.l16)
            formats.wav = true; // OpenHome players take WAV by URL
        return formats;
    }

    bool gapless(bool& known) override {
        known = false;
        const auto* transport = player_.service("AVTransport");
        if (player_.protocol == upnp::PlayerProtocol::OpenHome || !transport || transport->scpdUrl.empty()) {
            known = true;
            return player_.protocol == upnp::PlayerProtocol::OpenHome;
        }
        try {
            const auto reply = http::send("GET", transport->scpdUrl, "", "", options_.requestTimeoutMs, upnp::kMaxMessageBytes);
            if (reply.status != 200) return false;
            const auto actions = upnp::parseActions(reply.body);
            known = true;
            return std::ranges::find(actions, "SetNextAVTransportURI") != actions.end();
        } catch (const std::exception& e) {
            log::warn("network player %s: %s", player_.name.c_str(), e.what());
        }
        return false;
    }

    upnp::Listener listen() override {
        try {
            return upnp::listenFor(player_);
        } catch (const upnp::NoRoute&) {
            throw Error(ErrorCode::DeviceNotFound, "the network player is not connected: no route to it");
        } catch (const std::runtime_error&) {
            throw Error(ErrorCode::DeviceNotFound, "cannot serve the stream");
        }
    }

    std::vector<std::string> hosts() const override {
        std::vector<std::string> found;
        for (const auto& service : player_.services)
            for (const auto* url : {&service.controlUrl, &service.eventUrl, &service.scpdUrl})
                if (auto host = upnp::hostOf(*url); !host.empty() && std::ranges::find(found, host) == found.end())
                    found.push_back(std::move(host));
        return found;
    }

    std::string metadata(const upnp::DidlTrack& track) const override { return upnp::didlLite(track); }

    std::unique_ptr<PlayerControl> connect(std::function<void(const PlayerEvent&)> onEvent) override {
        try {
            return std::make_unique<PlayerLink>(player_, std::move(onEvent), options_);
        } catch (const std::exception& e) {
            throw Error(ErrorCode::DeviceNotFound, "the network player is not connected: " + std::string(e.what()));
        }
    }

private:
    upnp::PlayerDescription player_;
    LinkOptions options_;
};

// One track of the stream: bytes the player has asked for or may ask for again.
struct Body {
    uint32_t id = 0;
    StreamTrack track;
    std::string contentType, protocolInfo, extension, uri, didl, coverJpeg;
    uint64_t totalBytes = 0, totalFrames = 0;
    uint64_t metadataAt = 0; // where a DSF's metadata starts; 0 without any
    bool lengthKnown = false;
    std::vector<uint8_t> retained;
    uint64_t retainedFrom = 0; // offset of retained[0]
    uint64_t silence = 0;
    std::string tail;
    uint64_t framesWritten = 0;
    bool complete = false;
    bool rendered = false; // the source has rendered all of its track, which a told length can end before
    std::vector<uint8_t> dsfLeft, dsfRight;

    uint64_t soundEnd() const { return retainedFrom + retained.size(); }
    uint64_t produced() const { return soundEnd() + silence + tail.size(); }
    bool withoutSound() const { return !framesWritten && !complete; }
};

class NetworkOutput final : public audio::IOutput {
public:
    NetworkOutput(std::unique_ptr<StreamPlayer> player, std::function<TrackDetails(const std::filesystem::path&)> details,
                  std::function<void(const PlayerEvent&)> follow, NetworkOutputOptions options)
        : player_(std::move(player)), details_(std::move(details)), follow_(std::move(follow)), options_(options) {
        readCapabilities();
    }

    _No_competing_thread_ ~NetworkOutput() override {
        close();
        link_.reset();
    }
    NetworkOutput(const NetworkOutput&) = delete;
    NetworkOutput& operator=(const NetworkOutput&) = delete;

    bool supports(const DeviceFormat& f) override {
        if (f.channels != 2) return false;
        if ((!formatsRead_ || !gaplessRead_) && std::chrono::steady_clock::now() >= askAgainAt_) readCapabilities();
        if (f.type == SampleType::Dsd8) return formats_.dsf;
        if (f.type == SampleType::Int16) return formats_.wav || formats_.l16;
        if (f.type == SampleType::Int24) return formats_.wav || formats_.l24;
        return false;
    }

    bool gapless() const override { return gapless_ && options_.gapless; }

    void open(const DeviceFormat& f, IRenderSource* source) override {
        close();
        ensureLink();
        openListener();
        const StreamTrack first = source->streamTrack();
        const TrackDetails details = detailsOf(first.file);
        {
            std::scoped_lock lock(mutex_);
            format_ = f;
            source_ = source;
            ++generation_;
            bodies_.clear();
            carry_.clear();
            sourceEnded_ = false;
            framesRendered_ = 0;
            framesFinished_ = 0;
            highestMs_ = 0;
            reportsPosition_ = false;
            started_ = false;
            playing_ = false;
            released_ = false;
            playingSince_ = {};
            pausedAt_ = {};
            pausedFor_ = {};
            askedToPlay_ = {};
            nextId_ = 0;
            queuedNext_ = 0;
            announcedBody_ = 0;
            followedChange_ = false;
            filled_ = keepsFull_;
            refetched_.reset();
            leadFollowed_ = false;
            barelyAhead_ = false;
            timesBarelyAhead_ = 0;
            closing_ = false;
            bodies_.push_back(makeBody(first, details));
        }
        acceptor_ = std::thread([this] { acceptLoop(); });
        announcer_ = std::thread([this] { announceLoop(); });
    }

    void start() override {
        std::string uri, didl;
        {
            std::scoped_lock lock(mutex_);
            if (started_) {
                uri.clear();
            } else {
                uri = bodies_.front().uri;
                didl = bodies_.front().didl;
            }
        }
        if (!uri.empty()) {
            setLoading(true);
            const auto loaded = link_->load(uri, didl);
            setLoading(false);
            if (loaded == LoadOutcome::Refused) throw Error(ErrorCode::FormatNotSupported, "the player refused the stream");
            if (loaded == LoadOutcome::NotAnswered) throw Error(ErrorCode::DeviceLost, player_->notConnected());
        }
        {
            std::scoped_lock lock(mutex_);
            started_ = true;
            playing_ = true;
            askedToPlay_ = Clock::now();
        }
        announceNext();
        if (!link_->play()) throw Error(ErrorCode::DriverError, "the player did not start");
        std::scoped_lock lock(mutex_);
        if (playingSince_ == Clock::time_point{}) playingSince_ = Clock::now();
        if (pausedAt_ != Clock::time_point{}) {
            pausedFor_ += Clock::now() - pausedAt_;
            pausedAt_ = {};
        }
        moved_.notify_all();
    }

    void pause() override {
        bool released = false;
        {
            std::scoped_lock lock(mutex_);
            playing_ = false;
            released = released_;
            if (playingSince_ != Clock::time_point{} && pausedAt_ == Clock::time_point{}) pausedAt_ = Clock::now();
        }
        if (link_ && !released) link_->pause();
    }

    void close() override {
        {
            std::scoped_lock lock(mutex_);
            if (!acceptor_.joinable()) return;
            closing_ = true;
            for (const platform::Socket client : clients_) platform::endBothWays(client);
            moved_.notify_all();
        }
        platform::closeSocket(listener_);
        acceptor_.join();
        listener_ = platform::kNoSocket;
        announcer_.join();
        for (auto& connection : connections_) connection.join();
        connections_.clear();
        std::unique_ptr<PlayerControl> ended;
        bool stop = false;
        {
            std::scoped_lock lock(mutex_);
            if (leadFollowed_)
                log::info("network player %s: %.1f s sent, never under %.1f s ahead of what the player had played, under a "
                          "second ahead %u time(s)",
                          player_->name().c_str(), double(framesRendered_) / format_.sampleRate,
                          double(leastAheadFrames_) / format_.sampleRate, timesBarelyAhead_);
            source_ = nullptr;
            served_.clear();
            stop = link_ && started_ && !released_;
            started_ = false;
            ended = std::move(link_);
        }
        // Unlocked: while the player is slow to answer, what it reports meanwhile reaches onPlayer, which takes the lock.
        if (stop) ended->stop();
        // Its thread may be reporting to onPlayer, which takes the lock, until it ends.
        ended.reset();
    }

    OutputStatus status() const override {
        OutputStatus status;
        status.mode = player_->mode();
        status.detail = player_->detail();
        std::tie(status.heldFrames, status.renderedFrames) = heldOfRendered();
        status.waitingForPlayer = waitingForPlayer();
        if (options_.gapless && !gapless_) status.adjustments.emplace_back(audio::kNotGapless);
        return status;
    }

private:
    // Asked to play a moment ago and neither reported playing nor moved since it took the track.
    bool waitingForPlayer() const {
        std::scoped_lock lock(mutex_);
        return started_ && playing_ && !released_ && !closing_ && link_ && askedToPlay_ != Clock::time_point{} &&
               Clock::now() - askedToPlay_ >= kPatience && !link_->played() && link_->positionMs() == 0;
    }

    // What the player takes, read again later for what it could not tell yet, as when it was waking from standby.
    // A player that does not answer takes the requests' time to fail, 8 s, which every format a negotiation tries took
    // again; it is asked again only after a while. One that refuses at once, as when it wakes, is asked at every call.
    void readCapabilities() {
        const auto started = std::chrono::steady_clock::now();
        if (!formatsRead_) formats_ = player_->formats(formatsRead_);
        if (!gaplessRead_) gapless_ = player_->gapless(gaplessRead_);
        const auto now = std::chrono::steady_clock::now();
        askAgainAt_ = now - started > std::chrono::seconds(1) ? now + std::chrono::seconds(10) : now;
    }

    void ensureLink() {
        if (link_ && !link_->lost()) return;
        link_.reset();
        link_ = player_->connect([this](const PlayerEvent& event) { onPlayer(event); });
    }

    // A player another source took, or one gone, is sent nothing more, not even a stop, until it is played to again.
    void release(const Error& error) {
        {
            std::scoped_lock lock(mutex_);
            if (released_ || closing_) return; // what the player does while CamelPlayer stops it is no error
            released_ = true;
        }
        raiseError(error);
    }

    void onPlayer(const PlayerEvent& event) {
        if (event.kind == PlayerEventKind::Lost) {
            release(Error(ErrorCode::DeviceLost, player_->notConnected()));
            return;
        }
        if (event.kind == PlayerEventKind::TakenOver) {
            release(Error(ErrorCode::DeviceInUse, player_->inUseByAnother()));
            return;
        }
        if (event.kind == PlayerEventKind::RunsAhead) {
            release(Error(ErrorCode::DriverError, "the player runs through the stream faster than it plays it: restart the "
                                                  "player"));
            return;
        }
        {
            // A player still starting reports PLAYING after a stop, which is not a request to play.
            std::scoped_lock lock(mutex_);
            if (!started_) return;
        }
        if (event.kind == PlayerEventKind::Stopped) {
            // Another source playing by other means than AVTransport, or the player's own remote, stopped it; or the
            // track it fetched again from its start, which a player cannot go on with where it was (the KECES).
            if (stoppedByItself())
                release(refetchedFromStart()
                            ? Error(ErrorCode::DriverError, "the player stopped after it fetched the track again from its start")
                            : Error(ErrorCode::DeviceInUse, player_->inUseByAnother()));
            return;
        }
        if (event.kind == PlayerEventKind::NextTrack) {
            std::scoped_lock lock(mutex_);
            if (bodies_.size() > 1 && bodies_.front().complete) {
                // The stream's own change of track: the player moved on to what it was given next.
                framesFinished_ += bodies_.front().framesWritten;
                bodies_.pop_front();
                highestMs_ = 0;
                changedAt_ = Clock::now();
                followedChange_ = false;
                moved_.notify_all();
                return;
            }
            // The change the position showed first, reported after it: the same change, not the player's Next.
            if (std::exchange(followedChange_, false) && Clock::now() - changedAt_ < kChangeSettles) return;
        }
        if (event.kind == PlayerEventKind::Seeked) {
            std::scoped_lock lock(mutex_);
            if (event.positionMs < kNearStartMs && (bodies_.size() > 1 || Clock::now() - changedAt_ < kChangeSettles)) return;
            if (!bodies_.empty()) {
                if (follow_) follow_({PlayerEventKind::Seeked, positionInFile(bodies_.front(), event.positionMs)});
            }
            return;
        }
        if (follow_) follow_(event);
    }

    // Stopped after it played, while the track it plays is still being sent: neither its end nor a change of track, which
    // come once the track is sent whole. One that never played is left to `checkStarted`.
    bool stoppedByItself() const {
        std::scoped_lock lock(mutex_);
        return playing_ && !closing_ && !released_ && link_->stopped() && link_->played() && !bodies_.empty() &&
               !bodies_.front().complete && Clock::now() - askedToPlay_ >= kChangeSettles;
    }

    bool refetchedFromStart() const {
        std::scoped_lock lock(mutex_);
        return !bodies_.empty() && refetched_ == bodies_.front().id;
    }

    // Some seconds after Play, a player stopped while its track is still being sent: one that never got going, as the
    // Essential Bravo in its standby, which reports PLAYING for a moment and then stays stopped, or one whose stop came
    // too soon after Play for `stoppedByItself` to trust it.
    void checkStarted() {
        bool started = false;
        {
            std::scoped_lock lock(mutex_);
            if (closing_ || released_ || !playing_ || askedToPlay_ == Clock::time_point{} ||
                Clock::now() - askedToPlay_ < options_.startLimit || bodies_.empty() || bodies_.front().complete)
                return;
            if (!link_->stopped() && (link_->played() || !link_->idle())) return;
            started = link_->positionMs() != 0 || highestMs_ != 0;
        }
        if (started)
            release(Error(ErrorCode::DeviceInUse, player_->inUseByAnother()));
        else
            release(Error(ErrorCode::DriverError, player_->didNotStart()));
    }

    _Requires_lock_held_(mutex_) uint64_t playedFrames() const {
        const uint64_t positionMs = link_ ? link_->positionMs() : 0;
        const auto now = Clock::now();
        if (positionMs != lastReported_) {
            lastReported_ = positionMs;
            lastAdvance_ = now;
        }
        // Players report whole seconds, late by up to a poll, so a clock runs that only a report far from it corrects. A
        // report stands for its whole second and a poll after it, as long as it has not changed (the DMP-A6's came a
        // second late now and then).
        uint64_t smoothMs = positionMs;
        if (positionMs && link_ && link_->playing()) {
            const uint64_t flowing = clockMs_ + uint64_t(std::chrono::duration_cast<milliseconds>(now - clockAt_).count());
            const uint64_t unchangedMs =
                std::min<uint64_t>(uint64_t(std::chrono::duration_cast<milliseconds>(now - lastAdvance_).count()), kReportAgeMs);
            if (flowing >= positionMs && flowing <= positionMs + unchangedMs + kClockSlackMs) {
                smoothMs = flowing;
            } else {
                clockMs_ = positionMs;
                clockAt_ = now;
            }
        }
        uint64_t reported = smoothMs * format_.sampleRate / 1000;
        if (positionMs) reportsPosition_ = true;
        // A player that never reports a position is taken to play in real time from a start it may take seconds to reach (the
        // DMP-A6 does); 0 is also a track's start.
        if (!reportsPosition_ && !player_->reportsPosition() && playingSince_ != Clock::time_point{}) {
            // Time paused is not played.
            const auto until = pausedAt_ != Clock::time_point{} ? pausedAt_ : Clock::now();
            const auto elapsed = std::chrono::duration_cast<milliseconds>(until - playingSince_ - pausedFor_).count();
            if (elapsed > kSlowStartMs) reported = uint64_t(elapsed - kSlowStartMs) * format_.sampleRate / 1000;
        }
        return reported;
    }

    // Back at the start with the next track ready is the change of track: a player can report the old URL long after it
    // (the DMP-A6 does), so the position says so first.
    _Requires_lock_held_(mutex_) bool backAtStart() const {
        const uint64_t positionMs = link_ ? link_->positionMs() : 0;
        if (positionMs > highestMs_) highestMs_ = positionMs;
        if (bodies_.size() < 2 || !bodies_.front().complete || positionMs >= kNearStartMs || positionMs >= highestMs_)
            return false;
        const uint64_t durationMs = bodies_.front().framesWritten * 1000 / std::max(format_.sampleRate, 1U);
        return highestMs_ + kNearEndMs >= durationMs;
    }

    _Requires_lock_held_(mutex_) uint64_t allPlayed() const {
        return framesFinished_ + (backAtStart() ? bodies_.front().framesWritten : 0) + playedFrames();
    }

    std::pair<uint64_t, uint64_t> heldOfRendered() const {
        std::scoped_lock lock(mutex_);
        if (!source_ || !started_) return {0, framesRendered_};
        if (link_ && link_->stopped() && bodies_.size() <= 1 && !bodies_.empty() && bodies_.front().complete)
            return {0, framesRendered_};
        const uint64_t played = allPlayed();
        return {framesRendered_ > played ? framesRendered_ - played : 0, framesRendered_};
    }

    void followChangeOfTrack() {
        std::scoped_lock lock(mutex_);
        if (closing_ || !backAtStart()) return;
        framesFinished_ += bodies_.front().framesWritten;
        bodies_.pop_front();
        highestMs_ = 0;
        changedAt_ = Clock::now();
        followedChange_ = true;
        link_->advance();
        moved_.notify_all();
    }

    // The cover's read and scaling take up to seconds from a NAS, so this is called without the lock.
    TrackDetails detailsOf(const std::filesystem::path& file) const { return details_ ? details_(file) : TrackDetails{}; }

    _Requires_lock_held_(mutex_) Body makeBody(const StreamTrack& track, const TrackDetails& details) {
        Body body;
        body.id = nextId_++;
        body.track = track;
        body.lengthKnown = track.frames != 0;
        body.totalFrames = track.frames ? track.frames + track.leadFrames : 0;
        const uint32_t bytesPerFrame = format_.bytesPerFrame();
        std::string header;
        if (format_.type == SampleType::Dsd8) {
            const uint64_t frames = body.lengthKnown ? body.totalFrames : kUnknownLength;
            const uint64_t metadata = body.lengthKnown ? kDsfMetadata : 0;
            header = dsfHeader(format_, frames, metadata);
            body.totalBytes = kDsfHeader + (frames + kDsfBlock - 1) / kDsfBlock * kDsfBlock * format_.channels;
            body.metadataAt = metadata ? body.totalBytes : 0;
            body.totalBytes += metadata;
            body.contentType = "audio/x-dsf";
            body.extension = "dsf";
        } else if (formats_.wav) {
            const uint64_t data = (body.lengthKnown ? body.totalFrames : kUnknownLength) * bytesPerFrame;
            header = wavHeader(format_, data);
            body.totalBytes = kWavHeader + data;
            body.contentType = "audio/wav";
            body.extension = "wav";
        } else {
            body.totalBytes = (body.lengthKnown ? body.totalFrames : kUnknownLength) * bytesPerFrame;
            body.contentType = std::string(format_.type == SampleType::Int16 ? "audio/L16" : "audio/L24") +
                               ";rate=" + std::to_string(format_.sampleRate) + ";channels=" + std::to_string(format_.channels);
            body.extension = "pcm";
        }
        body.protocolInfo = "http-get:*:" + body.contentType + ":*";
        body.retained.assign(header.begin(), header.end());
        body.uri = base_ + "/s/" + std::to_string(generation_) + "/" + std::to_string(body.id) + "." + body.extension;
        body.coverJpeg = details.coverJpeg;
        const std::string cover = details.coverJpeg.empty()
                                      ? std::string()
                                      : base_ + "/c/" + std::to_string(generation_) + "/" + std::to_string(body.id) + ".jpg";
        const uint64_t durationMs = body.totalFrames * 1000 / std::max(format_.sampleRate, 1U);
        const bool dsd = format_.type == SampleType::Dsd8;
        body.didl = player_->metadata({details.title, details.artist, details.album, cover, body.protocolInfo, body.uri,
                                       durationMs, body.totalBytes, dsd ? format_.sampleRate * 8 : format_.sampleRate,
                                       dsd                                 ? 1U
                                       : format_.type == SampleType::Int16 ? 16U
                                                                           : 24U,
                                       format_.channels});
        return body;
    }

    void openListener() {
        const auto listening = player_->listen();
        listener_ = listening.socket;
        base_ = listening.base;
        hosts_ = player_->hosts();
    }

    // Another host on the network may have seen a URL; only the player's own addresses fetch, and a seek is its own.
    bool fromPlayer(platform::Ipv4 peer) {
        const std::string text = platform::textOf(peer);
        if (std::ranges::find(hosts_, text) != hosts_.end()) return true;
        if (refusedHosts_.insert(text).second)
            log::warn("network player %s: a request from %s refused", player_->name().c_str(), text.c_str());
        return false;
    }

    void acceptLoop() {
        for (;;) {
            platform::Endpoint peer;
            const platform::Socket client = platform::acceptFrom(listener_, &peer);
            if (client == platform::kNoSocket) {
                {
                    std::scoped_lock lock(mutex_);
                    if (closing_) return;
                }
                std::this_thread::sleep_for(kAcceptAgain);
                continue;
            }
            if (!fromPlayer(peer.address)) {
                platform::closeSocket(client);
                continue;
            }
            std::vector<std::thread::id> served;
            {
                std::scoped_lock lock(mutex_);
                if (closing_) {
                    platform::closeSocket(client);
                    return;
                }
                clients_.push_back(client);
                served.swap(served_);
            }
            std::erase_if(connections_, [&](std::thread& connection) {
                if (std::ranges::find(served, connection.get_id()) == served.end()) return false;
                connection.join();
                return true;
            });
            connections_.emplace_back([this, client] { serve(client); });
        }
    }

    _Requires_lock_held_(mutex_) std::optional<StreamTrack> nextTrack() const {
        return sourceEnded_ && carry_.empty() ? std::nullopt : source_->nextStreamTrack();
    }

    // Tells the player what follows once that track has data: a player opens the URL at once, and one that finds nothing
    // to read gives up on it and reopens it at the change, with a gap (the DMP-A6 does).
    void announceNext() {
        std::unique_lock lock(mutex_);
        if (closing_ || released_ || !gapless() || !started_ || !source_) return;
        const auto next = nextTrack();
        // A next track the Engine took back, or put another in place of, goes with its body. The Engine can do so only
        // before rendering any of it, and the player hears of a body only once it has data, so it never heard of this one.
        if (bodies_.size() > 1 && bodies_.back().withoutSound() && (!next || next->sequence != bodies_.back().track.sequence)) {
            bodies_.pop_back();
            queuedNext_ = 0;
        }
        if (next && next->sequence != queuedNext_) {
            const StreamTrack& track = *next;
            lock.unlock();
            const TrackDetails details = detailsOf(track.file);
            lock.lock();
            if (closing_ || released_ || !source_) return;
            // Taken back or replaced meanwhile: the next pass sees what is queued now.
            const auto still = nextTrack();
            if (!still || still->sequence != track.sequence) return;
            queuedNext_ = track.sequence;
            bodies_.push_back(makeBody(track, details));
        }
        if (bodies_.size() < 2 || !bodies_.front().complete || bodies_[1].withoutSound() || bodies_[1].id == announcedBody_ ||
            !mayRender())
            return;
        announcedBody_ = bodies_[1].id;
        const std::string uri = bodies_[1].uri, didl = bodies_[1].didl;
        lock.unlock();
        if (!link_->loadNext(uri, didl)) log::warn("network player %s refused the next track", player_->name().c_str());
    }

    // The player finished a track before it heard of the next, as with a very short one: it starts that one like any other.
    void startLateNext() {
        std::string uri, didl;
        {
            std::scoped_lock lock(mutex_);
            if (closing_ || released_ || !started_ || !playing_ || !link_->stopped() || bodies_.size() < 2 ||
                !bodies_.front().complete || bodies_[1].withoutSound())
                return;
            if (!link_->played() && Clock::now() - askedToPlay_ < options_.startLimit) return;
            framesFinished_ += bodies_.front().framesWritten;
            bodies_.pop_front();
            highestMs_ = 0;
            changedAt_ = Clock::now();
            uri = bodies_.front().uri;
            didl = bodies_.front().didl;
        }
        if (link_->load(uri, didl) == LoadOutcome::Loaded) {
            {
                std::scoped_lock lock(mutex_);
                askedToPlay_ = Clock::now();
            }
            if (link_->play()) return;
        }
        log::warn("network player %s refused the next track", player_->name().c_str());
    }

    // Renders on once every track is sent, for the Engine to reach its end or its next track.
    void announceLoop() {
        for (;;) {
            bool sent = false;
            {
                std::unique_lock lock(mutex_);
                const auto due = Clock::now() + milliseconds(50);
                while (!closing_)
                    if (moved_.wait_until(lock, due) == std::cv_status::timeout) break;
                if (closing_) return;
                sent = !bodies_.empty() && bodies_.front().complete &&
                       std::ranges::all_of(bodies_, [](const Body& body) { return body.complete || body.withoutSound(); });
            }
            followChangeOfTrack();
            announceNext();
            startLateNext();
            checkStarted();
            if (sent) produce();
        }
    }

    _Requires_lock_held_(mutex_) uint64_t positionInFile(const Body& body, uint64_t positionMs) const {
        const uint32_t rate = std::max(format_.sampleRate, 1U);
        const uint64_t leadMs = body.track.leadFrames * 1000 / rate;
        return (positionMs > leadMs ? positionMs - leadMs : 0) + body.track.startFrame * 1000 / rate;
    }

    void forget(platform::Socket client) {
        std::scoped_lock lock(mutex_);
        if (std::erase(clients_, client)) platform::closeSocket(client);
        served_.push_back(std::this_thread::get_id());
    }

    static bool sendAll(platform::Socket client, const char* data, size_t size) {
        for (size_t sent = 0; sent < size;) {
            const int n = platform::sendSome(client, {data + sent, std::min<size_t>(size - sent, 1U << 20)});
            if (n <= 0) return false;
            sent += size_t(n);
        }
        return true;
    }

    void serve(platform::Socket client) {
        platform::sendWithoutDelay(client);
        // A connection that sends no request ends, rather than hold its thread.
        platform::setReceiveTimeout(client, options_.requestTimeout);
        std::string request;
        char buffer[4096];
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < sizeof(buffer) * 4) {
            const int read = platform::receiveSome(client, buffer, sizeof(buffer));
            if (read <= 0) break;
            request.append(buffer, size_t(read));
        }
        answer(client, request);
        forget(client);
    }

    void answer(platform::Socket client, const std::string& request) {
        const auto space = request.find(' ');
        if (space == std::string::npos) return;
        log::info("network player asks: %s", request.substr(0, request.find("\r\n")).c_str());
        const std::string method = request.substr(0, space);
        const std::string path = request.substr(space + 1, request.find(' ', space + 1) - space - 1);
        const bool head = method == "HEAD";
        if (method != "GET" && !head) return respond(client, "405 Method Not Allowed");
        unsigned generation = 0, id = 0;
        const char kind = path.size() > 3 && path[0] == '/' && path[2] == '/' ? path[1] : 0;
        const char* const pathEnd = path.data() + path.size();
        const auto readGeneration = std::from_chars(path.data() + 3, pathEnd, generation);
        if (kind == 0 || readGeneration.ec != std::errc{} || readGeneration.ptr == pathEnd || *readGeneration.ptr != '/' ||
            std::from_chars(readGeneration.ptr + 1, pathEnd, id).ec != std::errc{})
            return respond(client, "404 Not Found");
        std::unique_lock lock(mutex_);
        if (generation != generation_ || closing_) {
            lock.unlock();
            return respond(client, "404 Not Found");
        }
        Body* body = find(id);
        if (!body) {
            lock.unlock();
            return respond(client, "404 Not Found");
        }
        if (kind == 'c') {
            const std::string cover = body->coverJpeg;
            lock.unlock();
            const std::string reply =
                "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: " + std::to_string(cover.size()) +
                "\r\nConnection: close\r\n\r\n";
            sendAll(client, reply.data(), reply.size());
            if (!head) sendAll(client, cover.data(), cover.size());
            return;
        }
        uint64_t start = 0;
        std::optional<uint64_t> end;
        const bool ranged = rangeOf(request, start, end);
        const uint64_t total = body->totalBytes;
        // Past what its header holds, a WAV stream says its data is 0xFFFFFFFF bytes: a player looking for a chunk after
        // them, at their end or after their pad byte, as the Chord Poly does, finds the end of the stream as with any other.
        constexpr uint64_t kDeclaredEnd = kWavHeader + 0xFFFFFFFFULL;
        const bool headerEnd =
            body->extension == "wav" && total > kDeclaredEnd && (start == kDeclaredEnd || start == kDeclaredEnd + 1);
        if ((start >= total && total) || headerEnd || (end && *end < start)) {
            lock.unlock();
            return respond(client, "416 Range Not Satisfiable");
        }
        // A DSF's metadata, which HQPlayer reads from its end before it plays the samples.
        const uint64_t metadataAt = body->metadataAt;
        const bool metadata = metadataAt && start >= metadataAt;
        // Further than the stream has got, or before what it keeps: the player seeked, which restarts the stream there.
        if (!metadata && (start < body->retainedFrom || start > body->produced() + kRetainBytes)) {
            const uint64_t frames = (start > kWavHeader ? start - kWavHeader : 0) / std::max(format_.bytesPerFrame(), 1U);
            const uint64_t positionMs = positionInFile(*body, frames * 1000 / std::max(format_.sampleRate, 1U));
            lock.unlock();
            if (follow_) follow_({PlayerEventKind::Seeked, positionMs});
            return respond(client, "503 Service Unavailable");
        }
        // A player that fetches its track again once it played is kept as full as before it played from then on.
        if (!ranged && !head && body == &bodies_.front() && link_ && link_->played() && link_->positionMs() >= kNearStartMs) {
            refetched_ = body->id;
            filled_ = keepsFull_ = true;
        }
        const uint64_t last = end ? std::min(*end, total - 1) : total - 1;
        std::string reply = ranged ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
        reply += "Content-Type: " + body->contentType + "\r\nContent-Length: " + std::to_string(last - start + 1) +
                 "\r\nAccept-Ranges: bytes\r\ntransferMode.dlna.org: Streaming\r\nConnection: close\r\n";
        if (ranged)
            reply += "Content-Range: bytes " + std::to_string(start) + "-" + std::to_string(last) + "/" + std::to_string(total) +
                     "\r\n";
        reply += "\r\n";
        lock.unlock();
        if (!sendAll(client, reply.data(), reply.size()) || head) return;
        if (metadata) {
            const std::string tag = dsfMetadata();
            sendAll(client, tag.data() + (start - metadataAt), size_t(last - start + 1));
            return;
        }
        stream(client, id, start, last + 1);
    }

    void respond(platform::Socket client, const std::string& status) {
        const std::string reply = "HTTP/1.1 " + status + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        sendAll(client, reply.data(), reply.size());
    }

    static bool rangeOf(const std::string& request, uint64_t& start, std::optional<uint64_t>& end) {
        std::string lowered = request;
        std::ranges::transform(lowered, lowered.begin(), [](unsigned char c) { return char(tolower(c)); });
        const auto at = lowered.find("\r\nrange: bytes=");
        if (at == std::string::npos) return false;
        uint64_t first = 0, last = 0;
        const char* const textEnd = lowered.data() + lowered.size();
        const auto readFirst = std::from_chars(lowered.data() + at + 15, textEnd, first);
        if (readFirst.ec != std::errc{}) return false;
        start = first;
        if (readFirst.ptr != textEnd && *readFirst.ptr == '-' &&
            std::from_chars(readFirst.ptr + 1, textEnd, last).ec == std::errc{})
            end = last;
        return true;
    }

    _Requires_lock_held_(mutex_) Body* find(uint32_t id) {
        const auto found = std::ranges::find(bodies_, id, &Body::id);
        return found == bodies_.end() ? nullptr : &*found;
    }

    void stream(platform::Socket client, uint32_t id, uint64_t from, uint64_t to) {
        std::vector<uint8_t> chunk;
        uint64_t offset = from;
        while (offset < to) {
            std::unique_lock lock(mutex_);
            if (closing_) return;
            Body* body = find(id);
            if (!body) return;
            if (offset < body->produced()) {
                if (offset < body->retainedFrom) return;
                const uint64_t most = std::min<uint64_t>(uint64_t{256} * 1024, to - offset);
                if (const uint64_t silent = body->soundEnd(), after = silent + body->silence; offset >= after) {
                    const auto begin = body->tail.begin() + std::ptrdiff_t(offset - after);
                    chunk.assign(begin, begin + std::ptrdiff_t(std::min<uint64_t>(body->produced() - offset, most)));
                } else if (offset >= silent) {
                    chunk.assign(size_t(std::min(after - offset, most)),
                                 format_.type == SampleType::Dsd8 ? kDsfSilence : uint8_t(0));
                } else {
                    const auto begin = body->retained.begin() + std::ptrdiff_t(offset - body->retainedFrom);
                    chunk.assign(begin, begin + std::ptrdiff_t(std::min(silent - offset, most)));
                }
                lock.unlock();
                if (!sendAll(client, reinterpret_cast<const char*>(chunk.data()), chunk.size())) return;
                offset += chunk.size();
                continue;
            }
            if (body->complete) return; // an unknown length ended here
            lock.unlock();
            if (!produce()) std::this_thread::sleep_for(milliseconds(10));
        }
    }

    void setLoading(bool loading) {
        std::scoped_lock lock(mutex_);
        loading_ = loading;
    }

    // While the player takes its first track, the start of it is there to read: HQPlayer on macOS answers the add of a
    // DSF only once it has read some of its samples.
    _Requires_lock_held_(mutex_) bool mayRender() {
        if (!source_ || ((!started_ || !playing_) && !loading_)) return false;
        const auto now = Clock::now();
        const uint64_t played = allPlayed();
        followLead(played);
        // A player whose position stands still may want more in its buffer before it goes on (a Linkplay module does);
        // once it plays it goes back to the usual lead, unless it fetched its track again (the KECES did when the stream
        // stood still after the 30 s it took).
        const auto patience = reportsPosition_ ? kPatienceOncePlaying : kPatience;
        const bool waiting = playingSince_ != Clock::time_point{} && now - std::max(playingSince_, lastAdvance_) > patience;
        auto ahead = bodies_.size() > 1 ? options_.nextTrackLead : waiting ? options_.aheadBeforePlay : options_.ahead;
        if (filled_) ahead = std::max(ahead, options_.aheadBeforePlay);
        return framesRendered_ < played + uint64_t(ahead.count()) * format_.sampleRate / 1000;
    }

    _Requires_lock_held_(mutex_) void followLead(uint64_t played) {
        if (!started_ || !playing_ || sourceEnded_ || released_ || !played) return;
        const uint64_t lead = framesRendered_ - std::min(framesRendered_, played);
        if (!leadFollowed_ && lead * 2 < uint64_t(options_.ahead.count()) * format_.sampleRate / 1000) return;
        leastAheadFrames_ = std::exchange(leadFollowed_, true) ? std::min(leastAheadFrames_, lead) : lead;
        if (lead >= uint64_t{format_.sampleRate} * kBarelyAheadMs / 1000) {
            barelyAhead_ = false;
        } else if (!std::exchange(barelyAhead_, true)) {
            ++timesBarelyAhead_;
            log::warn("network player %s: the stream is only %.1f s ahead of what the player has played", player_->name().c_str(),
                      double(lead) / format_.sampleRate);
        }
    }

    // The source outlives the renderers: `close` joins them before it clears the source.
    _Requires_lock_held_(mutex_) IRenderSource* renderSource() const { return source_; }

    // Renders a chunk into the track the stream has reached. False when there is nothing to render now.
    bool produce() {
        std::scoped_lock rendering(renderMutex_);
        size_t frames = 0;
        size_t boundary = IRenderSource::kNoBoundary;
        bool ended = false;
        const uint32_t bytesPerFrame = [&] {
            std::scoped_lock lock(mutex_);
            return format_.bytesPerFrame();
        }();
        rendered_.resize(kChunkFrames * bytesPerFrame);
        {
            std::unique_lock lock(mutex_);
            if (closing_ || !source_) return false;
            if (Body* body = producing(); body && !carry_.empty()) {
                write(*body, carry_.data(), carry_.size() / bytesPerFrame);
                carry_.clear();
            }
            // Frames past the last track belong to one queued too late to have a URL yet.
            if ((!carry_.empty() && !producing()) || !mayRender()) return false;
            auto* source = renderSource();
            lock.unlock();
            frames = source->render(rendered_.data(), kChunkFrames);
            boundary = source->boundaryInLastRender();
            ended = source->renderEnded();
        }
        std::scoped_lock lock(mutex_);
        Body* body = producing();
        sourceEnded_ = ended;
        framesRendered_ += frames;
        if (!body) {
            carry_.assign(rendered_.begin(), rendered_.begin() + std::ptrdiff_t(frames * bytesPerFrame));
            return frames != 0;
        }
        if (boundary != IRenderSource::kNoBoundary && boundary <= frames) {
            write(*body, rendered_.data(), boundary);
            finish(*body);
            body->rendered = true;
            carry_.assign(rendered_.begin() + std::ptrdiff_t(boundary * bytesPerFrame),
                          rendered_.begin() + std::ptrdiff_t(frames * bytesPerFrame));
        } else if (frames) {
            write(*body, rendered_.data(), frames);
        }
        if (ended && !frames && (body == &bodies_.front() || !body->withoutSound())) {
            finish(*body);
            body->rendered = true;
        }
        return frames != 0;
    }

    // The body of the track the source renders: one complete at its told length takes the rest of its track, dropped.
    _Requires_lock_held_(mutex_) Body* producing() {
        const auto found = std::ranges::find_if(bodies_, [](const Body& b) { return !b.rendered; });
        return found == bodies_.end() ? nullptr : &*found;
    }

    _Requires_lock_held_(mutex_) void write(Body& body, const uint8_t* data, size_t frames) {
        if (body.lengthKnown && body.framesWritten + frames > body.totalFrames) {
            const auto kept = size_t(body.totalFrames - body.framesWritten);
            framesFinished_ += frames - kept; // never to be played
            frames = kept;
        }
        const size_t bytes = frames * format_.bytesPerFrame();
        if (format_.type == SampleType::Dsd8) {
            for (size_t i = 0; i < frames; ++i) {
                body.dsfLeft.push_back(reverseBits(data[i * 2]));
                body.dsfRight.push_back(reverseBits(data[i * 2 + 1]));
                if (body.dsfLeft.size() == kDsfBlock) flushDsf(body);
            }
        } else if (body.extension == "pcm") {
            const size_t width = audio::bytesPerSample(format_.type);
            const size_t at = body.retained.size();
            body.retained.resize(at + bytes);
            for (size_t i = 0; i < bytes; i += width)
                std::reverse_copy(data + i, data + i + width, body.retained.begin() + std::ptrdiff_t(at + i));
        } else {
            body.retained.insert(body.retained.end(), data, data + bytes);
        }
        body.framesWritten += frames;
        if (body.lengthKnown && body.framesWritten == body.totalFrames) finish(body);
        trim(body);
        moved_.notify_all();
    }

    static void flushDsf(Body& body) {
        if (body.dsfLeft.empty()) return;
        body.dsfLeft.resize(kDsfBlock);
        body.dsfRight.resize(kDsfBlock);
        body.retained.insert(body.retained.end(), body.dsfLeft.begin(), body.dsfLeft.end());
        body.retained.insert(body.retained.end(), body.dsfRight.begin(), body.dsfRight.end());
        body.dsfLeft.clear();
        body.dsfRight.clear();
    }

    // What is missing of a length that was only estimated is silence, as the player was told the length. Zeros are not
    // silence in DSD.
    _Requires_lock_held_(mutex_) void finish(Body& body) {
        if (body.complete) return;
        if (body.lengthKnown && format_.type == SampleType::Dsd8 && body.framesWritten < body.totalFrames) {
            log::info("network player: %s ended %llu frames short of its length", utf8Of(body.track.file).c_str(),
                      static_cast<unsigned long long>(body.totalFrames - body.framesWritten));
            if (!body.dsfLeft.empty()) {
                body.dsfLeft.resize(kDsfBlock, kDsfSilence);
                body.dsfRight.resize(kDsfBlock, kDsfSilence);
            }
        }
        flushDsf(body);
        if (body.metadataAt) {
            body.silence = body.metadataAt - std::min(body.metadataAt, body.produced());
            body.tail = dsfMetadata();
        }
        if (body.lengthKnown && body.produced() < body.totalBytes) {
            log::info("network player: %s ended %llu bytes short of its length", utf8Of(body.track.file).c_str(),
                      static_cast<unsigned long long>(body.totalBytes - body.produced()));
            body.silence = body.totalBytes - body.produced();
        }
        if (!body.lengthKnown) body.totalBytes = body.produced();
        body.complete = true;
        moved_.notify_all();
    }

    static void trim(Body& body) {
        if (body.retained.size() <= 2 * kRetainBytes) return;
        const size_t drop = body.retained.size() - kRetainBytes;
        body.retained.erase(body.retained.begin(), body.retained.begin() + std::ptrdiff_t(drop));
        body.retainedFrom += drop;
    }

    platform::SocketsInUse sockets_;
    std::unique_ptr<StreamPlayer> player_;
    std::function<TrackDetails(const std::filesystem::path&)> details_;
    std::function<void(const PlayerEvent&)> follow_;
    NetworkOutputOptions options_;
    upnp::PlayerFormats formats_;
    bool gapless_ = false;
    bool formatsRead_ = false, gaplessRead_ = false;
    std::chrono::steady_clock::time_point askAgainAt_; // for what the player could not tell
    std::unique_ptr<PlayerControl> link_;

    platform::Socket listener_ = platform::kNoSocket;
    std::string base_;
    std::vector<std::string> hosts_;     // the player's, set before the accept loop runs
    std::set<std::string> refusedHosts_; // told in the log once each; the accept loop's own
    std::thread acceptor_, announcer_;
    std::vector<std::thread> connections_;
    mutable std::mutex mutex_;
    std::condition_variable moved_;
    _Guarded_by_(mutex_) std::vector<platform::Socket> clients_;
    _Guarded_by_(mutex_) std::vector<std::thread::id> served_; // connections done, for acceptLoop to join
    _Guarded_by_(mutex_) DeviceFormat format_ {};
    _Guarded_by_(mutex_) IRenderSource* source_ = nullptr;
    _Guarded_by_(mutex_) std::deque<Body> bodies_;
    _Guarded_by_(mutex_) std::vector<uint8_t> carry_; // frames past a boundary, for the track that has no body yet
    _Guarded_by_(mutex_) bool sourceEnded_ = false;
    _Guarded_by_(mutex_) uint32_t generation_ = 0;
    _Guarded_by_(mutex_) uint32_t nextId_ = 0;
    _Guarded_by_(mutex_) uint64_t queuedNext_ = 0;
    _Guarded_by_(mutex_) uint32_t announcedBody_ = 0;
    _Guarded_by_(mutex_) uint64_t framesRendered_ = 0;
    _Guarded_by_(mutex_) uint64_t framesFinished_ = 0;
    _Guarded_by_(mutex_) bool started_ = false;
    _Guarded_by_(mutex_) bool playing_ = false;
    _Guarded_by_(mutex_) bool loading_ = false;
    _Guarded_by_(mutex_) bool closing_ = false;
    _Guarded_by_(mutex_) bool released_ = false;
    _Guarded_by_(mutex_) Clock::time_point playingSince_;
    _Guarded_by_(mutex_) Clock::time_point pausedAt_; // while paused, since when
    _Guarded_by_(mutex_) Clock::duration pausedFor_ {};
    _Guarded_by_(mutex_) Clock::time_point askedToPlay_;
    _Guarded_by_(mutex_) mutable uint64_t highestMs_ = 0; // of the track playing
    _Guarded_by_(mutex_) mutable bool reportsPosition_ = false;
    _Guarded_by_(mutex_) Clock::time_point changedAt_;
    _Guarded_by_(mutex_) bool followedChange_ = false;       // the last change of track was seen by the position first
    _Guarded_by_(mutex_) bool filled_ = false;               // kept `aheadBeforePlay` ahead while it plays
    _Guarded_by_(mutex_) bool keepsFull_ = false;            // it fetched a track again: every stream from then on is kept full
    _Guarded_by_(mutex_) std::optional<uint32_t> refetched_; // the track the player fetched again from its start
    _Guarded_by_(mutex_) bool leadFollowed_ = false;
    _Guarded_by_(mutex_) bool barelyAhead_ = false;
    _Guarded_by_(mutex_) uint32_t timesBarelyAhead_ = 0;
    _Guarded_by_(mutex_) uint64_t leastAheadFrames_ = 0;
    _Guarded_by_(mutex_) mutable uint64_t lastReported_ = 0;
    _Guarded_by_(mutex_) mutable uint64_t clockMs_ = 0;
    _Guarded_by_(mutex_) mutable Clock::time_point clockAt_;
    _Guarded_by_(mutex_) mutable Clock::time_point lastAdvance_;

    std::mutex renderMutex_; // one renderer at a time; taken before mutex_
    _Guarded_by_(renderMutex_) std::vector<uint8_t> rendered_;
};

} // namespace

std::unique_ptr<audio::IOutput> createNetworkOutput(upnp::PlayerDescription player,
                                                    std::function<TrackDetails(const std::filesystem::path&)> details,
                                                    std::function<void(const PlayerEvent&)> follow,
                                                    NetworkOutputOptions options) {
    return createStreamOutput(std::make_unique<UpnpStreamPlayer>(std::move(player), options.link), std::move(details),
                              std::move(follow), options);
}

std::unique_ptr<audio::IOutput> createStreamOutput(std::unique_ptr<StreamPlayer> player,
                                                   std::function<TrackDetails(const std::filesystem::path&)> details,
                                                   std::function<void(const PlayerEvent&)> follow, NetworkOutputOptions options) {
    return std::make_unique<NetworkOutput>(std::move(player), std::move(details), std::move(follow), options);
}

} // namespace camel::server
