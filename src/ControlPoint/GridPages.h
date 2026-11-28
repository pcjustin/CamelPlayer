// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The pages that offer a grid as well as a list (OP-R121, docs/Plan.md §8.2), each with its own choice.
#pragma once

#include <cstdint>

namespace ui {

enum class GridPage : uint8_t { None, Folders, Artists, Composers };

// What the page shown is: the Folders page (as a tree or not), or the whole Artists or Composers list; `other` is a
// list of them that comes from elsewhere, such as the favorite artists.
struct PageKind {
    bool folders = false, artists = false, composers = false, tree = false, other = false;
};

inline GridPage gridPageOf(const PageKind& page) {
    if (page.other) return GridPage::None;
    if (page.folders) return page.tree ? GridPage::None : GridPage::Folders;
    if (page.artists) return GridPage::Artists;
    return page.composers ? GridPage::Composers : GridPage::None;
}

inline bool showsGrid(bool folders, bool artists, bool composers, GridPage page) {
    return page == GridPage::Folders ? folders : page == GridPage::Artists ? artists : page == GridPage::Composers && composers;
}

} // namespace ui
