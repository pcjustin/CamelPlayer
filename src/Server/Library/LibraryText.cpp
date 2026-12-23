// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include "Server/Library/LibraryText.h"

#include <opencc/SimpleConverter.hpp>
#include <unicode/uchar.h>
#include <unicode/ucol.h>
#include <algorithm>
#include <filesystem>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include "Common/util/Log.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Process.h"
#include "Common/platform/TextEncoding.h"
#include "Common/platform/TextFolding.h"
#include "Common/platform/Threads.h"
#include "Server/Library/Sqlite.h"
#include "Server/Library/LibraryStore.h"

namespace camel::server {
namespace {

std::string converterConfig() {
    const auto program = platform::programPath();
    if (program.empty()) throw std::runtime_error("cannot locate OpenCC dictionaries");
    const auto folder = program.parent_path();
    const auto beside = folder / L"opencc" / L"t2s.json";
    // A Mac app keeps its data apart from its program.
    return utf8Of(std::filesystem::exists(beside) ? beside : folder.parent_path() / L"Resources" / L"opencc" / L"t2s.json");
}

bool isHighSurrogate(char16_t c) {
    return c >= 0xD800 && c <= 0xDBFF;
}

bool isLowSurrogate(char16_t c) {
    return c >= 0xDC00 && c <= 0xDFFF;
}

std::u16string withoutNoncharacters(std::u16string_view text) {
    std::u16string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const char16_t c = text[i];
        if (isHighSurrogate(c) && i + 1 < text.size() && isLowSurrogate(text[i + 1])) {
            const char32_t point = 0x10000 + ((char32_t(c) - 0xD800) << 10) + (char32_t(text[i + 1]) - 0xDC00);
            if ((point & 0xFFFE) != 0xFFFE) out.append(text.substr(i, 2));
            ++i;
            continue;
        }
        const bool unpaired = isHighSurrogate(c) || isLowSurrogate(c);
        const bool noncharacter = (c >= 0xFDD0 && c <= 0xFDEF) || c >= 0xFFFE;
        if (unpaired || noncharacter) continue;
        out.push_back(c);
    }
    return out;
}

} // namespace

std::u16string normalizeKc(std::u16string_view text) {
    if (auto normalized = platform::normalizedKc(text)) return *std::move(normalized);
    // Searching and grouping by the text as it is beats losing the track.
    auto cleaned = withoutNoncharacters(text);
    return platform::normalizedKc(cleaned).value_or(cleaned);
}

std::string normalizeLibrarySearch(std::string_view text) {
    if (text.empty()) return {};
    const auto normalized = platform::lowercased(platform::katakanaAsHiragana(normalizeKc(platform::utf16FromUtf8(text))));
    // One for the process: each thread's own read the dictionaries again at its first search, 11 to 14 ms. A conversion
    // takes microseconds, so they wait little for each other.
    static opencc::SimpleConverter converter(converterConfig());
    static std::mutex mutex;
    const auto utf8 = platform::utf8FromUtf16(normalized);
    std::lock_guard lock(mutex);
    return converter.Convert(utf8);
}

std::string foldedFileName(std::string_view name) {
    return platform::utf8FromUtf16(normalizeKc(platform::utf16FromUtf8(platform::lowercased(std::string(name)))));
}

namespace {

bool cjk(char32_t code) {
    return (code >= 0x3040 && code <= 0x30ff) || (code >= 0x3400 && code <= 0x4dbf) || (code >= 0x4e00 && code <= 0x9fff) ||
           (code >= 0xac00 && code <= 0xd7af) || (code >= 0xf900 && code <= 0xfaff) || (code >= 0x20000 && code <= 0x3134f);
}

struct Character {
    char32_t code;
    size_t at, size; // its bytes in the UTF-8 text
};

std::vector<Character> charactersOf(std::string_view text) {
    std::vector<Character> out;
    for (size_t at = 0; at < text.size();) {
        const auto lead = static_cast<unsigned char>(text[at]);
        const size_t size = std::min<size_t>(lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4, text.size() - at);
        char32_t code = size == 1 ? lead : lead & (0x7fu >> size);
        for (size_t i = 1; i < size; ++i) code = (code << 6) | (static_cast<unsigned char>(text[at + i]) & 0x3fu);
        out.push_back({code, at, size});
        at += size;
    }
    return out;
}

} // namespace

bool hasCjkCharacter(std::string_view text) {
    return std::ranges::any_of(charactersOf(text), [](const Character& c) { return cjk(c.code); });
}

std::vector<std::string> cjkGrams(std::string_view text) {
    const auto characters = charactersOf(text);
    std::vector<std::string> grams;
    for (size_t i = 0; i < characters.size(); ++i) {
        const auto& one = characters[i];
        if (cjk(one.code)) grams.emplace_back(text.substr(one.at, one.size));
        if (i + 1 < characters.size() && (cjk(one.code) || cjk(characters[i + 1].code)))
            grams.emplace_back(text.substr(one.at, one.size + characters[i + 1].size));
    }
    std::ranges::sort(grams);
    grams.erase(std::ranges::unique(grams).begin(), grams.end());
    return grams;
}

std::string librarySortSource(const std::string& tag, const std::string& name) {
    const auto wide = platform::utf16FromUtf8(tag);
    const auto question = [](char16_t c) { return c == u'?' || c == 0xFF1F; };
    const bool blank = std::all_of(wide.begin(), wide.end(), [&](char16_t c) { return question(c) || u_isUWhiteSpace(c); });
    const bool garbled = std::adjacent_find(wide.begin(), wide.end(),
                                            [&](char16_t a, char16_t b) { return question(a) && question(b); }) != wide.end();
    return blank || garbled ? name : tag;
}

namespace {

using Collator = std::unique_ptr<UCollator, decltype(&ucol_close)>;

Collator latinThenKanaThenHan(const char* icuLocale) {
    UErrorCode status = U_ZERO_ERROR;
    Collator collator(ucol_open(icuLocale, &status), &ucol_close);
    const int32_t scriptsInDefaultOrder = UCOL_REORDER_CODE_NONE;
    ucol_setReorderCodes(collator.get(), &scriptsInDefaultOrder, 1, &status);
    if (U_FAILURE(status)) throw std::runtime_error(std::string("cannot open the library collation: ") + u_errorName(status));
    return collator;
}

const UCollator* collatorOf(std::string_view locale) {
    if (locale == "zh-TW") {
        static const Collator byStroke = latinThenKanaThenHan("zh@collation=stroke");
        return byStroke.get();
    }
    if (locale == "zh-TW_pronun") {
        static const Collator byBopomofo = latinThenKanaThenHan("zh@collation=zhuyin");
        return byBopomofo.get();
    }
    throw std::invalid_argument("unsupported library sort locale");
}

} // namespace

std::vector<uint8_t> librarySortKey(std::string_view text, std::string_view locale) {
    const UCollator* collator = collatorOf(locale);
    const auto utf16 = platform::utf16FromUtf8(text);
    const auto length = int32_t(utf16.size());
    std::vector<uint8_t> key(size_t(ucol_getSortKey(collator, utf16.data(), length, nullptr, 0)));
    if (key.empty()) throw std::runtime_error("cannot generate library sort key");
    ucol_getSortKey(collator, utf16.data(), length, key.data(), int32_t(key.size()));
    return key;
}

std::vector<uint8_t> librarySortVersion(std::string_view locale) {
    UVersionInfo version{};
    ucol_getVersion(collatorOf(locale), version);
    return {std::begin(version), std::end(version)};
}

void updateLibraryTrackText(sqlite::Database& db, int64_t track, std::string_view locale) {
    std::string selected(locale);
    if (selected.empty()) {
        auto state = db.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
        selected = state.step() ? state.text(0) : "zh-TW";
    }
    auto row =
        db.prepare("SELECT coalesce(title,''),coalesce(album,''),coalesce(artist,''),"
                   "coalesce(title_sort_tag,''),coalesce(album_sort_tag,''),coalesce(artist_sort_tag,''),coalesce(f.name,'') "
                   "FROM tracks LEFT JOIN files f ON f.id=file_id WHERE tracks.id=?");
    row.bind(1, track);
    if (!row.step()) return;
    auto update = db.prepare(
        "UPDATE tracks SET title_norm=?,album_norm=?,artist_norm=?,title_sort=?,album_sort=?,artist_sort=? WHERE id=?");
    for (int i = 0; i < 3; ++i) {
        const bool untitled = i == 0 && row.text(0).empty();
        const auto name = untitled ? utf8Of(pathFromUtf8(row.text(6)).stem()) : row.text(i);
        update.bind(i + 1, normalizeLibrarySearch(name));
        const auto key = librarySortKey(librarySortSource(row.text(i + 3), name), selected);
        update.bind(i + 4, key);
    }
    update.bind(7, track).run();
    auto values = db.prepare("SELECT field,position,value,coalesce(sort_source,'') FROM track_values WHERE track_id=?");
    values.bind(1, track);
    while (values.step()) {
        const auto key = librarySortKey(librarySortSource(values.text(3), values.text(2)), selected);
        db.prepare("UPDATE track_values SET value_norm=?,sort_key=? WHERE track_id=? AND field=? AND position=?")
            .bind(1, normalizeLibrarySearch(values.text(2)))
            .bind(2, key)
            .bind(3, track)
            .bind(4, values.text(0))
            .bind(5, values.integer(1))
            .run();
    }
}

void updateLibraryAlbumText(sqlite::Database& db, int64_t id, std::string_view locale) {
    std::string selected(locale);
    if (selected.empty()) {
        auto state = db.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
        selected = state.step() ? state.text(0) : "zh-TW";
    }
    auto album =
        db.prepare("SELECT title,coalesce(album_artist,''),coalesce(album_sort_tag,''),coalesce(album_artist_sort_tag,'') "
                   "FROM albums LEFT JOIN (SELECT album_sort_tag,album_artist_sort_tag FROM tracks WHERE album_id=?1 "
                   "ORDER BY id LIMIT 1) WHERE id=?1");
    album.bind(1, id);
    if (album.step()) {
        const auto key = librarySortKey(librarySortSource(album.text(2), album.text(0)), selected);
        const auto artistKey = librarySortKey(librarySortSource(album.text(3), album.text(1)), selected);
        db.prepare("UPDATE albums SET title_norm=?,artist_norm=?,sort_key=?,artist_sort_key=? WHERE id=?")
            .bind(1, normalizeLibrarySearch(album.text(0)))
            .bind(2, normalizeLibrarySearch(album.text(1)))
            .bind(3, key)
            .bind(4, artistKey)
            .bind(5, id)
            .run();
    }
}

LibraryTextIndex::LibraryTextIndex(LibraryStore& store, std::function<std::vector<uint8_t>(std::string_view)> version)
    : store_(store), version_(std::move(version)) {
    auto db = store_.openReader();
    auto state = db.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
    requested_ = state.step() ? state.text(0) : "zh-TW";
    librarySortVersion(requested_);
    worker_ = std::jthread([this](std::stop_token stop) { run(std::move(stop)); });
}

LibraryTextIndex::~LibraryTextIndex() {
    worker_.request_stop();
    worker_.join();
}

void LibraryTextIndex::setLocale(std::string locale) {
    librarySortVersion(locale);
    {
        std::lock_guard lock(mutex_);
        requested_ = std::move(locale);
        ++generation_;
        pending_ = true;
    }
    cv_.notify_all();
}

void LibraryTextIndex::waitIdle() {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [&] { return !pending_ && !running_; });
    if (failure_) std::rethrow_exception(failure_);
}

void LibraryTextIndex::run(std::stop_token stop) {
    const platform::BackgroundMode background(platform::BackgroundMode::Ends::Always);
    for (;;) {
        std::string locale;
        uint64_t generation;
        {
            std::unique_lock lock(mutex_);
            // Given the token, the wait cannot miss a stop that comes between its check and its sleep.
            cv_.wait(lock, stop, [&] { return pending_; });
            if (stop.stop_requested()) return;
            locale = requested_;
            generation = generation_;
            pending_ = false;
            running_ = true;
            failure_ = nullptr;
        }
        auto obsolete = [&] {
            std::lock_guard lock(mutex_);
            return stop.stop_requested() || generation_ != generation;
        };
        try {
            const auto version = version_(locale);
            // The "tags" part rebuilds the keys once when they gain a source: sort tags garbled into question marks (3),
            // the album artists' keys (4), the file names of tracks without a title (5).
            std::string signature = locale + ":tags5:";
            constexpr char hex[] = "0123456789abcdef";
            for (auto byte : version) {
                signature += hex[byte >> 4];
                signature += hex[byte & 15];
            }
            bool rebuild = false;
            store_
                .write([&](sqlite::Database& db) {
                    auto state = db.prepare("SELECT value FROM app_state WHERE key='sort_version'");
                    rebuild = !state.step() || state.text(0) != signature;
                    // Until it finishes the keys are mixed, so a rebuild cut short leaves none of the versions to match.
                    if (rebuild) db.exec("DELETE FROM app_state WHERE key='sort_version'");
                    db.prepare("INSERT INTO app_state(key,value) VALUES('sort_locale',?) ON CONFLICT(key) DO UPDATE SET "
                               "value=excluded.value")
                        .bind(1, locale)
                        .run();
                })
                .get();
            if (rebuild) {
                for (const std::string table : {"tracks", "albums"}) {
                    int64_t after = 0;
                    while (!obsolete()) {
                        size_t count = 0;
                        store_
                            .write([&](sqlite::Database& db) {
                                auto rows = db.prepare("SELECT id FROM " + table + " WHERE id>? ORDER BY id LIMIT 100");
                                rows.bind(1, after);
                                std::vector<int64_t> ids;
                                while (rows.step()) ids.push_back(rows.integer(0));
                                count = ids.size();
                                for (auto id : ids) {
                                    if (table == "tracks")
                                        updateLibraryTrackText(db, id, locale);
                                    else
                                        updateLibraryAlbumText(db, id, locale);
                                    after = id;
                                }
                                // Tracks raise the revision by trigger; albums have none, and listings are cached by it.
                                if (table == "albums" && count) db.exec("UPDATE library_revision SET value=value+1 WHERE id=1");
                            })
                            .get();
                        if (count < 100) break;
                    }
                }
                if (!obsolete())
                    store_
                        .write([&](sqlite::Database& db) {
                            db.prepare("INSERT INTO app_state(key,value) VALUES('sort_version',?) ON CONFLICT(key) DO UPDATE SET "
                                       "value=excluded.value")
                                .bind(1, signature)
                                .run();
                        })
                        .get();
            }
        } catch (const std::exception& e) {
            log::error("library sort keys: %s", e.what());
            std::lock_guard lock(mutex_);
            failure_ = std::current_exception();
        } catch (...) {
            std::lock_guard lock(mutex_);
            failure_ = std::current_exception();
        }
        {
            std::lock_guard lock(mutex_);
            running_ = false;
        }
        cv_.notify_all();
    }
}

} // namespace camel::server
