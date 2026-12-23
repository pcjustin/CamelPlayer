// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ControlPoint/ReleaseNotes.h"

using ui::NoteKind;
using ui::NoteParagraph;
using ui::NoteStyle;

TEST(ReleaseNotes, MarkdownIsAppliedNotShown) {
    const std::vector<NoteParagraph> expected = {
        {NoteKind::Heading, false, {{"0.6.4"}}},
        {NoteKind::Text, false, {{"Added in 0.6.4:"}}},
        {NoteKind::Item, true, {{"Mono:", NoteStyle::Bold}, {" kept as "}, {"library.db", NoteStyle::Code}, {"."}}},
        {NoteKind::Heading, true, {{"Fixed"}}},
    };
    EXPECT_EQ(ui::noteParagraphs("\n0.6.4\nAdded in 0.6.4:\r\n\r\n- **Mono:** kept as `library.db`.\n\n### Fixed\n"), expected);
}

TEST(ReleaseNotes, AMarkWithoutItsEndStaysAsWritten) {
    const std::vector<ui::NoteRun> expected = {{"2 ** 3 and a ` alone"}};
    EXPECT_EQ(ui::noteRuns("2 ** 3 and a ` alone"), expected);
}

TEST(ReleaseNotes, NoMarksAndNoTextIsLostInCode) {
    const std::vector<ui::NoteRun> expected = {{"a**b", NoteStyle::Code}, {" c"}};
    EXPECT_EQ(ui::noteRuns("`a**b` c"), expected);
}
