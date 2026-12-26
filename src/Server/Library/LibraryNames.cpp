// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include "Server/Library/LibraryNames.h"

#include <algorithm>
#include <cwctype>
#include <map>
#include <unordered_map>

#include "Common/platform/TextEncoding.h"
#include "Server/Library/LibraryText.h"
#include "Server/Library/Sqlite.h"

namespace camel::server {
namespace {

struct Token {
    std::u16string text;
    bool name = false;
};

struct Span {
    size_t begin = 0, end = 0;
};

bool space(char16_t c) {
    return c == u' ' || c == u'\t' || c == 0x3000;
}

bool opening(char16_t c) {
    return c == u'(' || c == 0xFF08 || c == u'[' || c == 0xFF3B || c == 0x3010;
}

bool closing(char16_t c) {
    return c == u')' || c == 0xFF09 || c == u']' || c == 0xFF3D || c == 0x3011;
}

std::u16string_view trimmed(std::u16string_view s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

std::string keyOf(std::u16string_view name) {
    const auto text = trimmed(name);
    if (text.empty()) return {};
    return platform::utf8FromUtf16(normalizeKc(text));
}

// Whether `word`, in lowercase ASCII, starts at s[i] in any case.
bool wordAt(std::u16string_view s, size_t i, std::u16string_view word) {
    if (i > s.size() || s.size() - i < word.size()) return false;
    for (size_t k = 0; k < word.size(); ++k)
        if (std::towlower(s[i + k]) != word[k]) return false;
    return true;
}

// The length of feat., ft., featuring or with at s[i] with the spaces after it, or 0. Outside a bracket the word must
// follow a space.
size_t keywordAt(std::u16string_view s, size_t i, bool openingBracket) {
    if (!openingBracket && (i == 0 || !space(s[i - 1]))) return 0;
    const auto spaced = [&](size_t end) { return end < s.size() && space(s[end]); };
    const auto through = [&](size_t end) {
        while (end < s.size() && space(s[end])) ++end;
        return end - i;
    };
    if (wordAt(s, i, u"featuring") && spaced(i + 9)) return through(i + 9);
    if (wordAt(s, i, u"feat.")) return through(i + 5);
    if (wordAt(s, i, u"feat") && spaced(i + 4)) return through(i + 4);
    if (wordAt(s, i, u"ft.")) return through(i + 3);
    if (wordAt(s, i, u"with") && spaced(i + 4)) return through(i + 4);
    return 0;
}

class Tokens {
public:
    explicit Tokens(std::vector<Token>& out) : out_(out) {}
    void separator(std::u16string_view text) {
        if (text.empty()) return;
        if (!out_.empty() && !out_.back().name)
            out_.back().text += text;
        else
            out_.push_back({std::u16string(text), false});
    }
    // A name keeps no spaces at its ends; they join the separators around it so the parts still give back the credit.
    void name(std::u16string_view text) {
        size_t lead = 0;
        while (lead < text.size() && space(text[lead])) ++lead;
        size_t trail = 0;
        while (trail < text.size() - lead && space(text[text.size() - 1 - trail])) ++trail;
        separator(text.substr(0, lead));
        if (lead + trail < text.size()) out_.push_back({std::u16string(text.substr(lead, text.size() - lead - trail)), true});
        separator(text.substr(text.size() - trail));
    }

private:
    std::vector<Token>& out_;
};

constexpr int kDeepestNesting = 8;
constexpr size_t kWidestName = 8;

// Splits at the separators that always divide names. Text in brackets stays with its name unless the bracket opens with
// feat., ft., featuring or with, which then divides the names before and inside it.
void divide(std::u16string_view s, std::vector<Token>& out, int nesting = 0) {
    Tokens tokens(out);
    size_t start = 0, depth = 0;
    for (size_t i = 0; i < s.size();) {
        const char16_t c = s[i];
        if (depth == 0 && nesting < kDeepestNesting && opening(c)) {
            size_t word = i + 1;
            while (word < s.size() && space(s[word])) ++word;
            if (const size_t length = keywordAt(s, word, true)) {
                size_t close = word + length;
                for (size_t inner = 1; close < s.size(); ++close) {
                    if (opening(s[close])) ++inner;
                    if (closing(s[close]) && --inner == 0) break;
                }
                tokens.name(s.substr(start, i - start));
                tokens.separator(s.substr(i, word + length - i));
                divide(s.substr(word + length, close - word - length), out, nesting + 1);
                if (close < s.size()) tokens.separator(s.substr(close, 1));
                i = start = std::min(close + 1, s.size());
                continue;
            }
        }
        if (opening(c)) {
            ++depth;
        } else if (closing(c)) {
            if (depth > 0) --depth;
        } else if (depth == 0) {
            size_t length = c == u';' || c == 0xFF1B || c == 0x3001 ? 1 : keywordAt(s, i, false);
            if (length) {
                tokens.name(s.substr(start, i - start));
                tokens.separator(s.substr(i, length));
                i = start = i + length;
                continue;
            }
        }
        ++i;
    }
    tokens.name(s.substr(start));
}

// & ＆ , ， / ／ × : ： and the words x, and and vs between spaces, outside brackets, each with the spaces around it.
std::vector<Span> ambiguousSeparators(std::u16string_view s) {
    std::vector<Span> spans;
    size_t depth = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char16_t c = s[i];
        if (opening(c)) {
            ++depth;
            continue;
        }
        if (closing(c)) {
            if (depth > 0) --depth;
            continue;
        }
        if (depth > 0) continue;
        size_t length = 0;
        if (c == u'&' || c == 0xFF06 || c == u',' || c == 0xFF0C || c == u'/' || c == 0xFF0F || c == 0x00D7 || c == u':' ||
            c == 0xFF1A) {
            length = 1;
        } else if (i > 0 && space(s[i - 1])) {
            const auto spaced = [&](size_t end) { return end < s.size() && space(s[end]); };
            if ((c == u'x' || c == u'X') && spaced(i + 1))
                length = 1;
            else if ((wordAt(s, i, u"and") || wordAt(s, i, u"vs.")) && spaced(i + 3))
                length = 3;
            else if (wordAt(s, i, u"vs") && spaced(i + 2))
                length = 2;
        }
        if (!length) continue;
        size_t begin = i, end = i + length;
        const size_t floor = spans.empty() ? 0 : spans.back().end;
        while (begin > floor && space(s[begin - 1])) --begin;
        while (end < s.size() && space(s[end])) ++end;
        spans.push_back({begin, end});
        i = end - 1;
    }
    return spans;
}

// What a performer plays or sings, which a credit may name after the performer instead of another performer.
constexpr std::u16string_view kInstruments[] = {
    u"violin", u"viola",       u"cello",     u"violoncello", u"double bass", u"bass",          u"piano",    u"fortepiano",
    u"organ",  u"harpsichord", u"guitar",    u"harp",        u"flute",       u"oboe",          u"clarinet", u"bassoon",
    u"horn",   u"trumpet",     u"trombone",  u"percussion",  u"soprano",     u"mezzo-soprano", u"alto",     u"countertenor",
    u"tenor",  u"baritone",    u"conductor", u"vocals",      u"vocal"};

// Whether a separator keeps the segments around it in one name: & or "and" before a name opening with "The", as in
// "Bob Marley & The Wailers", or any separator before an instrument, as in "Yo-Yo Ma, cello". `next` ends the segment
// after it.
bool binds(std::u16string_view s, const Span& span, size_t next) {
    const auto separator = trimmed(s.substr(span.begin, span.end - span.begin));
    const bool conjunction = separator == u"&" || separator == u"\xFF06" || wordAt(separator, 0, u"and");
    if (conjunction && wordAt(s, span.end, u"the") && span.end + 3 < s.size() && space(s[span.end + 3])) return true;
    std::u16string word(trimmed(s.substr(span.end, next - span.end)));
    for (auto& c : word) c = char16_t(std::towlower(c));
    return std::find(std::begin(kInstruments), std::end(kInstruments), word) != std::end(kInstruments);
}

} // namespace

std::string libraryNameKey(std::string_view name) {
    return keyOf(platform::utf16FromUtf8(name));
}

LibraryNameSplitter::LibraryNameSplitter(const std::vector<std::string>& credits) {
    for (const auto& credit : credits) learn(credit);
}

void LibraryNameSplitter::learn(std::string_view credit) {
    std::vector<Token> tokens;
    divide(platform::utf16FromUtf8(credit), tokens);
    for (const auto& token : tokens)
        if (token.name) {
            const auto key = keyOf(token.text);
            widest_ = std::max(widest_, std::min(ambiguousSeparators(platform::utf16FromUtf8(key)).size() + 1, kWidestName));
            known_.insert(key);
        }
}

std::vector<LibraryNamePart> LibraryNameSplitter::parts(std::string_view credit) const {
    std::vector<Token> divided, out;
    divide(platform::utf16FromUtf8(credit), divided);
    Tokens tokens(out);
    for (const auto& token : divided) {
        if (!token.name) {
            tokens.separator(token.text);
            continue;
        }
        // Of the divisions into two or more groups of consecutive segments, each group a known name or one segment, the
        // one with the most known names, then the finest; without a known name the name stays whole.
        const std::u16string_view s = token.text;
        std::vector<Span> spans;
        const auto separators = ambiguousSeparators(s);
        for (size_t k = 0; k < separators.size(); ++k)
            if (!binds(s, separators[k], k + 1 < separators.size() ? separators[k + 1].begin : s.size()))
                spans.push_back(separators[k]);
        const size_t segments = spans.size() + 1;
        const auto begin = [&](size_t k) { return k == 0 ? 0 : spans[k - 1].end; };
        const auto end = [&](size_t k) { return k == spans.size() ? s.size() : spans[k].begin; };
        std::vector<std::pair<int, int>> best(segments + 1, {-1, 0}); // known names, groups
        std::vector<size_t> from(segments + 1, 0);
        best[0] = {0, 0};
        for (size_t i = 1; i <= segments && !spans.empty(); ++i)
            // A group wider than any known name is no name: normalizing every one made a credit of 60 names take 5 ms.
            for (size_t j = i > widest_ ? i - widest_ : 0; j < i; ++j) {
                if (best[j].first < 0 || (j == 0 && i == segments)) continue;
                const auto group = s.substr(begin(j), end(i - 1) - begin(j));
                if (trimmed(group).empty()) continue;
                const bool known = known_.contains(keyOf(group));
                if (!known && i - j > 1) continue;
                const std::pair score{best[j].first + (known ? 1 : 0), best[j].second + 1};
                if (score <= best[i]) continue;
                best[i] = score;
                from[i] = j;
            }
        if (best[segments].first < 1) {
            out.push_back(token);
            continue;
        }
        std::vector<size_t> starts;
        for (size_t i = segments; i > 0; i = from[i]) starts.insert(starts.begin(), from[i]);
        for (size_t g = 0; g < starts.size(); ++g) {
            const size_t last = (g + 1 < starts.size() ? starts[g + 1] : segments) - 1;
            if (g > 0) {
                const auto& span = spans[starts[g] - 1];
                tokens.separator(s.substr(span.begin, span.end - span.begin));
            }
            out.push_back({std::u16string(s.substr(begin(starts[g]), end(last) - begin(starts[g]))), true});
        }
    }
    std::vector<LibraryNamePart> parts;
    parts.reserve(out.size());
    for (const auto& token : out) parts.push_back({platform::utf8FromUtf16(token.text), token.name});
    return parts;
}

std::vector<std::string> LibraryNameSplitter::names(std::string_view credit) const {
    std::vector<std::string> names;
    for (auto& part : parts(credit))
        if (part.name) names.push_back(std::move(part.text));
    return names;
}

LibraryNameSplitter loadLibraryNames(sqlite::Database& db) {
    std::vector<std::string> credits;
    auto rows = db.prepare("SELECT value FROM track_tags UNION SELECT album_artist FROM albums WHERE album_artist IS NOT NULL");
    while (rows.step()) credits.push_back(rows.text(0));
    return LibraryNameSplitter(credits);
}

size_t deriveLibraryNames(sqlite::Database& db, const LibraryNameSplitter& splitter, const std::vector<int64_t>& tracks) {
    struct Name {
        std::string value, sort;
        bool operator==(const Name&) const = default;
    };
    using Key = std::pair<int64_t, std::string>; // track and field
    std::string scope;
    for (const auto track : tracks) scope += (scope.empty() ? " AND track_id IN (" : ",") + std::to_string(track);
    if (!scope.empty()) scope += ")";

    // A tag's sort tag still applies when the tag is one name; the names split from it sort by themselves.
    std::map<Key, std::vector<Name>> wanted, stored;
    std::unordered_map<std::string, std::vector<std::string>> split;
    auto tags = db.prepare("SELECT track_id,field,value,coalesce(sort_source,'') FROM track_tags WHERE 1=1" + scope +
                           " ORDER BY track_id,field,position");
    while (tags.step()) {
        auto& names = wanted[{tags.integer(0), tags.text(1)}];
        const auto value = tags.text(2);
        auto [found, added] = split.try_emplace(value);
        if (added) found->second = splitter.names(value);
        const bool whole = found->second.size() == 1 && found->second.front() == value;
        for (const auto& name : found->second)
            if (std::none_of(names.begin(), names.end(), [&](const Name& n) { return n.value == name; }))
                names.push_back({name, whole ? tags.text(3) : std::string{}});
    }
    auto values = db.prepare("SELECT track_id,field,value,coalesce(sort_source,'') FROM track_values WHERE field IN "
                             "('artist','composer')" +
                             scope + " ORDER BY track_id,field,position");
    while (values.step()) stored[{values.integer(0), values.text(1)}].push_back({values.text(2), values.text(3)});

    auto state = db.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
    const std::string locale = state.step() ? state.text(0) : "zh-TW";
    auto remove = db.prepare("DELETE FROM track_values WHERE track_id=? AND field=?");
    auto insert = db.prepare("INSERT INTO track_values(track_id,field,position,value,sort_source,value_norm,sort_key) "
                             "VALUES(?,?,?,?,?,?,?)");
    size_t changed = 0;
    const auto rewrite = [&](const Key& key, const std::vector<Name>& names) {
        remove.bind(1, key.first).bind(2, key.second).run();
        remove.reset();
        int64_t position = 0;
        for (const auto& name : names) {
            insert.bind(1, key.first)
                .bind(2, key.second)
                .bind(3, position++)
                .bind(4, name.value)
                .bind(5, name.sort)
                .bind(6, normalizeLibrarySearch(name.value))
                .bind(7, librarySortKey(librarySortSource(name.sort, name.value), locale))
                .run();
            insert.reset();
        }
        ++changed;
    };
    for (const auto& [key, names] : wanted)
        if (const auto found = stored.find(key); found == stored.end() || found->second != names) rewrite(key, names);
    for (const auto& [key, names] : stored)
        if (!wanted.contains(key)) rewrite(key, {});
    if (changed) db.exec("UPDATE library_revision SET value=value+1 WHERE id=1");
    return changed;
}

void updateLibraryNameRules(sqlite::Database& db) {
    auto state = db.prepare("SELECT value FROM app_state WHERE key='name_rules'");
    if (state.step() && state.text(0) == kLibraryNameRules) return;
    deriveLibraryNames(db, loadLibraryNames(db));
    db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES('name_rules',?)").bind(1, kLibraryNameRules).run();
}

} // namespace camel::server
