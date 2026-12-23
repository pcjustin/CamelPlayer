// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

#include "Server/Playback/QueuePolicy.h"
#include "TestUtil.h"

using namespace camel::server;

namespace {

// Entry IDs are nonzero, so 0 stands for "no position".
uint64_t id(const std::optional<QueuePosition>& position) {
    return position ? position->entryId : 0;
}

} // namespace

TEST(QueuePolicyTest, PreviousRestartsAfterThreeSecondsAndOtherwiseUsesHistory) {
    QueuePolicy queue(1);
    queue.replace({1, 2, 3});
    queue.select(1);
    queue.select(2);
    queue.select(3);
    EXPECT_EQ(id(queue.previous(3'000, 1'000)), 2u);
    EXPECT_EQ(id(queue.previous(3'001, 1'000)), 2u);
    EXPECT_EQ(id(queue.previous(2'999, 1'000)), 1u);
}

TEST(QueuePolicyTest, RepeatOneAppliesOnlyToNaturalCompletion) {
    QueuePolicy queue(1);
    queue.replace({1, 2});
    queue.setRepeat(RepeatMode::One);
    queue.select(1);
    EXPECT_EQ(id(queue.next(true)), 1u);
    EXPECT_EQ(id(queue.next(false)), 2u);
}

TEST(QueuePolicyTest, RepeatAllSkipsFailuresAndExhaustsAfterOneFailedRound) {
    QueuePolicy queue(1);
    queue.replace({1, 2, 3});
    queue.setRepeat(RepeatMode::All);
    queue.select(1);
    queue.markFailed(2);
    EXPECT_EQ(id(queue.next(true)), 3u);
    queue.markFailed(3);
    queue.markFailed(1);
    EXPECT_FALSE(queue.next(true));
}

TEST(QueuePolicyTest, ReorderInvalidatesPreparedPositionAndRejectsMalformedOrder) {
    QueuePolicy queue(1);
    queue.replace({1, 2, 3});
    const auto prepared = queue.select(1);
    EXPECT_TRUE(queue.isCurrent(prepared));
    EXPECT_THROW(queue.reorder({1, 1, 3}), std::invalid_argument);
    EXPECT_THROW(queue.reorder({1, 2, 4}), std::invalid_argument);
    EXPECT_GT(queue.reorder({1, 3, 2}), prepared.revision);
    EXPECT_FALSE(queue.isCurrent(prepared));
    EXPECT_EQ(id(queue.next(false)), 3u);
}

TEST(QueuePolicyTest, RepeatAllWithOneEligibleEntryRepeatsIt) {
    QueuePolicy queue(1);
    queue.replace({1, 2, 3});
    queue.setRepeat(RepeatMode::All);
    queue.select(1);
    queue.markFailed(2);
    queue.markFailed(3);
    EXPECT_EQ(id(queue.next(true)), 1u);
    EXPECT_EQ(id(queue.next(false)), 1u);
}

TEST(QueuePolicyTest, ReplaceKeepsShuffleActive) {
    std::vector<uint64_t> ids(32);
    for (size_t i = 0; i < ids.size(); ++i) ids[i] = i + 1;
    QueuePolicy queue(7);
    queue.setShuffle(true);
    queue.replace(ids);
    std::vector<uint64_t> played;
    played.reserve(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) played.push_back(id(queue.next(true)));
    EXPECT_NE(played, ids);
    std::sort(played.begin(), played.end());
    EXPECT_EQ(played, ids);
}

TEST(QueuePolicyTest, RepeatAllShuffleRoundsVisitEveryEntry) {
    const std::vector<uint64_t> ids{1, 2, 3, 4};
    for (uint32_t seed = 1; seed <= 50; ++seed) {
        QueuePolicy queue(seed);
        queue.replace(ids);
        queue.setShuffle(true);
        queue.setRepeat(RepeatMode::All);
        std::vector<uint64_t> played;
        played.reserve(16);
        for (int i = 0; i < 16; ++i) played.push_back(id(queue.next(true)));
        for (std::ptrdiff_t round = 0; round < 4; ++round) {
            std::vector<uint64_t> entries(played.begin() + round * 4, played.begin() + round * 4 + 4);
            std::sort(entries.begin(), entries.end());
            EXPECT_EQ(entries, ids) << "seed " << seed << " round " << round;
        }
        for (size_t i = 1; i < played.size(); ++i) EXPECT_NE(played[i], played[i - 1]) << "seed " << seed;
    }
}

TEST(QueuePolicyTest, UpcomingPredictsNextWithoutChangingState) {
    QueuePolicy queue(5);
    queue.replace({1, 2, 3, 4});
    queue.setShuffle(true);
    queue.setRepeat(RepeatMode::All);
    queue.select(id(queue.next(false)));
    for (int i = 0; i < 12; ++i) {
        const auto predicted = queue.upcoming();
        const auto current = queue.current();
        ASSERT_TRUE(predicted);
        EXPECT_EQ(id(queue.current()), id(current));
        EXPECT_EQ(id(queue.next(true)), id(predicted));
    }
}

TEST(QueuePolicyTest, RepeatAllShuffleCreatesNewRoundWithoutBoundaryRepeat) {
    QueuePolicy queue(19);
    queue.replace({1, 2, 3, 4});
    queue.setShuffle(true);
    queue.setRepeat(RepeatMode::All);
    const auto first = queue.select(id(queue.next(false)));
    uint64_t previous = first.entryId;
    for (int i = 0; i < 7; ++i) {
        const auto next = queue.next(true);
        ASSERT_TRUE(next);
        EXPECT_NE(id(next), previous);
        previous = id(next);
    }
}

TEST(QueuePolicyTest, UnavailableEntriesRemainInOrderButCannotBeSelectedOrRepeated) {
    QueuePolicy queue;
    queue.replace({1, 2, 3});
    queue.select(1);
    queue.setRepeat(RepeatMode::One);
    EXPECT_TRUE(queue.setUnavailable(1, true));
    EXPECT_FALSE(queue.setUnavailable(1, true));
    queue.setUnavailable(2, true);
    EXPECT_EQ(id(queue.upcoming()), 3);
    EXPECT_THROW(queue.select(2), std::invalid_argument);
    EXPECT_EQ(id(queue.current()), 1);
    EXPECT_EQ(id(queue.next(true)), 3);
    EXPECT_EQ(id(queue.previous(0, 44100)), 3);
    queue.setRepeat(RepeatMode::All);
    queue.setUnavailable(3, true);
    EXPECT_FALSE(queue.next(true));
    queue.setUnavailable(2, false);
    EXPECT_EQ(id(queue.next(true)), 2);
    queue.reorder({3, 2, 1});
    EXPECT_TRUE(queue.unavailable(1));
    queue.replace({1, 2, 3});
    EXPECT_FALSE(queue.unavailable(1));
}

TEST(QueuePolicyTest, ARestoredQueueContinuesItsShuffleOrderHistoryAndModes) {
    QueuePolicy saved(7);
    saved.replace({1, 2, 3, 4, 5});
    saved.setShuffle(true);
    saved.setRepeat(RepeatMode::All);
    saved.select(saved.state().order.front());
    saved.next(false);
    const auto state = saved.state();
    QueuePolicy restored(99);
    restored.restore(state);
    EXPECT_EQ(restored.state().order, state.order);
    EXPECT_EQ(restored.state().history, state.history);
    EXPECT_EQ(id(restored.current()), *state.current);
    EXPECT_TRUE(restored.shuffle());
    EXPECT_EQ(restored.repeat(), RepeatMode::All);
    EXPECT_EQ(id(restored.next(false)), id(saved.next(false)));
    EXPECT_EQ(id(restored.previous(0, 1'000)), id(saved.previous(0, 1'000)));
}

TEST(QueuePolicyTest, RestoringDropsUnknownIdsAndAppendsEntriesMissingFromTheOrder) {
    QueuePolicy queue(1);
    QueuePolicyState state;
    state.entries = {1, 2, 3};
    state.order = {3, 9, 1};
    state.history = {9, 2};
    state.current = 9;
    queue.restore(state);
    EXPECT_EQ(queue.state().order, (std::vector<uint64_t>{3, 1, 2}));
    EXPECT_EQ(queue.state().history, (std::vector<uint64_t>{2}));
    EXPECT_FALSE(queue.current());
    state.entries = {1, 1};
    EXPECT_THROW(queue.restore(state), std::invalid_argument);
}

TEST(QueuePolicyTest, AWholeLibraryQueueReordersRestoresAndAdvancesWithoutQuadraticWork) {
    std::vector<uint64_t> ids(100'000);
    for (size_t i = 0; i < ids.size(); ++i) ids[i] = i + 1;
    const auto started = std::chrono::steady_clock::now();
    QueuePolicy queue(1);
    queue.replace(ids);
    queue.select(ids[10]);
    std::reverse(ids.begin(), ids.end());
    queue.reorder(ids);
    QueuePolicy restored(2);
    restored.restore(queue.state());
    EXPECT_EQ(id(restored.next(false)), id(queue.next(false)));
    EXPECT_TRUE(restored.upcoming());
    // Each step is linear; the quadratic versions took minutes for this size.
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(2) * testutil::kSlowdown);
}

TEST(QueuePolicyTest, AWholeQueueOfUnavailableEntriesIsPassedOverWithoutQuadraticWork) {
    std::vector<uint64_t> ids(100'000);
    for (size_t i = 0; i < ids.size(); ++i) ids[i] = i + 1;
    QueuePolicy queue(1);
    queue.replace(ids);
    queue.setRepeat(RepeatMode::All);
    for (const auto entry : ids) queue.setUnavailable(entry, true);
    queue.setUnavailable(ids.back(), false);
    const auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(id(queue.upcoming()), ids.back());
    queue.setUnavailable(ids.back(), true);
    EXPECT_FALSE(queue.upcoming());
    const auto took = std::chrono::steady_clock::now() - started;
    EXPECT_LT(took, std::chrono::seconds(1) * testutil::kSlowdown);
}
TEST(QueuePolicyTest, RemovingAndAddingManyEntriesInALargeQueueIsNotQuadratic) {
    std::vector<uint64_t> ids(100'000);
    for (size_t i = 0; i < ids.size(); ++i) ids[i] = i + 1;
    QueuePolicy queue(1);
    queue.replace(ids);
    queue.select(ids[5]);
    std::vector<uint64_t> removed, added;
    for (size_t i = 0; i < ids.size(); i += 5) removed.push_back(ids[i]);
    for (uint64_t i = 0; i < 20'000; ++i) added.push_back(200'001 + i);
    const auto started = std::chrono::steady_clock::now();
    queue.remove(removed);
    queue.append(added, false);
    const auto took = std::chrono::steady_clock::now() - started;
    EXPECT_EQ(queue.state().entries.size(), 100'000U);
    EXPECT_EQ(queue.state().order.size(), 100'001U); // the current entry stays in the order
    EXPECT_LT(took, std::chrono::seconds(1)) << std::chrono::duration_cast<std::chrono::milliseconds>(took).count() << " ms";
}

TEST(QueuePolicyTest, AQueueInAnotherOrderGoesOnAfterTheRemovedCurrentEntry) {
    QueuePolicy dragged(1);
    dragged.replace({1, 2, 3, 4, 5});
    dragged.select(3);
    dragged.remove({3});
    dragged.reorder({1, 2, 5, 4});
    EXPECT_EQ(id(dragged.upcoming()), 5u);

    QueuePolicy shuffled(1);
    shuffled.replace({1, 2, 3, 4, 5});
    shuffled.setShuffle(true);
    shuffled.select(3);
    shuffled.remove({3});
    shuffled.setShuffle(false);
    EXPECT_EQ(id(shuffled.upcoming()), 4u);

    QueuePolicy anchored(1);
    anchored.replace({1, 2, 3, 4, 5});
    anchored.select(3);
    anchored.remove({3});
    anchored.remove({2});
    anchored.reorder({1, 5, 4});
    EXPECT_EQ(id(anchored.upcoming()), 5u);

    QueuePolicy first(1);
    first.replace({1, 2, 3});
    first.select(1);
    first.remove({1});
    first.reorder({3, 2});
    EXPECT_EQ(id(first.upcoming()), 3u);
}
