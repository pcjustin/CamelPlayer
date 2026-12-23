// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace camel::server {
namespace sqlite {
class Database;
}
class LibraryStore;

// NFKC. What Windows will not normalize, unpaired surrogates and noncharacters such as a byte-swapped BOM left in a tag,
// is dropped first.
std::u16string normalizeKc(std::u16string_view text);
std::string normalizeLibrarySearch(std::string_view text);
// A file's name or path without the differences of case and of composed characters, which a Mac's disks take as one name.
std::string foldedFileName(std::string_view name);
// Whether `text` holds a Han, kana or Hangul character. Words in those scripts are often one or two characters, which the
// trigram index cannot look up, so the library keeps each track's characters and character pairs holding one.
bool hasCjkCharacter(std::string_view text);
// The distinct characters and pairs of neighbouring characters in `text` that hold a Han, kana or Hangul character.
std::vector<std::string> cjkGrams(std::string_view text);
// What a name sorts by: its sort tag, unless the tag is empty, only question marks or holds two in a row, which is text
// a wrong encoding lost.
std::string librarySortSource(const std::string& tag, const std::string& name);
std::vector<uint8_t> librarySortKey(std::string_view text, std::string_view locale = "zh-TW");
std::vector<uint8_t> librarySortVersion(std::string_view locale = "zh-TW");
void updateLibraryTrackText(sqlite::Database& db, int64_t track, std::string_view locale = {});
void updateLibraryAlbumText(sqlite::Database& db, int64_t album, std::string_view locale = {});

class LibraryTextIndex {
public:
    explicit LibraryTextIndex(LibraryStore& store,
                              std::function<std::vector<uint8_t>(std::string_view)> version = librarySortVersion);
    ~LibraryTextIndex();
    void setLocale(std::string locale);
    void waitIdle();

private:
    void run(std::stop_token stop);
    LibraryStore& store_;
    std::function<std::vector<uint8_t>(std::string_view)> version_;
    std::mutex mutex_;
    std::condition_variable_any cv_;
    std::string requested_;
    uint64_t generation_ = 1;
    bool pending_ = true, running_ = false;
    std::exception_ptr failure_;
    std::jthread worker_;
};

} // namespace camel::server
