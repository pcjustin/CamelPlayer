// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Network/PlayerLink.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "Common/util/Log.h"

namespace camel::server {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using Values = std::map<std::string, std::string>;

constexpr uint64_t kSeekMarginMs = 2000; // polls and events lag, so a smaller jump is not a seek
constexpr auto kTick = milliseconds(25);
constexpr auto kSettling = milliseconds(3000); // a player can still report the old track this long after a new one
// A course this long that moved half as fast again as the clock, and this much more, runs ahead of what is played.
constexpr uint64_t kRunSpanMs = 1500, kRunMarginMs = 3000;

std::optional<TransportState> stateFrom(const std::string& text) {
    if (text == "PLAYING" || text == "Playing") return TransportState::Playing;
    if (text == "PAUSED_PLAYBACK" || text == "Paused") return TransportState::Paused;
    if (text == "STOPPED" || text == "NO_MEDIA_PRESENT" || text == "Stopped") return TransportState::Stopped;
    return std::nullopt; // TRANSITIONING, Buffering: nothing to follow yet
}

uint64_t number(std::string_view text) {
    uint64_t value = 0;
    std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
}

std::string find(const Values& values, const char* name) {
    const auto found = values.find(name);
    return found == values.end() ? std::string() : found->second;
}

} // namespace

void PlayerFollower::expect(ExpectedTracks tracks) {
    expected_ = std::move(tracks);
    left_.clear();
    justLeft_.clear();
    ended_ = false;
    forgetPosition();
}

void PlayerFollower::expectLoaded(ExpectedTracks tracks, milliseconds now) {
    expect(std::move(tracks));
    settledAt_ = now + kSettling;
}

void PlayerFollower::expectNext(std::string track) {
    expected_.next = std::move(track);
}

void PlayerFollower::advance() {
    left_ = expected_.current;
    expected_ = {expected_.next, {}, {}};
    forgetPosition();
}

void PlayerFollower::followTrack(const std::string& track, milliseconds now, std::vector<PlayerEvent>& events) {
    if (expected_.current.empty() || track == expected_.current || track == left_) return;
    if (track == justLeft_ && now < leftUntil_) return;
    if (track.empty()) return; // a stopped player has none, which its state reports
    justLeft_ = expected_.current;
    leftUntil_ = now + kSettling;
    if (track == expected_.next) {
        expected_ = {expected_.next, {}, expected_.current};
        events.push_back({PlayerEventKind::NextTrack});
    } else if (track == expected_.previous) {
        expected_ = {expected_.previous, expected_.current, {}};
        events.push_back({PlayerEventKind::PreviousTrack});
    } else {
        ended_ = true;
        events.push_back({PlayerEventKind::TakenOver});
        return;
    }
    forgetPosition();
}

// RelTime has whole seconds and a report can come late: one off the course is a seek only once the next bears it out,
// and one the report before the last foresaw is on course, the last having come late.
void PlayerFollower::followPosition(const Report& report, std::vector<PlayerEvent>& events) {
    if (!position_ || report.at < settledAt_) {
        position_ = report;
        before_.reset();
        jump_.reset();
    } else if (foresaw(jump_, report)) {
        events.push_back({PlayerEventKind::Seeked, report.positionMs});
        before_ = jump_;
        position_ = run_ = report;
        jump_.reset();
        return;
    } else {
        if (foresaw(position_, report))
            before_ = position_;
        else if (!foresaw(before_, report)) {
            jump_ = report;
            return;
        }
        position_ = report;
        jump_.reset();
    }
    if (ranAhead(report)) {
        ended_ = true;
        events.push_back({PlayerEventKind::RunsAhead});
    }
}

// A player in a broken state can play its stream several times too fast, its position moving with it (the DMP-A6 did
// with 24-bit streams until it was reset).
bool PlayerFollower::ranAhead(const Report& report) {
    if (state_ != TransportState::Playing) {
        run_.reset();
        return false;
    }
    if (!run_ || report.positionMs < run_->positionMs) {
        run_ = report;
        return false;
    }
    const auto span = uint64_t((report.at - run_->at).count());
    return span >= kRunSpanMs && report.positionMs - run_->positionMs > span * 3 / 2 + kRunMarginMs;
}

bool PlayerFollower::foresaw(const std::optional<Report>& from, const Report& report) const {
    if (!from) return false;
    const auto elapsed = state_ == TransportState::Playing ? uint64_t((report.at - from->at).count()) : uint64_t{0};
    const uint64_t predicted = from->positionMs + elapsed;
    return (report.positionMs > predicted ? report.positionMs - predicted : predicted - report.positionMs) <= kSeekMarginMs;
}

void PlayerFollower::forgetPosition() {
    position_.reset();
    before_.reset();
    jump_.reset();
    run_.reset();
}

std::vector<PlayerEvent> PlayerFollower::observe(const PlayerObservation& observation, milliseconds now) {
    std::vector<PlayerEvent> events;
    if (ended_) return events;
    if (observation.otherSource && now >= settledAt_) {
        ended_ = true;
        events.push_back({PlayerEventKind::TakenOver});
        return events;
    }
    if (observation.track && (now >= settledAt_ || *observation.track == expected_.next)) {
        followTrack(*observation.track, now, events);
        if (ended_) return events;
    }
    if (observation.state && observation.state != state_) {
        const bool first = !state_;
        state_ = observation.state;
        run_.reset();
        if (!first || *state_ != TransportState::Stopped)
            events.push_back({*state_ == TransportState::Playing  ? PlayerEventKind::Playing
                              : *state_ == TransportState::Paused ? PlayerEventKind::Paused
                                                                  : PlayerEventKind::Stopped});
    }
    if (observation.positionMs) {
        if (state_ == TransportState::Stopped)
            forgetPosition(); // a stopped Linkplay reports the track's length as its position
        else
            followPosition({*observation.positionMs, now}, events);
    }
    return events;
}

std::vector<PlayerEvent> PlayerFollower::lost() {
    if (ended_) return {};
    ended_ = true;
    return {{PlayerEventKind::Lost}};
}

struct PlayerLink::Impl {
    upnp::PlayerDescription player;
    std::function<void(const PlayerEvent&)> onEvent;
    LinkOptions options;
    PlayerEvents events;
    std::atomic<bool> stopping = false, lost = false;
    std::mutex mutex; // the follower and the source
    PlayerFollower follower;
    std::optional<std::string> ownSource, seenSource;
    std::optional<std::string> leftSource; // OpenHome: where a load moved the player from, until it reports its own
    std::string currentId;                 // OpenHome: the playlist entry playing
    std::atomic<uint64_t> lastPositionMs = 0;
    std::atomic<bool> lastStopped = false, lastPlaying = false, lastIdle = false, sawPlaying = false;
    Clock::time_point started = Clock::now();
    std::thread working;

    milliseconds now() const { return std::chrono::duration_cast<milliseconds>(Clock::now() - started); }

    Impl(upnp::PlayerDescription description, std::function<void(const PlayerEvent&)> handler, LinkOptions linkOptions)
        : player(std::move(description)), onEvent(std::move(handler)), options(linkOptions),
          events(player, subscribedKinds(), options) {
        working = std::thread([this] { work(); });
    }

    ~Impl() {
        stopping = true;
        working.join();
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    std::vector<std::string> subscribedKinds() const {
        if (player.protocol == upnp::PlayerProtocol::OpenHome) return {"Product", "Playlist", "Time"};
        return {"AVTransport"};
    }

    void report(const std::vector<PlayerEvent>& happened) {
        for (const auto& event : happened) onEvent(event);
    }

    void observe(const PlayerObservation& observation) {
        if (observation.state) {
            lastPlaying = *observation.state == TransportState::Playing;
            if (lastPlaying) sawPlaying = true;
            lastStopped = sawPlaying && *observation.state == TransportState::Stopped; // not the moment before it starts
        }
        // Until it plays, a player reports the position of what it played before.
        if (observation.positionMs && sawPlaying && !lastStopped) lastPositionMs = *observation.positionMs;
        std::vector<PlayerEvent> happened;
        {
            std::scoped_lock lock(mutex);
            happened = follower.observe(observation, now());
        }
        // An event that names the next track says nothing of the position, which still is the last track's.
        if (!observation.positionMs &&
            std::ranges::any_of(happened, [](const PlayerEvent& event) { return event.kind == PlayerEventKind::NextTrack; }))
            lastPositionMs = 0;
        report(happened);
    }

    // A player still starting reports TRANSITIONING or Buffering, which is not idle.
    std::optional<TransportState> stateOf(const std::string& text) {
        if (text.empty()) return std::nullopt;
        const auto state = stateFrom(text);
        lastIdle = state == TransportState::Stopped;
        return state;
    }

    PlayerObservation fromAvTransport(const Values& values) {
        PlayerObservation seen;
        seen.state = stateOf(find(values, "TransportState"));
        for (const char* name : {"CurrentTrackURI", "AVTransportURI"})
            if (values.contains(name)) {
                seen.track = find(values, name);
                break;
            }
        if (const auto time = find(values, "RelativeTimePosition"); !time.empty()) seen.positionMs = upnp::parseDuration(time);
        return seen;
    }

    // OpenHome tells a takeover by the player's source changing away from the one the playlist was on. The source a load
    // moved the player from, reported late, is where it was, not a takeover, until the player reports its own.
    _Requires_lock_held_(mutex) bool onOtherSource(const std::string& source) {
        seenSource = source;
        if (!ownSource) ownSource = source;
        if (source == *ownSource) {
            leftSource.reset();
            return false;
        }
        return source != leftSource;
    }

    PlayerObservation fromOpenHome(const Values& values) {
        PlayerObservation seen;
        seen.state = stateOf(find(values, "TransportState"));
        if (values.contains("Id")) seen.track = find(values, "Id");
        if (const auto seconds = find(values, "Seconds"); !seconds.empty()) seen.positionMs = number(seconds) * 1000;
        if (const auto source = find(values, "SourceIndex"); !source.empty()) {
            std::scoped_lock lock(mutex);
            seen.otherSource = onOtherSource(source);
        }
        return seen;
    }

    void handle(const PlayerEvents::Notification& notification) {
        const auto values = upnp::parsePropertySet(notification.body);
        if (player.protocol == upnp::PlayerProtocol::OpenHome) {
            observe(fromOpenHome(values));
            return;
        }
        if (const auto change = find(values, "LastChange"); !change.empty())
            observe(fromAvTransport(upnp::parseLastChange(change)));
    }

    upnp::SoapReply call(const char* kind, const char* action,
                         const std::vector<std::pair<std::string, std::string>>& arguments) {
        const auto* service = player.service(kind);
        if (!service) return {};
        return upnp::call(*service, action, arguments, options.requestTimeoutMs);
    }

    bool attempt(const char* kind, const char* action, const std::vector<std::pair<std::string, std::string>>& arguments) {
        try {
            return call(kind, action, arguments).ok;
        } catch (const std::exception& e) {
            log::warn("network player %s: %s", action, e.what());
            return false;
        }
    }

    // OpenHome: the index of the player's Playlist source, which the playlist moves it to as it is played.
    std::optional<std::string> playlistSource() {
        const auto reply = call("Product", "SourceXml", {});
        const auto list = reply.ok ? upnp::parseXml(find(reply.values, "Value")) : std::nullopt;
        if (!list) return std::nullopt;
        size_t index = 0;
        for (const auto& source : list->children)
            if (source.name == "Source") {
                if (source.childText("Type") == "Playlist") return std::to_string(index);
                ++index;
            }
        return std::nullopt;
    }

    // Throws when the player does not answer.
    void poll() {
        PlayerObservation seen;
        if (player.protocol == upnp::PlayerProtocol::OpenHome) {
            const auto state = call("Playlist", "TransportState", {});
            if (!state.ok) throw std::runtime_error("the player refused a state request");
            seen.state = stateOf(find(state.values, "Value"));
            const auto id = call("Playlist", "Id", {});
            if (id.ok) seen.track = find(id.values, "Value");
            const auto time = call("Time", "Time", {});
            if (time.ok) seen.positionMs = number(find(time.values, "Seconds")) * 1000;
            const auto source = call("Product", "SourceIndex", {});
            if (source.ok) {
                std::scoped_lock lock(mutex);
                seen.otherSource = onOtherSource(find(source.values, "Value"));
            }
        } else {
            const std::vector<std::pair<std::string, std::string>> instance{{"InstanceID", "0"}};
            const auto state = call("AVTransport", "GetTransportInfo", instance);
            if (!state.ok) throw std::runtime_error("the player refused a state request");
            seen.state = stateOf(find(state.values, "CurrentTransportState"));
            const auto position = call("AVTransport", "GetPositionInfo", instance);
            if (position.ok) {
                seen.track = find(position.values, "TrackURI");
                seen.positionMs = upnp::parseDuration(find(position.values, "RelTime"));
            }
        }
        observe(seen);
    }

    void work() {
        int failures = 0;
        auto nextPoll = Clock::now();
        while (!stopping) {
            for (const auto& notification : events.take()) handle(notification);
            // A renewal refused says nothing of whether the player answers; the polls tell that.
            try {
                events.renewDue();
            } catch (const std::exception& e) {
                log::info("network player %s: %s", player.name.c_str(), e.what());
            }
            try {
                if (Clock::now() >= nextPoll) {
                    nextPoll = Clock::now() + options.pollInterval;
                    poll();
                    failures = 0;
                }
            } catch (const std::exception& e) {
                log::info("network player %s: %s", player.name.c_str(), e.what());
                lastIdle = false; // a player that does not answer says nothing of whether it started
                if (++failures >= options.failuresUntilLost) {
                    std::vector<PlayerEvent> happened;
                    {
                        std::scoped_lock lock(mutex);
                        happened = follower.lost();
                    }
                    report(happened);
                    lost = true;
                    return;
                }
            }
            std::this_thread::sleep_for(kTick);
        }
    }
};

PlayerLink::PlayerLink(upnp::PlayerDescription player, std::function<void(const PlayerEvent&)> onEvent, LinkOptions options)
    : impl_(std::make_unique<Impl>(std::move(player), std::move(onEvent), options)) {}

PlayerLink::~PlayerLink() = default;

void PlayerLink::expect(ExpectedTracks tracks) {
    std::scoped_lock lock(impl_->mutex);
    impl_->follower.expect(std::move(tracks));
    impl_->ownSource = impl_->seenSource;
    impl_->leftSource.reset();
}

LoadOutcome PlayerLink::load(const std::string& uri, const std::string& metadata) {
    auto& link = *impl_;
    link.lastPositionMs = 0;
    link.lastStopped = false; // what the player reports next is about the new track
    link.lastPlaying = false;
    link.lastIdle = false;
    link.sawPlaying = false;
    // A request that throws went unanswered; one answered with a fault was refused.
    try {
        if (link.player.protocol == upnp::PlayerProtocol::OpenHome) {
            // Selecting the entry makes the playlist the player's source, which it reports at once: its index is known first.
            const auto playlist = link.playlistSource();
            {
                std::scoped_lock lock(link.mutex);
                link.ownSource = playlist ? playlist : link.seenSource;
                link.leftSource = link.seenSource != link.ownSource ? link.seenSource : std::nullopt;
            }
            if (!link.call("Playlist", "DeleteAll", {}).ok) return LoadOutcome::Refused;
            const auto inserted = link.call("Playlist", "Insert", {{"AfterId", "0"}, {"Uri", uri}, {"Metadata", metadata}});
            const auto id = inserted.values.find("NewId");
            if (!inserted.ok || id == inserted.values.end() || !link.call("Playlist", "SeekId", {{"Value", id->second}}).ok)
                return LoadOutcome::Refused;
            link.currentId = id->second;
            std::scoped_lock lock(link.mutex);
            link.follower.expectLoaded({id->second, {}, {}}, link.now());
            return LoadOutcome::Loaded;
        }
        if (!link.call("AVTransport", "SetAVTransportURI",
                       {{"InstanceID", "0"}, {"CurrentURI", uri}, {"CurrentURIMetaData", metadata}})
                 .ok)
            return LoadOutcome::Refused;
    } catch (const std::exception& e) {
        log::warn("network player load: %s", e.what());
        return LoadOutcome::NotAnswered;
    }
    std::scoped_lock lock(link.mutex);
    link.follower.expectLoaded({uri, {}, {}}, link.now());
    return LoadOutcome::Loaded;
}

bool PlayerLink::loadNext(const std::string& uri, const std::string& metadata) {
    auto& link = *impl_;
    std::string track = uri;
    if (link.player.protocol == upnp::PlayerProtocol::OpenHome) {
        try {
            const auto inserted =
                link.call("Playlist", "Insert", {{"AfterId", link.currentId}, {"Uri", uri}, {"Metadata", metadata}});
            const auto id = inserted.values.find("NewId");
            if (!inserted.ok || id == inserted.values.end()) return false;
            track = id->second;
            link.currentId = track;
        } catch (const std::exception& e) {
            log::warn("network player Insert: %s", e.what());
            return false;
        }
    } else if (!link.attempt("AVTransport", "SetNextAVTransportURI",
                             {{"InstanceID", "0"}, {"NextURI", uri}, {"NextURIMetaData", metadata}})) {
        return false;
    }
    std::scoped_lock lock(link.mutex);
    link.follower.expectNext(track);
    return true;
}

bool PlayerLink::lost() const {
    return impl_->lost;
}

bool PlayerLink::play() {
    if (impl_->player.protocol == upnp::PlayerProtocol::OpenHome) return impl_->attempt("Playlist", "Play", {});
    return impl_->attempt("AVTransport", "Play", {{"InstanceID", "0"}, {"Speed", "1"}});
}

bool PlayerLink::pause() {
    if (impl_->player.protocol == upnp::PlayerProtocol::OpenHome) return impl_->attempt("Playlist", "Pause", {});
    return impl_->attempt("AVTransport", "Pause", {{"InstanceID", "0"}});
}

bool PlayerLink::stop() {
    if (impl_->player.protocol == upnp::PlayerProtocol::OpenHome) return impl_->attempt("Playlist", "Stop", {});
    return impl_->attempt("AVTransport", "Stop", {{"InstanceID", "0"}});
}

void PlayerLink::advance() {
    std::scoped_lock lock(impl_->mutex);
    impl_->follower.advance();
}

uint64_t PlayerLink::positionMs() const {
    return impl_->lastPositionMs;
}

bool PlayerLink::stopped() const {
    return impl_->lastStopped;
}

bool PlayerLink::playing() const {
    return impl_->lastPlaying;
}

bool PlayerLink::idle() const {
    return impl_->lastIdle;
}

bool PlayerLink::played() const {
    return impl_->sawPlaying;
}

} // namespace camel::server
