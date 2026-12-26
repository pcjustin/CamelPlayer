// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ui {

enum class NoteStyle : uint8_t { Plain, Bold, Code };

struct NoteRun {
    std::string text;
    NoteStyle style = NoteStyle::Plain;
    bool operator==(const NoteRun&) const = default;
};

enum class NoteKind : uint8_t { Text, Heading, Item };

struct NoteParagraph {
    NoteKind kind = NoteKind::Text;
    bool afterBlank = false;
    std::vector<NoteRun> runs;
    bool operator==(const NoteParagraph&) const = default;
};

inline std::vector<NoteRun> noteRuns(std::string_view line) {
    std::vector<NoteRun> runs;
    const auto add = [&](std::string_view text, NoteStyle style) {
        if (text.empty()) return;
        if (!runs.empty() && runs.back().style == style)
            runs.back().text += text;
        else
            runs.push_back({std::string(text), style});
    };
    while (!line.empty()) {
        const auto start = std::min(line.find("**"), line.find('`'));
        if (start == std::string_view::npos) break;
        const std::string_view mark = line.substr(start, line[start] == '*' ? 2 : 1);
        const auto end = line.find(mark, start + mark.size());
        if (end == std::string_view::npos) {
            add(line.substr(0, start + mark.size()), NoteStyle::Plain);
            line.remove_prefix(start + mark.size());
            continue;
        }
        add(line.substr(0, start), NoteStyle::Plain);
        add(line.substr(start + mark.size(), end - start - mark.size()), mark == "`" ? NoteStyle::Code : NoteStyle::Bold);
        line.remove_prefix(end + mark.size());
    }
    add(line, NoteStyle::Plain);
    return runs;
}

inline std::vector<NoteParagraph> noteParagraphs(std::string_view markdown) {
    std::vector<NoteParagraph> paragraphs;
    bool afterBlank = false;
    while (!markdown.empty()) {
        const auto end = markdown.find('\n');
        auto line = markdown.substr(0, end);
        markdown.remove_prefix(end == std::string_view::npos ? markdown.size() : end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty()) {
            afterBlank = !paragraphs.empty();
            continue;
        }
        NoteParagraph paragraph;
        paragraph.afterBlank = afterBlank;
        afterBlank = false;
        const bool versionAlone = line.find_first_not_of("0123456789.") == std::string_view::npos;
        if (line.starts_with("- ")) {
            paragraph.kind = NoteKind::Item;
            line.remove_prefix(2);
        } else if (line.starts_with('#') || versionAlone) {
            paragraph.kind = NoteKind::Heading;
            line.remove_prefix(std::min(line.find_first_not_of("# "), line.size()));
        }
        paragraph.runs = noteRuns(line);
        paragraphs.push_back(std::move(paragraph));
    }
    return paragraphs;
}

} // namespace ui
