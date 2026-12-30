// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "LibraryView.xaml.h"
#if __has_include("LibraryView.g.cpp")
#include "LibraryView.g.cpp"
#endif

#include <shobjidl.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <thread>
#include <utility>

#include "Common/util/Log.h"
#include "Common/util/Measure.h"
#include "Common/platform/win/WideText.h"
#include "ArtistAvatar.h"
#include "BackToStart.h"
#include "Background.h"
#include "ShowInFolder.h"
#include "CardSize.h"
#include "CreditText.h"
#include "DialogPlacement.h"
#include "FileDetailsWindow.h"
#include "SortOrder.h"
#include "ThemeBrush.h"
#include "Substitute.h"
#include "FilePicker.h"
#include "MenuSelection.h"
#include "MonthCard.h"
#include "UiText.h"
#include "TrimmedText.h"
#include "ArtworkLoader.h"
#include "ConsentWait.h"
#include "FormatText.h"
#include "PictureCredit.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace camel::server;
using ui::tr;

namespace winrt::CamelPlayer::implementation {
namespace {

static_assert(AlbumSort(camel::AlbumOrder::Title) == AlbumSort::Title &&
              AlbumSort(camel::AlbumOrder::Artist) == AlbumSort::Artist &&
              AlbumSort(camel::AlbumOrder::Year) == AlbumSort::Year && AlbumSort(camel::AlbumOrder::Added) == AlbumSort::Added);
static_assert(TrackSort(camel::TrackOrder::Title) == TrackSort::Title &&
              TrackSort(camel::TrackOrder::Artist) == TrackSort::Artist &&
              TrackSort(camel::TrackOrder::Album) == TrackSort::Album && TrackSort(camel::TrackOrder::Year) == TrackSort::Year &&
              TrackSort(camel::TrackOrder::Duration) == TrackSort::Duration &&
              TrackSort(camel::TrackOrder::Added) == TrackSort::Added);

// A count's text for one and for any other number, as ui::counted chooses them.
struct CountText {
    explicit CountText(const wchar_t* key) : many(tr(key)), one(tr((std::wstring(key) + L"_One").c_str())) {}
    hstring many, one;
};

// Localized texts are read on the UI thread and handed to background fetches.
struct Texts {
    hstring unknown = tr(L"Library_Unknown"), folder = tr(L"Library_Folder"), artist = tr(L"Library_RoleArtist"),
            composer = tr(L"Library_RoleComposer");
    CountText albums{L"Library_Albums"}, tracks{L"Library_Tracks"}, artists{L"Search_ArtistCount"},
        mergedFrom{L"Library_MergedFrom"};
};

// `text` is read on the UI thread and passed to work done elsewhere, so it comes already translated.
hstring counted(const CountText& text, int64_t n) {
    return hstring(ui::substitute(std::wstring(n == 1 ? text.one : text.many), {ui::count(n)}));
}

// Tags written with surrounding spaces, tabs or ideographic spaces show without them; a blank one is unknown.
std::string trimmed(std::string text) {
    static constexpr std::string_view kIdeographicSpace = "\xE3\x80\x80", kBlank = " \t\r\n";
    for (bool changed = true; changed;) {
        changed = false;
        while (!text.empty() && kBlank.find(text.back()) != std::string_view::npos) text.pop_back(), changed = true;
        while (!text.empty() && kBlank.find(text.front()) != std::string_view::npos) text.erase(0, 1), changed = true;
        if (text.ends_with(kIdeographicSpace)) text.resize(text.size() - kIdeographicSpace.size()), changed = true;
        if (text.starts_with(kIdeographicSpace)) text.erase(0, kIdeographicSpace.size()), changed = true;
    }
    return text;
}

hstring orUnknown(const std::string& text, const Texts& texts) {
    const auto name = trimmed(text);
    return name.empty() ? texts.unknown : ui::utf8(name);
}

// A track without a title tag shows its file name.
hstring titleOf(const std::string& title, const std::string& file, const Texts& texts) {
    if (!trimmed(title).empty() || file.empty()) return orUnknown(title, texts);
    return hstring(std::filesystem::path(camel::toWide(file)).stem().wstring());
}

hstring formatLabel(const LibraryAlbumFormat& f) {
    camel::audio::AudioFormat format{};
    const bool known = camel::audio::formatFromId(f.format, format);
    return hstring(ui::formatText(known ? std::optional(format) : std::nullopt, f.sampleRate, f.bitsPerSample));
}

ui::BrowsePage albumPage(const LibraryAlbumPage& page, const Texts& texts) {
    ui::BrowsePage out{page.revision, page.total, {}};
    for (const auto& a : page.albums) {
        out.rows.push_back({a.id, {}, orUnknown(a.title, texts), ui::utf8(a.artist), {}, counted(texts.tracks, a.tracks)});
        out.rows.back().favorite = a.favorite;
        out.rows.back().album = true;
    }
    return out;
}

// `roles` labels each row as an artist or a composer, for lists that hold both.
ui::BrowsePage groupPage(const LibraryGroupPage& page, const Texts& texts, bool roles) {
    ui::BrowsePage out{page.revision, page.total, {}};
    // Tracks not yet grouped into albums would make a zero count misleading.
    for (const auto& g : page.groups) {
        const bool composer = g.field == LibraryGroupField::Composer;
        out.rows.push_back({0, g.name, orUnknown(g.name, texts), g.albums ? counted(texts.albums, g.albums) : hstring{},
                            roles ? (composer ? texts.composer : texts.artist) : hstring{}, counted(texts.tracks, g.tracks)});
        out.rows.back().composer = composer;
        out.rows.back().avatar = !g.name.empty() && (composer || g.field == LibraryGroupField::Artist);
    }
    return out;
}

hstring titleOf(const LibraryTrackRow& t, const Texts& texts) {
    return titleOf(t.title, t.name.empty() ? t.path : t.name, texts);
}

hstring duration(int64_t ms) {
    return hstring(ui::formatTime(double(ms) / 1000.0));
}

ui::BrowseRow trackRow(const LibraryTrackRow& t, const Texts& texts) {
    ui::BrowseRow row{t.id, t.path, titleOf(t, texts), ui::utf8(t.artist), ui::utf8(t.album), duration(t.durationMs)};
    row.file = t.track.file;
    row.favorite = t.favorite;
    return row;
}

struct FoldersRead {
    ui::TreeLines tree;
    bool failed = false;
};

FoldersRead readFolders(const IServer& server, std::optional<int64_t> folder, int depth, const std::set<int64_t>& open,
                        const CancellationToken& token) {
    FoldersRead read;
    ui::readTree(read.tree, folder, depth, open, [&](std::optional<int64_t> id) {
        if (token.cancelled()) return LibraryFolderListing{};
        try {
            return server.browseFolder(id, token);
        } catch (const std::exception& e) {
            if (!token.cancelled()) camel::log::warn("library view: %s", e.what());
            read.failed = true;
            return LibraryFolderListing{};
        }
    });
    return read;
}

std::vector<ui::BrowseRow> treeRows(const ui::TreeLines& tree, const Texts& texts) {
    std::vector<ui::BrowseRow> rows;
    rows.reserve(tree.lines.size());
    for (const auto& line : tree.lines) {
        ui::BrowseRow row;
        if (const auto* folder = std::get_if<LibraryFolderEntry>(&line.entry)) {
            row = {folder->id, folder->path, ui::utf8(folder->name), {}, L"(" + to_hstring(folder->tracks) + L")"};
            row.folder = true;
        } else if (const auto* track = std::get_if<LibraryTrackRow>(&line.entry)) {
            row = trackRow(*track, texts);
            if (!track->name.empty()) row.title = ui::utf8(track->name);
            row.subtitle = row.detail = row.trailing = {};
        }
        row.depth = line.depth;
        row.expanded = line.open;
        rows.push_back(std::move(row));
    }
    return rows;
}

// The artist shows only on an album with more than one, where it tells the tracks apart.
ui::BrowseRow albumTrackRow(const LibraryTrackRow& t, bool discs, bool oneArtist, const Texts& texts) {
    ui::BrowseRow row{t.id, t.path, titleOf(t, texts), oneArtist ? hstring{} : ui::utf8(t.artist), {}, duration(t.durationMs)};
    if (t.number)
        row.number = hstring((discs ? std::to_wstring(t.disc) + L"-" : std::wstring{}) + std::to_wstring(t.number) + L".");
    row.file = t.track.file;
    row.marks = true;
    row.favorite = t.favorite;
    return row;
}

// A folder page track also shows its place on its album and, under its title, its file, as in Roon's folder browser.
// The disc number leads where some of the folder's tracks are not on the first disc.
ui::BrowseRow folderTrackRow(const LibraryTrackRow& t, bool discs, const Texts& texts) {
    auto row = trackRow(t, texts);
    if (t.number)
        row.number = hstring((discs && t.disc ? std::to_wstring(t.disc) + L"-" : std::wstring{}) + std::to_wstring(t.number));
    row.fileName = t.name.empty() ? hstring(std::filesystem::path(camel::toWide(t.path)).filename().wstring()) : ui::utf8(t.name);
    return row;
}

// Ctrl- and Shift-clicks change the selection; they do not open or play.
bool selecting() {
    return GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_SHIFT) < 0;
}

Windows::Foundation::IInspectable item(const ui::BrowseRow& row) {
    auto item = make<BrowseItem>();
    get_self<BrowseItem>(item)->fill(row);
    return item;
}

ScrollViewer scrollViewerOf(DependencyObject const& root) {
    std::vector<DependencyObject> pending{root};
    for (size_t i = 0; i < pending.size(); ++i) {
        if (auto viewer = pending[i].try_as<ScrollViewer>()) return viewer;
        for (int32_t child = 0; child < Media::VisualTreeHelper::GetChildrenCount(pending[i]); ++child)
            pending.push_back(Media::VisualTreeHelper::GetChild(pending[i], child));
    }
    return nullptr;
}

// A row's arrows are enabled only while it can scroll their way: a row whose items all fit has nowhere to go.
void followRowArrows(ListViewBase const& list, Button const& back, Button const& forward) {
    auto wired = std::make_shared<bool>(false);
    list.SizeChanged(
        [weakList = make_weak(list), weakBack = make_weak(back), weakForward = make_weak(forward), wired](auto&&, auto&&) {
            const auto list = weakList.get();
            const auto viewer = list ? scrollViewerOf(list) : nullptr;
            if (!viewer) return;
            const auto update = [weakViewer = make_weak(viewer), weakBack, weakForward] {
                const auto viewer = weakViewer.get();
                const auto back = weakBack.get();
                const auto forward = weakForward.get();
                if (!viewer || !back || !forward) return;
                back.IsEnabled(viewer.HorizontalOffset() > 0.5);
                forward.IsEnabled(viewer.HorizontalOffset() < viewer.ScrollableWidth() - 0.5);
            };
            if (!std::exchange(*wired, true)) {
                viewer.ViewChanged([update](auto&&, auto&&) { update(); });
                viewer.RegisterPropertyChangedCallback(ScrollViewer::ScrollableWidthProperty(),
                                                       [update](auto&&, auto&&) { update(); });
            }
            update();
        });
}

} // namespace

ui::BrowsePage LibraryView::albumRows(const LibraryAlbumPage& page) {
    return albumPage(page, Texts{});
}

void LibraryView::InitializeComponent() {
    LibraryViewT::InitializeComponent();
    ToolTipService::SetToolTip(OrderButton(), box_value(tr(L"Library_ReverseOrder")));
    followRowArrows(SearchAlbums(), SearchAlbumsBack(), SearchAlbumsForward());
    followRowArrows(SearchArtists(), SearchArtistsBack(), SearchArtistsForward());
    followRowArrows(ArtistOwn(), ArtistOwnBack(), ArtistOwnForward());
    followRowArrows(ArtistGuest(), ArtistGuestBack(), ArtistGuestForward());
    textSizeChanged_ =
        textSize_.TextScaleFactorChanged(auto_revoke, [weak = get_weak(), queue = DispatcherQueue()](auto&&, auto&&) {
            queue.TryEnqueue([weak] {
                if (const auto self = weak.get()) self->layoutInitials();
            });
        });
}

void LibraryView::attach(std::shared_ptr<IServer> server, std::function<void(Command)> submit, ui::PlaylistMenu playlistMenu,
                         std::function<void(ui::SourceFetch, std::string)> savePlaylist, std::function<HWND()> window,
                         std::function<void(bool)> answerArtistPictures, std::function<void()> listChanged,
                         std::function<void(hstring const&)> changeFailed) {
    server_ = std::move(server);
    changeFailed_ = std::move(changeFailed);
    listChanged_ = std::move(listChanged);
    loading_.attach(LoadingIndicator());
    submit_ = std::move(submit);
    playlistMenu_ = std::move(playlistMenu);
    // The format badges are colored from code, so they follow a change of theme.
    ui::followTheme(*this, [this] { showAlbumFormats(albumBadges_.formats()); });
    // A dragged divider changes the columns but not the rows, so the rows' own size changes do not refit their credits.
    columnsChanged_ = Application::Current()
                          .Resources()
                          .Lookup(box_value(L"TrackColumns"))
                          .as<Data::INotifyPropertyChanged>()
                          .PropertyChanged(auto_revoke, [this](auto&&, auto&&) { refitCredits_ = true; });
    RowList().LayoutUpdated([this](auto&&, auto&&) {
        if (!std::exchange(refitCredits_, false)) return;
        if (const auto panel = RowList().ItemsPanelRoot())
            for (const auto& child : panel.Children())
                if (const auto container = child.try_as<ContentControl>())
                    if (const auto root = container.ContentTemplateRoot().try_as<FrameworkElement>()) fitCredit(root);
    });
    savePlaylist_ = std::move(savePlaylist);
    window_ = std::move(window);
    answerArtistPictures_ = std::move(answerArtistPictures);
    if (playlistMenu_)
        playlistMenu_(AlbumMenu(), [this]() -> ui::SourceFetch {
            return [album = current_.album] { return std::vector<PlaylistSource>{{PlaylistSource::Kind::Album, album, {}, {}}}; };
        });
    using namespace std::chrono_literals;
    refreshTimer_ = DispatcherQueue().CreateTimer();
    refreshTimer_.Interval(3s); // scans change the library continuously; refresh at a pace that keeps scrolling smooth
    refreshTimer_.Tick([this](auto&&, auto&&) {
        if (collection_) collection_->refresh();
        if (current_.mode == Mode::AlbumDetail) checkAlbum();
        if (current_.mode == Mode::Months) loadMonths();
        if (current_.mode == Mode::Health && !healthChecking_ && server_ && healthRevision_) {
            healthChecking_ = true;
            background([this, server = server_, revision = healthRevision_, generation = generation_] {
                bool changed = false;
                try {
                    server->smartTracks(SmartList::RecentlyAdded, 0, 1, revision);
                } catch (const LibraryRevisionChanged&) {
                    changed = true;
                } catch (const std::exception&) {
                }
                return std::function<void()>([this, changed, generation] {
                    healthChecking_ = false;
                    if (changed && generation == generation_ && current_.mode == Mode::Health) loadHealth();
                });
            });
        }
    });
}

void LibraryView::show(hstring const& tag, hstring const& title) {
    if (!server_) return;
    View view;
    view.title = title;
    static constexpr std::pair<std::wstring_view, SmartList> kSmart[] = {{L"smart:added", SmartList::RecentlyAdded},
                                                                         {L"smart:mostPlayed", SmartList::MostPlayed},
                                                                         {L"smart:recentlyPlayed", SmartList::RecentlyPlayed},
                                                                         {L"smart:favorites", SmartList::Favorites},
                                                                         {L"smart:neverPlayed", SmartList::NeverPlayed}};
    for (const auto& [name, list] : kSmart)
        if (tag == name) view.smart = list;
    view.favoriteAlbums = tag == L"smart:favoriteAlbums";
    view.favoriteArtists = tag == L"smart:favoriteArtists";
    if (tag == L"smart:health")
        view.mode = Mode::Health;
    else if (tag == L"smart:monthly")
        view.mode = Mode::Months;
    else if (tag == L"albums" || view.favoriteAlbums)
        view.mode = Mode::Albums;
    else if (tag == L"tracks" || view.smart)
        view.mode = Mode::Tracks;
    else if (tag == L"folders")
        view.mode = Mode::Folders;
    else {
        view.mode = Mode::Groups;
        view.field = tag == L"composers" ? LibraryGroupField::Composer
                     : tag == L"genres"  ? LibraryGroupField::Genre
                     : tag == L"years"   ? LibraryGroupField::Year
                                         : LibraryGroupField::Artist;
    }
    back_.clear();
    leave_ = nullptr;
    open(std::move(view), false);
    refreshTimer_.Start();
    EmptyText().Visibility(Visibility::Collapsed);
    background([this, server = server_] {
        const bool roots = !server->libraryRoots().empty();
        return std::function<void()>([this, roots] {
            hasRoots_ = roots;
            if (!roots) showEmpty(0);
        });
    });
}

void LibraryView::showAlbum(int64_t album, hstring const& title, std::function<void()> leave, bool keepHistory) {
    if (!server_ || album <= 0) return;
    View view;
    view.mode = Mode::AlbumDetail;
    view.album = album;
    view.title = title;
    if (!keepHistory) {
        back_.clear();
        leave_ = std::move(leave);
    }
    open(std::move(view), keepHistory);
    refreshTimer_.Start();
}

void LibraryView::showArtist(hstring const& artist, std::function<void()> leave, bool keepHistory) {
    if (!server_ || artist.empty()) return;
    if (!keepHistory) {
        back_.clear();
        leave_ = std::move(leave);
    }
    openGroup(LibraryGroupField::Artist, camel::toUtf8(std::wstring_view(artist.c_str(), artist.size())), artist, {},
              keepHistory);
    refreshTimer_.Start();
}

void LibraryView::openGroup(LibraryGroupField field, std::string value, hstring const& title, hstring const& detail, bool push) {
    View view;
    view.mode = field == LibraryGroupField::Artist || field == LibraryGroupField::Composer ? Mode::Artist : Mode::Albums;
    view.field = field;
    view.filter = LibraryGroupFilter{field, std::move(value)};
    view.title = title;
    view.detail = detail;
    open(std::move(view), push);
}

void LibraryView::showAlbumList(hstring const& title, ui::BrowseFetch fetch, std::function<void()> leave) {
    View view;
    view.mode = Mode::Albums;
    view.title = title;
    view.fetch = std::move(fetch);
    back_.clear();
    leave_ = std::move(leave);
    open(std::move(view), false);
    refreshTimer_.Start();
}

void LibraryView::showMonths(hstring const& title, std::function<void()> leave) {
    if (!server_) return;
    View view;
    view.mode = Mode::Months;
    view.title = title;
    back_.clear();
    leave_ = std::move(leave);
    open(std::move(view), false);
    refreshTimer_.Start();
}

void LibraryView::showMonth(const std::string& start, hstring const& title, std::function<void()> leave) {
    if (!server_) return;
    back_.clear();
    leave_ = std::move(leave);
    openMonth(start, title, false);
    refreshTimer_.Start();
}

void LibraryView::openMonth(const std::string& start, hstring const& title, bool push) {
    View view;
    view.mode = Mode::Tracks;
    view.month = start;
    view.title = title;
    open(std::move(view), push);
}

void LibraryView::loadMonths() {
    if (std::exchange(monthsReading_, true)) return;
    if (!months_) loading_.start();
    background([this, server = server_] {
        std::optional<std::vector<PlayedMonth>> read;
        try {
            read = server->playedMonths();
        } catch (const std::exception& e) {
            camel::log::warn("library view: %s", e.what());
        }
        return std::function<void()>([this, read = std::move(read)] {
            monthsReading_ = false;
            loading_.stop();
            if (!read && !months_) showEmpty(0);
            if (!read || months_ == read) return;
            const bool first = !months_;
            months_ = read;
            auto items = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
            for (const auto& row : ui::monthRows(*months_)) items.Append(item(row));
            AlbumGrid().ItemsSource(items);
            showEmpty(items.Size());
            if (first) restoreOffset();
        });
    });
}

void LibraryView::showArtistList(hstring const& title, ui::BrowseFetch fetch, std::function<void()> leave) {
    View view;
    view.mode = Mode::Groups;
    view.field = LibraryGroupField::Artist;
    view.title = title;
    view.fetch = std::move(fetch);
    back_.clear();
    leave_ = std::move(leave);
    open(std::move(view), false);
    refreshTimer_.Start();
}

void LibraryView::showTrackList(hstring const& title, ui::BrowseFetch fetch, std::function<void()> leave,
                                const wchar_t* albumColumn, const wchar_t* durationColumn) {
    View view;
    view.mode = Mode::Tracks;
    view.albumColumn = albumColumn;
    view.durationColumn = durationColumn;
    view.title = title;
    view.fetch = std::move(fetch);
    back_.clear();
    leave_ = std::move(leave);
    open(std::move(view), false);
    refreshTimer_.Start();
}

void LibraryView::showSearch(hstring const& query, std::function<void()> leave) {
    if (!server_ || query.empty()) return;
    View view;
    view.mode = Mode::Search;
    view.query = camel::toUtf8(std::wstring_view(query.c_str(), query.size()));
    view.title = ui::format(L"Search_Title", {query.c_str()});
    const bool keepHistory = !leave && (collection_ || current_.mode == Mode::AlbumDetail || current_.mode == Mode::Artist ||
                                        current_.mode == Mode::Folders);
    if (!keepHistory) back_.clear();
    if (leave) leave_ = std::move(leave);
    open(std::move(view), keepHistory);
    refreshTimer_.Start();
}

// Albums and artists of a search; the matching tracks page through the list below them. Their counts follow in a second
// call: counting the matches of a broad query took most of its time, so the first page shows before them.
void LibraryView::loadSearchGroups() {
    constexpr int64_t kShown = 50;
    const int64_t requested = camel::measure::now();
    background([this, server = server_, query = current_.query, texts = Texts{}, requested] {
        auto results = std::make_shared<LibrarySearchResults>(server->searchLibrary(query, 0, kShown, std::nullopt, {}, false));
        return std::function<void()>([this, results, texts, requested, query] {
            auto albums = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
            for (const auto& a : results->albums) {
                ui::BrowseRow row{a.id, {}, orUnknown(a.title, texts), ui::utf8(a.artist), {}, {}};
                row.album = true;
                albums.Append(item(row));
            }
            auto artists = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
            for (const auto& name : results->artists) artists.Append(item({0, name, orUnknown(name, texts), {}, {}, {}}));
            SearchAlbums().ItemsSource(albums);
            SearchArtists().ItemsSource(artists);
            SearchAlbumsHeader().Text(tr(L"Search_Albums"));
            SearchArtistsHeader().Text(tr(L"Search_Artists"));
            SearchTracksHeader().Text(tr(L"Search_Tracks"));
            const auto shown = [](bool any) { return any ? Visibility::Visible : Visibility::Collapsed; };
            const bool anyTracks = !results->tracks.tracks.empty();
            SearchAlbumsBar().Visibility(shown(!results->albums.empty())); // the heading with its scroll arrows
            SearchAlbums().Visibility(shown(!results->albums.empty()));
            SearchArtistsBar().Visibility(shown(!results->artists.empty()));
            SearchArtists().Visibility(shown(!results->artists.empty()));
            SearchTracksHeader().Visibility(shown(anyTracks));
            showListColumns(anyTracks, false, false);
            HeaderDetail().Text(L"");
            const bool none = !anyTracks && results->albums.empty() && results->artists.empty();
            EmptyText().Text(tr(L"Search_None"));
            EmptyText().Visibility(none ? Visibility::Visible : Visibility::Collapsed);
            if (camel::measure::measuring())
                camel::log::info("measure: search results page in %.1f ms",
                                 camel::measure::milliseconds(requested, camel::measure::now()));
            if (!none) loadSearchCounts(query);
        });
    });
}

void LibraryView::loadSearchCounts(std::string query) {
    background([this, server = server_, query = std::move(query), texts = Texts{}] {
        auto counts = std::make_shared<LibrarySearchResults>(server->searchLibrary(query, 0, 1, std::nullopt));
        return std::function<void()>([this, counts, texts] {
            const auto header = [](const wchar_t* key, int64_t total) { return tr(key) + L" · " + to_hstring(total); };
            SearchAlbumsHeader().Text(header(L"Search_Albums", counts->totalAlbums));
            SearchArtistsHeader().Text(header(L"Search_Artists", counts->totalArtists));
            SearchTracksHeader().Text(header(L"Search_Tracks", counts->tracks.total));
            HeaderDetail().Text(counted(texts.tracks, counts->tracks.total) + L" · " +
                                counted(texts.albums, counts->totalAlbums) + L" · " +
                                counted(texts.artists, counts->totalArtists));
        });
    });
}

void LibraryView::showEmpty(int64_t total) {
    // An album always has tracks; the search groups, the artist page or Home explain an empty list.
    if (current_.mode == Mode::AlbumDetail || current_.mode == Mode::Artist || current_.mode == Mode::Search || current_.fetch)
        return;
    constexpr double kBelowColumnHeaders = 40;
    EmptyText().Margin(ThicknessHelper::FromLengths(0, current_.mode == Mode::Tracks ? kBelowColumnHeaders : 0, 0, 0));
    if (current_.smartList() || current_.favoriteArtists || current_.favoritesOnly || current_.mode == Mode::Months) {
        EmptyText().Text(tr(L"Smart_Empty"));
        EmptyText().Visibility(total == 0 ? Visibility::Visible : Visibility::Collapsed);
        return;
    }
    const bool noRoots = hasRoots_ && !*hasRoots_;
    // A page with nothing on it says why: no folders yet, a scan still under way, or no tags of its kind.
    using Field = LibraryGroupField;
    const wchar_t* why = noRoots                                             ? L"Library_Empty/Text"
                         : current_.filter || current_.mode == Mode::Folders ? nullptr
                         : current_.mode == Mode::Albums                     ? L"Library_AlbumsPending"
                         : current_.mode == Mode::Tracks                     ? L"Library_TracksPending"
                         : current_.field == Field::Artist                   ? L"Library_ArtistsPending"
                         : current_.field == Field::Composer                 ? L"Library_ComposersNone"
                         : current_.field == Field::Genre                    ? L"Library_GenresNone"
                                                                             : L"Library_YearsNone";
    if (total > 0 || !why) {
        EmptyText().Visibility(Visibility::Collapsed);
        return;
    }
    EmptyText().Text(tr(why));
    EmptyText().Visibility(Visibility::Visible);
}

void LibraryView::showNowPlaying(const ui::NowPlaying& was) {
    GoToPlayingButton().IsEnabled(ui::nowPlaying().file != 0);
    const auto mark = [&was](Windows::Foundation::IInspectable const& value) {
        if (const auto item = value.try_as<CamelPlayer::BrowseItem>()) get_self<BrowseItem>(item)->playingChanged(was);
    };
    std::vector<Windows::Foundation::IInspectable> sources{FolderList().ItemsSource(), FolderTree().ItemsSource(),
                                                           SearchAlbums().ItemsSource(), ArtistOwn().ItemsSource(),
                                                           ArtistGuest().ItemsSource()};
    // A paged collection is visited only through the rows it has made; reading it whole would load every page.
    if (current_.mode == Mode::Folders) {
        sources.push_back(AlbumGrid().ItemsSource());
        sources.push_back(FolderTracks().ItemsSource());
    }
    if (collection_)
        collection_->forEachItem(mark);
    else
        sources.push_back(RowList().ItemsSource());
    for (const auto& source : sources)
        if (const auto items = source.try_as<Windows::Foundation::Collections::IVector<Windows::Foundation::IInspectable>>())
            for (const auto& value : items) mark(value);
}

void LibraryView::setActive(bool active) {
    const bool reread =
        (current_.mode == Mode::AlbumDetail || current_.mode == Mode::Months) && Visibility() == Visibility::Visible;
    if (!refreshTimer_ || (!collection_ && !reread)) return;
    if (active) {
        refreshTimer_.Start();
        if (collection_) collection_->refresh();
    } else {
        refreshTimer_.Stop();
    }
}

void LibraryView::hide() {
    cancelArtwork();
    stopTreeRead();
    loading_.stop();
    if (refreshTimer_) refreshTimer_.Stop();
    ++generation_;
    collection_ = nullptr;
    AlbumGrid().ItemsSource(nullptr);
    RowList().ItemsSource(nullptr);
    FolderTree().ItemsSource(nullptr);
    FolderTracks().ItemsSource(nullptr);
    treeItems_ = nullptr;
    ArtistOwn().ItemsSource(nullptr);
    ArtistGuest().ItemsSource(nullptr);
}

void LibraryView::open(View view, bool push) {
    cancelArtwork();
    stopTreeRead();
    credits_.clear();
    DetailCover().Source(nullptr);
    DetailCoverFrame().Visibility(view.mode == Mode::AlbumDetail ? Visibility::Visible : Visibility::Collapsed);
    AlbumActions().Visibility(view.mode == Mode::AlbumDetail ? Visibility::Visible : Visibility::Collapsed);
    albumBadges_.open();
    AlbumFormats().Children().Clear();
    AlbumFormats().Visibility(Visibility::Collapsed);
    ListActions().Visibility(view.smartList() ? Visibility::Visible : Visibility::Collapsed);
    FolderActions().Visibility(view.mode == Mode::Folders && view.folder && !folderTree_ ? Visibility::Visible
                                                                                         : Visibility::Collapsed);
    ArtistFavoriteButton().Visibility(view.mode == Mode::Artist ? Visibility::Visible : Visibility::Collapsed);
    showArtistFavorite(false);
    const bool pictured = view.mode == Mode::Artist && view.filter && !view.filter->value.empty();
    ArtistPictureButton().Visibility(pictured ? Visibility::Visible : Visibility::Collapsed);
    ArtistPictureImage().Source(nullptr);
    PictureCredit().Visibility(Visibility::Collapsed);
    PictureConsent().IsOpen(false);
    PictureError().IsOpen(false);
    // The picture's menu offers no candidate and no Remove picture until the open artist's own lookup says so.
    RemovePictureItem().Visibility(Visibility::Collapsed);
    PictureCandidates().Items().Clear();
    PictureCandidates().Visibility(Visibility::Collapsed);
    if (pictured) {
        ArtistInitial().Text(ui::initialOf(view.title));
        ArtistPictureFrame().Background(Media::SolidColorBrush(ui::avatarColor(view.title)));
    }
    const auto heart = tr(view.field == LibraryGroupField::Composer ? L"Marks_FavoriteComposer" : L"Marks_FavoriteArtist");
    ToolTipService::SetToolTip(ArtistFavoriteButton(), box_value(heart));
    Automation::AutomationProperties::SetName(ArtistFavoriteButton(), heart);
    const bool named = view.field == LibraryGroupField::Artist || view.field == LibraryGroupField::Composer;
    FavoritesToggle().Visibility(
        view.mode == Mode::Groups && named && !view.fetch && !view.favoriteArtists ? Visibility::Visible : Visibility::Collapsed);
    FavoritesToggle().IsChecked(view.favoritesOnly);
    EmptyText().Visibility(Visibility::Collapsed);
    InitialsBar().Visibility(Visibility::Collapsed);
    restoreOffset_.reset();
    if (push) {
        back_.push_back(current_);
        if (const auto viewer = scrollViewerOf(listOf(current_.mode))) back_.back().offset = viewer.VerticalOffset();
    }
    current_ = std::move(view);
    ++generation_;
    months_.reset();
    monthsReading_ = false;
    HeaderTitle().Text(current_.title);
    HeaderDetail().Text(current_.detail);
    if (backChanged_) backChanged_(canGoBack());
    SearchGroups().Visibility(current_.mode == Mode::Search ? Visibility::Visible : Visibility::Collapsed);
    SearchAlbums().ItemsSource(nullptr);
    SearchArtists().ItemsSource(nullptr);
    ArtistTracksHeader().Visibility(Visibility::Collapsed);
    showListColumns(false);
    ArtistAlbums().Visibility(Visibility::Collapsed);
    ArtistOwn().ItemsSource(nullptr);
    ArtistGuest().ItemsSource(nullptr);
    fillSortChoices();
    // The ring of the view left goes with it; a list of the new one starts its own.
    loading_.stop();
    collection_ = nullptr;
    AlbumGrid().ItemsSource(nullptr);
    RowList().ItemsSource(nullptr);
    folderTiles_ = false;
    FolderTracks().ItemsSource(nullptr);
    FolderTracks().Visibility(Visibility::Collapsed);
    showList(current_.mode);
    showLayoutButton();
    switch (current_.mode) {
    case Mode::AlbumDetail:
        loadAlbumDetail();
        break;
    case Mode::Artist:
        loadArtist();
        break;
    case Mode::Folders:
        loadFolder();
        break;
    case Mode::Search:
        loadSearchGroups();
        startCollection();
        break;
    case Mode::Health:
        loadHealth();
        break;
    case Mode::Months:
        loadMonths();
        break;
    default:
        startCollection();
        break;
    }
}

void LibraryView::showList(Mode mode) {
    const bool tiles = mode == Mode::Groups && gridShown();
    const wchar_t* tile = mode == Mode::Albums   ? L"AlbumTemplate"
                          : mode == Mode::Months ? L"MonthTemplate"
                          : mode == Mode::Groups ? L"ArtistTileTemplate"
                                                 : L"FolderTileTemplate";
    if (const auto wanted = Resources().Lookup(box_value(tile)).as<DataTemplate>(); AlbumGrid().ItemTemplate() != wanted) {
        AlbumGrid().ItemTemplate(wanted);
        // Measured again from the first tile of the new kind, whose height is not the old one's.
        if (const auto panel = AlbumGrid().ItemsPanelRoot().try_as<ItemsWrapGrid>()) {
            panel.ItemWidth(std::numeric_limits<double>::quiet_NaN());
            panel.ItemHeight(std::numeric_limits<double>::quiet_NaN());
        }
    }
    AlbumGrid().Visibility(mode == Mode::Albums || mode == Mode::Months || tiles ? Visibility::Visible : Visibility::Collapsed);
    RowList().Visibility((mode == Mode::Groups && !tiles) || mode == Mode::Tracks || mode == Mode::AlbumDetail ||
                                 mode == Mode::Artist || mode == Mode::Search
                             ? Visibility::Visible
                             : Visibility::Collapsed);
    FolderList().Visibility(mode == Mode::Folders && !folderTree_ ? Visibility::Visible : Visibility::Collapsed);
    FolderTree().Visibility(mode == Mode::Folders && folderTree_ ? Visibility::Visible : Visibility::Collapsed);
    FolderTrail().Visibility(mode == Mode::Folders && current_.folder ? Visibility::Visible : Visibility::Collapsed);
    HealthView().Visibility(mode == Mode::Health ? Visibility::Visible : Visibility::Collapsed);
}

ListViewBase LibraryView::listOf(Mode mode) {
    if (mode == Mode::Albums || mode == Mode::Months || (mode == Mode::Groups && gridShown())) return AlbumGrid();
    if (mode == Mode::Folders)
        return folderTree_    ? FolderTree().as<ListViewBase>()
               : folderTiles_ ? AlbumGrid().as<ListViewBase>()
                              : FolderList().as<ListViewBase>();
    return RowList().as<ListViewBase>();
}

ui::GridPage LibraryView::gridPage() const {
    const bool groups = current_.mode == Mode::Groups;
    return ui::gridPageOf({.folders = current_.mode == Mode::Folders,
                           .artists = groups && current_.field == LibraryGroupField::Artist,
                           .composers = groups && current_.field == LibraryGroupField::Composer,
                           .tree = folderTree_,
                           .other = bool(current_.fetch) || current_.favoriteArtists});
}

bool LibraryView::gridShown() const {
    return ui::showsGrid(folderGrid_, artistGrid_, composerGrid_, gridPage());
}

// The button offers the other layout: a grid from the list, the list from the grid.
void LibraryView::showLayoutButton() {
    const bool offered = gridPage() != ui::GridPage::None;
    LayoutButton().Visibility(offered ? Visibility::Visible : Visibility::Collapsed);
    if (!offered) return;
    const bool grid = gridShown();
    LayoutIcon().Glyph(grid ? L"\xE8FD" : L"\xF0E2");
    const auto name = tr(grid ? L"Library_ShowList" : L"Library_ShowGrid");
    ToolTipService::SetToolTip(LayoutButton(), box_value(name));
    Automation::AutomationProperties::SetName(LayoutButton(), name);
}

void LibraryView::setGrids(bool folders, bool artists, bool composers, std::function<void(ui::GridPage, bool)> changed) {
    gridChanged_ = std::move(changed);
    const bool was = gridShown();
    folderGrid_ = folders;
    artistGrid_ = artists;
    composerGrid_ = composers;
    if (server_ && was != gridShown()) open(current_, false);
}

void LibraryView::setOrder(const camel::LibraryOrder& order, std::function<void(const camel::LibraryOrder&)> changed) {
    orderChanged_ = std::move(changed);
    const auto albumSort = AlbumSort(order.albums);
    const auto trackSort = TrackSort(order.tracks);
    if (albumSort == albumSort_ && order.albumsDescending == albumDescending_ && trackSort == trackSort_ &&
        order.tracksDescending == descending_)
        return;
    albumSort_ = albumSort;
    albumDescending_ = order.albumsDescending;
    trackSort_ = trackSort;
    descending_ = order.tracksDescending;
    if (server_ && (current_.mode == Mode::Albums || current_.mode == Mode::Tracks)) open(current_, false);
}

void LibraryView::keepOrder() const {
    if (orderChanged_)
        orderChanged_({.albums = camel::AlbumOrder(albumSort_),
                       .albumsDescending = albumDescending_,
                       .tracks = camel::TrackOrder(trackSort_),
                       .tracksDescending = descending_});
}

void LibraryView::OnLayoutClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    const auto page = gridPage();
    const bool grid = !gridShown();
    (page == ui::GridPage::Folders ? folderGrid_ : page == ui::GridPage::Artists ? artistGrid_ : composerGrid_) = grid;
    if (gridChanged_) gridChanged_(page, grid);
    open(current_, false);
}

void LibraryView::OnGoToPlayingClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    goToPlaying();
}

void LibraryView::goToPlaying() {
    const auto playing = ui::nowPlaying();
    if (!server_ || playing.file == 0) return;
    if (current_.mode == Mode::Albums && collection_ && !current_.fetch) {
        background([this, server = server_, playing, total = int64_t(collection_->Size()), favorites = current_.favoriteAlbums,
                    sort = albumSort_, descending = albumsReversed(), filter = current_.filter] {
            const auto index = server->albumPosition(sort, filter, favorites, playing.album, {}, descending);
            return std::function<void()>(
                [this, index, total] { index && *index < total ? scrollToIndex(*index) : openPlayingAlbum(); });
        });
        return;
    }
    if (current_.mode == Mode::Tracks && collection_ && !current_.fetch && !current_.smartList()) {
        background([this, server = server_, playing, total = int64_t(collection_->Size()), sort = trackSort_,
                    descending = descending_, filter = current_.filter] {
            const auto index = server->trackRowPosition(sort, descending, filter, playing.file);
            return std::function<void()>(
                [this, index, total] { index && *index < total ? scrollToIndex(*index) : openPlayingAlbum(); });
        });
        return;
    }
    if (current_.mode == Mode::Folders) {
        if (!playing.folders.empty()) return openPlayingFolder(playing.folders);
        background([this, server = server_, file = playing.file] {
            auto folders = server->fileFolders(file);
            return std::function<void()>([this, folders = std::move(folders)]() mutable {
                if (!folders.empty()) openPlayingFolder(std::move(folders));
            });
        });
        return;
    }
    if (current_.mode == Mode::AlbumDetail && current_.album == playing.album) {
        pendingTrack_ = playing.file;
        return selectPendingTrack(RowList());
    }
    openPlayingAlbum();
}

void LibraryView::openPlayingAlbum() {
    const auto playing = ui::nowPlaying();
    if (playing.album <= 0) return;
    pendingTrack_ = playing.file;
    View view;
    view.mode = Mode::AlbumDetail;
    view.album = playing.album;
    open(std::move(view), true);
}

void LibraryView::openPlayingFolder(std::vector<int64_t> folders) {
    pendingTrack_ = ui::nowPlaying().file;
    if (folderTree_) {
        openFolders_.insert(folders.begin(), folders.end());
        saveOpenFolders();
        if (treeRead_) return;
        if (!treeItems_) return loadFolder();
        selectPendingTrack(FolderTree());
        if (!pendingTrack_) return;
        if (const auto viewer = scrollViewerOf(FolderTree())) restoreOffset_ = viewer.VerticalOffset();
        readTree();
        return;
    }
    View view;
    view.mode = Mode::Folders;
    view.folder = folders.back();
    view.title = current_.title;
    open(std::move(view), true);
}

void LibraryView::scrollToIndex(int64_t index) {
    if (!collection_ || std::cmp_greater_equal(index, collection_->Size())) return;
    const auto list = listOf(current_.mode);
    const auto item = collection_->GetAt(uint32_t(index));
    list.ScrollIntoView(item, ScrollIntoViewAlignment::Leading);
    if (current_.mode == Mode::Tracks) list.SelectedItem(item);
}

void LibraryView::selectPendingTrack(ListViewBase const& list) {
    if (!pendingTrack_) return;
    const auto items = list.ItemsSource().try_as<Windows::Foundation::Collections::IVector<Windows::Foundation::IInspectable>>();
    if (!items) return;
    for (const auto& value : items) {
        if (ui::LibraryCollection::rowOf(value).file != pendingTrack_) continue;
        pendingTrack_ = 0;
        list.SelectedItem(value);
        // Rows just inserted (folders opened on the way) are measured first, or the list scrolls without drawing them.
        list.UpdateLayout();
        list.ScrollIntoView(value, ScrollIntoViewAlignment::Leading);
        // A folder's tracks under its tiles do not scroll of themselves: the grid holding them is brought round.
        if (list == FolderTracks())
            if (const auto row = list.ContainerFromItem(value).try_as<UIElement>()) row.StartBringIntoView();
        return;
    }
}

void LibraryView::restoreOffset() {
    const auto offset = std::exchange(restoreOffset_, std::nullopt);
    if (!offset || *offset <= 0) return;
    const auto list = listOf(current_.mode);
    list.UpdateLayout();
    if (const auto viewer = scrollViewerOf(list)) viewer.ChangeView(nullptr, *offset, nullptr, true);
}

void LibraryView::fillSortChoices() {
    populating_ = true;
    SortCombo().Items().Clear();
    std::vector<const wchar_t*> keys;
    int selected = 0;
    if (current_.mode == Mode::Albums) {
        keys = {L"Library_SortTitle", L"Library_SortArtist", L"Library_SortYear", L"Library_SortAdded"};
        selected = int(albumSort_);
    } else if (current_.mode == Mode::Tracks) {
        keys = {L"Library_SortTitle", L"Library_SortArtist",   L"Library_SortAlbum",
                L"Library_SortYear",  L"Library_SortDuration", L"Library_SortAdded"};
        selected = int(trackSort_);
    }
    if (current_.fetch || current_.smartList()) keys.clear(); // Home's and smart lists keep their own order
    for (const auto* key : keys) SortCombo().Items().Append(box_value(tr(key)));
    SortCombo().Visibility(keys.empty() ? Visibility::Collapsed : Visibility::Visible);
    if (!keys.empty()) SortCombo().SelectedIndex(selected);
    const bool sortable = current_.mode == Mode::Tracks && !current_.smartList() && !current_.fetch;
    const bool albums = current_.mode == Mode::Albums && !keys.empty() && server_ && server_->serves("albumDescending");
    OrderButton().Visibility(sortable || albums ? Visibility::Visible : Visibility::Collapsed);
    showOrder();
    TrackColumns().Visibility(sortable ? Visibility::Visible : Visibility::Collapsed);
    if (current_.mode == Mode::Tracks) showListColumns(!sortable, false, !current_.fetch);
    // The sorted column's header carries an arrow pointing the way it sorts, and says it in its name.
    const std::tuple<Button, TextBlock, FontIcon, TrackSort, const wchar_t*> columns[] = {
        {TitleColumn(), TitleColumnText(), TitleColumnArrow(), TrackSort::Title, L"Library_SortTitle"},
        {ArtistColumn(), ArtistColumnText(), ArtistColumnArrow(), TrackSort::Artist, L"Library_SortArtist"},
        {AlbumColumn(), AlbumColumnText(), AlbumColumnArrow(), TrackSort::Album, L"Library_SortAlbum"},
        {DurationColumn(), DurationColumnText(), DurationColumnArrow(), TrackSort::Duration, L"Library_SortDuration"}};
    for (const auto& [button, text, arrow, sort, key] : columns) {
        text.Text(tr(key));
        arrow.Glyph(descending_ ? L"\xE70D" : L"\xE70E");
        arrow.Visibility(sort == trackSort_ ? Visibility::Visible : Visibility::Collapsed);
        Automation::AutomationProperties::SetName(
            button, sort != trackSort_ ? tr(key)
                                       : ui::format(descending_ ? L"Library_SortedDescending" : L"Library_SortedAscending",
                                                    {std::wstring(tr(key))}));
    }
    populating_ = false;
}

void LibraryView::startCollection() {
    const Texts texts;
    auto server = server_;
    ui::BrowseFetch fetch;
    if (current_.fetch) {
        fetch = current_.fetch;
    } else if (current_.smart || !current_.month.empty()) {
        fetch = [server, texts, list = current_.smart, month = current_.month](int64_t offset, int64_t limit,
                                                                               std::optional<uint64_t> revision) {
            const auto page =
                list ? server->smartTracks(*list, offset, limit, revision) : server->monthTracks(month, offset, limit, revision);
            ui::BrowsePage out{page.revision, page.total, {}};
            for (const auto& t : page.tracks) {
                out.rows.push_back(trackRow(t, texts));
                out.rows.back().marks = true;
            }
            return out;
        };
    } else if (current_.favoriteAlbums) {
        fetch = [server, texts](int64_t offset, int64_t limit, std::optional<uint64_t> revision) {
            return albumPage(server->favoriteAlbums(offset, limit, revision), texts);
        };
    } else if (current_.mode == Mode::Albums) {
        fetch = [server, texts, sort = albumSort_, descending = albumsReversed(),
                 filter = current_.filter](int64_t offset, int64_t limit, std::optional<uint64_t> revision) {
            return albumPage(server->browseAlbums(sort, filter, offset, limit, revision, {}, descending), texts);
        };
    } else if (current_.favoriteArtists) {
        fetch = [server, texts](int64_t offset, int64_t limit, std::optional<uint64_t> revision) {
            return groupPage(server->favoriteArtists(offset, limit, revision), texts, true);
        };
    } else if (current_.mode == Mode::Groups) {
        fetch = [server, texts, field = current_.field, favorites = current_.favoritesOnly](int64_t offset, int64_t limit,
                                                                                            std::optional<uint64_t> revision) {
            return groupPage(server->browseGroups(field, favorites, offset, limit, revision), texts, false);
        };
    } else if (current_.mode == Mode::Search) {
        fetch = [server, texts, query = current_.query](int64_t offset, int64_t limit, std::optional<uint64_t> revision) {
            const auto page = server->searchTracks(query, offset, limit, revision);
            ui::BrowsePage out{page.revision, page.total, {}};
            for (const auto& t : page.tracks) {
                out.rows.push_back({t.id, t.path, titleOf(t.title, t.path, texts), ui::utf8(t.artist), ui::utf8(t.album),
                                    t.durationMs > 0 ? duration(t.durationMs) : hstring{}});
                out.rows.back().file = t.file;
            }
            return out;
        };
    } else {
        fetch = [server, texts, sort = trackSort_, descending = descending_,
                 filter = current_.filter](int64_t offset, int64_t limit, std::optional<uint64_t> revision) {
            const auto page = server->browseTrackRows(sort, descending, filter, offset, limit, revision);
            ui::BrowsePage out{page.revision, page.total, {}};
            for (const auto& t : page.tracks) {
                out.rows.push_back(trackRow(t, texts));
                out.rows.back().marks = true;
            }
            return out;
        };
    }
    fetch_ = fetch;
    collection_ = make_self<ui::LibraryCollection>(DispatcherQueue(), std::move(fetch));
    const auto source = collection_.as<Windows::Foundation::Collections::IObservableVector<Windows::Foundation::IInspectable>>();
    listOf(current_.mode).ItemsSource(source);
    loading_.start();
    collection_->start([this, collection = collection_.get()](int64_t total) {
        if (collection == collection_.get()) loading_.stop();
        showEmpty(total);
        showCount(total);
        loadInitials();
        restoreOffset();
    });
}

void LibraryView::checkAlbum() {
    if (albumChecking_ || !server_ || !albumRevision_) return;
    albumChecking_ = true;
    background([this, server = server_, album = current_.album, revision = albumRevision_] {
        bool gone = false;
        uint64_t seen = revision;
        try {
            server->smartTracks(SmartList::RecentlyAdded, 0, 1, revision);
        } catch (const LibraryRevisionChanged&) {
            try {
                seen = server->albumDetail(album).revision;
            } catch (const std::invalid_argument&) {
                gone = true;
            } catch (const std::exception&) {
                seen = revision;
            }
        } catch (const std::exception&) {
            seen = revision;
        }
        return std::function<void()>([this, album, gone, seen] {
            albumChecking_ = false;
            albumRevision_ = seen;
            if (gone && refreshTimer_.IsRunning()) leaveAlbum(album);
        });
    });
}

void LibraryView::leaveAlbum(int64_t album) {
    forgetAlbums({album});
    if (canGoBack())
        goBack();
    else
        show(L"albums", tr(L"Nav_Albums/Content"));
}

void LibraryView::loadAlbumDetail() {
    albumRevision_ = 0;
    albumChecking_ = false;
    // The album wall's thumbnail, so the cover needs no reading of the music storage.
    ui::loadArtwork(DetailCover(), server_, {ArtworkKind::Album, current_.album, {}}, detailArtwork_);
    detailTracks_.clear();
    background([this, server = server_, id = current_.album, texts = Texts{}] {
        auto detail = std::make_shared<LibraryAlbumDetail>(server->albumDetail(id));
        auto mergedFrom = std::make_shared<int64_t>(0);
        auto split = std::make_shared<bool>(false);
        try {
            if (server->serves("albumMerge")) *mergedFrom = server->albumsMergedInto(id);
            if (server->serves("trackCorrections")) *split = server->albumHasSplit(id);
        } catch (const std::exception& e) {
            camel::log::warn("album merges: %s", e.what());
        }
        // The album artist first, then every other track artist.
        std::vector<std::string> credits{detail->album.artist};
        for (const auto& t : detail->tracks)
            if (std::find(credits.begin(), credits.end(), t.artist) == credits.end()) credits.push_back(t.artist);
        auto parts = std::make_shared<std::vector<std::vector<LibraryNamePart>>>();
        try {
            *parts = server->creditParts(credits);
        } catch (const std::exception& e) {
            camel::log::warn("album credits: %s", e.what());
        }
        return std::function<void()>([this, detail, texts, credits, parts, mergedFrom, split] {
            const auto& a = detail->album;
            albumRevision_ = detail->revision;
            std::wstring info;
            if (a.year) info += L" · " + std::to_wstring(a.year);
            info += L" · " + std::wstring(counted(texts.tracks, a.tracks)) + L" · " + std::wstring(duration(a.durationMs));
            HeaderTitle().Text(orUnknown(a.title, texts));
            const auto openArtist = [this](hstring const& name) { showArtist(name, nullptr, true); };
            if (!parts->empty() && !a.artist.empty())
                ui::showCredit(HeaderDetail(), parts->front(), openArtist);
            else
                HeaderDetail().Text(ui::utf8(a.artist));
            Documents::Run rest;
            rest.Text(a.artist.empty() ? hstring(info.substr(3)) : hstring(info));
            HeaderDetail().Inlines().Append(rest);
            credits_.clear();
            for (size_t i = 1; i < parts->size(); ++i) credits_[credits[i]] = (*parts)[i];
            showAlbumFavorite(a.favorite);
            showAlbumFormats(detail->formats);
            const bool merges = server_ && server_->serves("albumMerge");
            AlbumMergeSeparator().Visibility(merges ? Visibility::Visible : Visibility::Collapsed);
            AlbumMergeItem().Visibility(merges ? Visibility::Visible : Visibility::Collapsed);
            AlbumUnmergeItem().Visibility(*mergedFrom > 0 ? Visibility::Visible : Visibility::Collapsed);
            AlbumUndoSplitItem().Visibility(*split ? Visibility::Visible : Visibility::Collapsed);
            if (*mergedFrom > 0) {
                Documents::Run merged;
                merged.Text(L" \x00B7 " + std::wstring(counted(texts.mergedFrom, *mergedFrom + 1)));
                HeaderDetail().Inlines().Append(merged);
            }
            auto items = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
            const bool oneArtist = std::all_of(detail->tracks.begin(), detail->tracks.end(), [&](const LibraryTrackRow& t) {
                return t.artist == detail->tracks.front().artist;
            });
            for (const auto& t : detail->tracks) items.Append(item(albumTrackRow(t, a.discs > 1, oneArtist, texts)));
            showListColumns(!oneArtist, true);
            detailTracks_ = std::move(detail->tracks);
            RowList().ItemsSource(items);
            restoreOffset();
            selectPendingTrack(RowList());
        });
    });
}

void LibraryView::loadArtist() {
    artistTracks_.clear();
    if (current_.filter && !current_.filter->value.empty()) loadArtistPicture(current_.filter->value, false);
    background([this, server = server_, filter = *current_.filter, texts = Texts{}] {
        auto page = std::make_shared<LibraryArtistPage>(server->artistPage(filter));
        std::vector<std::string> credits;
        for (const auto& t : page->songs)
            if (std::find(credits.begin(), credits.end(), t.artist) == credits.end()) credits.push_back(t.artist);
        auto parts = std::make_shared<std::vector<std::vector<LibraryNamePart>>>();
        try {
            *parts = server->creditParts(credits);
        } catch (const std::exception& e) {
            camel::log::warn("artist credits: %s", e.what());
        }
        return std::function<void()>([this, page, texts, credits, parts] {
            HeaderDetail().Text(counted(texts.tracks, page->tracks) + L" · " +
                                counted(texts.albums, page->albums.total + page->appearances.total));
            showArtistFavorite(page->favorite);
            credits_.clear();
            for (size_t i = 0; i < parts->size() && i < credits.size(); ++i) credits_[credits[i]] = (*parts)[i];
            const auto header = [](const wchar_t* key, int64_t total) { return tr(key) + L" · " + to_hstring(total); };
            const auto shown = [](bool visible) { return visible ? Visibility::Visible : Visibility::Collapsed; };
            ArtistTracksTitle().Text(header(L"Search_Tracks", page->tracks));
            ArtistTracksHeader().Visibility(shown(page->tracks > 0));
            showListColumns(page->tracks > 0);
            ArtistTracksAll().Visibility(shown(std::cmp_greater(page->tracks, page->songs.size())));
            auto items = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
            for (const auto& t : page->songs) {
                auto row = trackRow(t, texts);
                row.marks = true;
                items.Append(item(row));
            }
            artistTracks_ = std::move(page->songs);
            RowList().ItemsSource(items);
            const auto fill = [&](GridView const& list, Grid const& heading, TextBlock const& title, HyperlinkButton const& all,
                                  const LibraryAlbumPage& albums, const wchar_t* key) {
                auto cards = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
                const auto rows = albumPage(albums, texts).rows;
                for (const auto& row : rows) cards.Append(item(row));
                list.ItemsSource(cards);
                title.Text(header(key, albums.total));
                all.Visibility(shown(std::cmp_greater(albums.total, albums.albums.size())));
                heading.Visibility(shown(albums.total > 0));
                list.Visibility(shown(albums.total > 0));
            };
            fill(ArtistOwn(), ArtistOwnHeader(), ArtistOwnTitle(), ArtistOwnAll(), page->albums, L"Search_Albums");
            fill(ArtistGuest(), ArtistGuestHeader(), ArtistGuestTitle(), ArtistGuestAll(), page->appearances,
                 L"Artist_AppearsOn");
            ArtistAlbums().Visibility(shown(page->albums.total + page->appearances.total > 0));
            restoreOffset();
        });
    });
}

void LibraryView::loadHealth() {
    healthChecking_ = false;
    if (!server_->serves("libraryHealth")) {
        HealthSections().Children().Clear();
        TextBlock older;
        older.Text(tr(L"Health_OlderServer"));
        older.TextWrapping(TextWrapping::Wrap);
        HealthSections().Children().Append(older);
        return;
    }
    background([this, server = server_, generation = generation_] {
        std::shared_ptr<LibraryHealth> health;
        try {
            health = std::make_shared<LibraryHealth>(server->libraryHealth());
        } catch (const std::exception& e) {
            camel::log::warn("library health: %s", e.what());
        }
        return std::function<void()>([this, health, generation] {
            if (health && generation == generation_ && current_.mode == Mode::Health) showHealth(*health);
        });
    });
}

namespace {

std::wstring numbersText(const std::vector<LibraryNumberGap>& gaps) {
    const bool discs = std::ranges::any_of(gaps, [](const LibraryNumberGap& g) { return g.disc > 1; });
    std::wstring text;
    for (const auto& gap : gaps) {
        if (!text.empty()) text += L", ";
        text += (discs ? std::to_wstring(gap.disc) + L"-" : std::wstring()) + std::to_wstring(gap.number);
    }
    return text;
}

const wchar_t* damageKey(FileProblemKind kind) {
    switch (kind) {
    case FileProblemKind::Unreadable:
        return L"FileCheck_Unreadable";
    case FileProblemKind::CutShort:
        return L"FileCheck_CutShort";
    case FileProblemKind::ChecksumMismatch:
        return L"FileCheck_ChecksumMismatch";
    case FileProblemKind::None:
    case FileProblemKind::Damaged:
        break;
    }
    return L"FileCheck_Damaged";
}

} // namespace

void LibraryView::showHealth(const LibraryHealth& health) {
    healthRevision_ = health.revision;
    auto sections = HealthSections().Children();
    sections.Clear();
    const auto secondary = ui::themeBrush(ActualTheme(), L"TextFillColorSecondaryBrush");
    const auto lines = [&](hstring const& first, hstring const& second) {
        StackPanel row;
        row.Padding(ThicknessHelper::FromLengths(0, 4, 0, 4));
        TextBlock top;
        top.Text(first);
        top.TextTrimming(TextTrimming::CharacterEllipsis);
        row.Children().Append(top);
        if (!second.empty()) {
            TextBlock bottom;
            bottom.Text(second);
            bottom.TextTrimming(TextTrimming::CharacterEllipsis);
            bottom.Foreground(secondary);
            row.Children().Append(bottom);
        }
        Automation::AutomationProperties::SetName(row, second.empty() ? first : first + L", " + second);
        return row;
    };
    const auto section = [&](const wchar_t* key, int64_t count, size_t shown, const std::vector<StackPanel>& rows,
                             std::vector<std::function<void()>> actions) {
        if (!count) return;
        TextBlock header;
        header.Text(tr(key) + L" · " + to_hstring(count));
        header.Style(Application::Current()
                         .Resources()
                         .Lookup(box_value(L"BodyStrongTextBlockStyle"))
                         .as<winrt::Microsoft::UI::Xaml::Style>());
        header.Margin(ThicknessHelper::FromLengths(0, 12, 0, 0));
        Automation::AutomationProperties::SetHeadingLevel(header, Automation::Peers::AutomationHeadingLevel::Level2);
        sections.Append(header);
        if (std::cmp_less(shown, count)) {
            TextBlock more;
            more.Text(ui::format(L"Health_Shown", {std::to_wstring(shown), std::to_wstring(count)}));
            more.Foreground(secondary);
            sections.Append(more);
        }
        ListView list;
        list.SelectionMode(ListViewSelectionMode::None);
        list.IsItemClickEnabled(true);
        Automation::AutomationProperties::SetName(list, tr(key));
        for (const auto& row : rows) list.Items().Append(row);
        list.ItemClick([actions = std::move(actions)](auto&& sender, ItemClickEventArgs const& e) {
            uint32_t index = 0;
            if (sender.template as<ListView>().Items().IndexOf(e.ClickedItem(), index) && index < actions.size() &&
                actions[index])
                actions[index]();
        });
        sections.Append(list);
    };
    const auto openAlbum = [this](int64_t id, std::string title) {
        return [this, id, title = std::move(title)] { showAlbum(id, ui::utf8(title), nullptr, true); };
    };
    {
        std::vector<StackPanel> rows;
        std::vector<std::function<void()>> actions;
        for (const auto& [a, folder] : health.noCover) {
            rows.push_back(lines(ui::utf8(a.title) + L" \x2014 " + ui::utf8(a.artist), ui::utf8(folder)));
            actions.emplace_back(openAlbum(a.id, a.title));
        }
        section(L"Health_NoCover", health.noCoverCount, health.noCover.size(), rows, std::move(actions));
    }
    {
        std::vector<StackPanel> rows;
        std::vector<std::function<void()>> actions;
        for (const auto& t : health.untagged) {
            std::wstring lacks;
            for (const auto& [missing, key] : {std::pair{t.title, L"Health_Title"}, std::pair{t.artist, L"Health_Artist"},
                                               std::pair{t.albumName, L"Health_Album"}})
                if (missing) lacks += (lacks.empty() ? L"" : std::wstring(tr(L"Health_Separator"))) + std::wstring(tr(key));
            const auto name = t.track.title.empty() ? std::filesystem::path(camel::toWide(t.track.path)).filename().wstring()
                                                    : camel::toWide(t.track.title);
            rows.push_back(lines(hstring(name), ui::format(L"Health_Lacks", {lacks}) + L" · " + ui::utf8(t.track.path)));
            actions.push_back(t.album ? std::function<void()>(openAlbum(t.album, t.track.album)) : nullptr);
        }
        section(L"Health_Untagged", health.untaggedCount, health.untagged.size(), rows, std::move(actions));
    }
    {
        std::vector<StackPanel> rows;
        std::vector<std::function<void()>> actions;
        for (const auto& n : health.numbering) {
            const auto& [album, folder] = n.album;
            std::wstring what;
            if (!n.missing.empty()) what = ui::format(L"Health_Missing", {numbersText(n.missing)}).c_str();
            if (!n.repeated.empty())
                what += (what.empty() ? L"" : L" · ") + std::wstring(ui::format(L"Health_Repeated", {numbersText(n.repeated)}));
            if (!folder.empty()) what += L" · " + camel::toWide(folder);
            rows.push_back(lines(ui::utf8(album.title) + L" \x2014 " + ui::utf8(album.artist), hstring(what)));
            actions.emplace_back(openAlbum(album.id, album.title));
        }
        section(L"Health_Numbering", health.numberingCount, health.numbering.size(), rows, std::move(actions));
    }
    {
        std::vector<StackPanel> rows;
        std::vector<std::function<void()>> actions;
        const bool here = server_ && server_->filesHere();
        for (const auto& f : health.unreadable) {
            rows.push_back(lines(ui::utf8(f.path), tr(f.damaged ? damageKey(*f.damaged) : L"Health_ScanUnread")));
            actions.push_back(
                here ? std::function<void()>([path = std::filesystem::path(camel::toWide(f.path))] { ui::showInFolder(path); })
                     : nullptr);
        }
        section(L"Health_Unreadable", health.unreadableCount, health.unreadable.size(), rows, std::move(actions));
    }
    if (!health.duplicates.empty()) showDuplicates(health.duplicates, health.duplicatesCount);
    const int64_t total =
        health.noCoverCount + health.untaggedCount + health.numberingCount + health.unreadableCount + health.duplicatesCount;
    HeaderDetail().Text(total ? ui::counted(L"Health_Items", total) : hstring{});
    if (!total) {
        TextBlock nothing;
        nothing.Text(tr(L"Health_Nothing"));
        nothing.TextWrapping(TextWrapping::Wrap);
        nothing.Foreground(secondary);
        sections.Append(nothing);
    }
}

void LibraryView::showDuplicates(const std::vector<LibraryDuplicateGroup>& groups, int64_t count) {
    auto sections = HealthSections().Children();
    const auto secondary = ui::themeBrush(ActualTheme(), L"TextFillColorSecondaryBrush");
    TextBlock header;
    header.Text(tr(L"Health_Duplicates") + L" · " + to_hstring(count));
    header.Style(Application::Current()
                     .Resources()
                     .Lookup(box_value(L"BodyStrongTextBlockStyle"))
                     .as<winrt::Microsoft::UI::Xaml::Style>());
    header.Margin(ThicknessHelper::FromLengths(0, 12, 0, 0));
    Automation::AutomationProperties::SetHeadingLevel(header, Automation::Peers::AutomationHeadingLevel::Level2);
    sections.Append(header);
    for (const auto& group : groups) {
        StackPanel panel;
        panel.Spacing(4);
        panel.Padding(ThicknessHelper::FromLengths(0, 8, 0, 4));
        const auto& first = group.copies.front().track;
        TextBlock title;
        title.Text(ui::utf8(first.title) + L" \x2014 " + ui::utf8(first.artist));
        panel.Children().Append(title);
        TextBlock kind;
        kind.Text(tr(group.identical ? L"Health_Identical" : L"Health_Likely"));
        kind.Foreground(secondary);
        kind.TextWrapping(TextWrapping::Wrap);
        panel.Children().Append(kind);
        const bool settled = std::ranges::any_of(group.copies, [](const LibraryDuplicate& c) { return c.hidden; });
        std::vector<int64_t> ids;
        ids.reserve(group.copies.size());
        for (const auto& copy : group.copies) ids.push_back(copy.track.id);
        for (const auto& copy : group.copies) {
            Grid row;
            row.ColumnSpacing(12);
            row.Padding(ThicknessHelper::FromLengths(12, 0, 0, 0));
            row.ColumnDefinitions().Append(ColumnDefinition());
            ColumnDefinition buttonColumn;
            buttonColumn.Width(GridLengthHelper::Auto());
            row.ColumnDefinitions().Append(buttonColumn);
            StackPanel lines;
            wchar_t size[32]{};
            swprintf_s(size, L"%.1f MB", double(copy.size) / (1024.0 * 1024.0));
            std::wstring what = std::wstring(formatLabel({copy.track.format, copy.bitsPerSample, copy.sampleRate, 1})) + L" · " +
                                size + L" · " + std::wstring(ui::counted(L"Health_Plays", copy.plays));
            if (copy.hidden) what += L" · " + std::wstring(tr(L"Health_Hidden"));
            TextBlock top;
            top.Text(hstring(what));
            lines.Children().Append(top);
            TextBlock path;
            path.Text(ui::utf8(copy.track.path));
            path.TextTrimming(TextTrimming::CharacterEllipsis);
            path.Foreground(secondary);
            ToolTipService::SetToolTip(path, box_value(ui::utf8(copy.track.path)));
            lines.Children().Append(path);
            row.Children().Append(lines);
            Button act;
            act.VerticalAlignment(VerticalAlignment::Center);
            Grid::SetColumn(act, 1);
            if (!settled) {
                act.Content(box_value(tr(L"Health_KeepOnly")));
                act.Click([this, keep = copy.track.id, ids](auto&&, auto&&) {
                    background([this, server = server_, keep, ids] {
                        std::optional<hstring> failure;
                        try {
                            server->hideDuplicates(keep, ids);
                        } catch (const std::exception& e) {
                            failure = ui::failureText(e);
                            camel::log::warn("duplicates: %s", e.what());
                        }
                        return std::function<void()>([this, failure] {
                            if (failure) return changeFailed_(*failure);
                            if (current_.mode == Mode::Health) loadHealth();
                        });
                    });
                });
                row.Children().Append(act);
            } else if (copy.hidden) {
                act.Content(box_value(tr(L"Health_ShowAgain")));
                act.Click([this, id = copy.track.id](auto&&, auto&&) {
                    background([this, server = server_, id] {
                        std::optional<hstring> failure;
                        try {
                            server->showDuplicates({id});
                        } catch (const std::exception& e) {
                            failure = ui::failureText(e);
                            camel::log::warn("duplicates: %s", e.what());
                        }
                        return std::function<void()>([this, failure] {
                            if (failure) return changeFailed_(*failure);
                            if (current_.mode == Mode::Health) loadHealth();
                        });
                    });
                });
                row.Children().Append(act);
            }
            Automation::AutomationProperties::SetName(
                act, (act.Content() ? unbox_value_or<hstring>(act.Content(), L"") : hstring{}) + L", " + path.Text());
            Automation::AutomationProperties::SetName(row, hstring(what) + L", " + path.Text());
            panel.Children().Append(row);
        }
        sections.Append(panel);
    }
}

void LibraryView::setFolderTree(bool on) {
    if (folderTree_ == on) return;
    folderTree_ = on;
    if (!server_ || current_.mode != Mode::Folders) return;
    View view;
    view.mode = Mode::Folders;
    view.title = current_.folder && !back_.empty() ? back_.front().title : current_.title;
    back_.clear();
    open(std::move(view), false);
}

void LibraryView::readTree() {
    stopTreeRead();
    treeRead_.emplace();
    background([this, server = server_, open = openFolders_, token = *treeRead_, texts = Texts{}] {
        auto read = std::make_shared<FoldersRead>(readFolders(*server, {}, 0, open, token));
        auto rows = std::make_shared<std::vector<ui::BrowseRow>>(treeRows(read->tree, texts));
        return std::function<void()>([this, read, rows, open, token] {
            if (token.cancelled()) return;
            treeRead_.reset();
            if (read->failed && treeItems_) return;
            if (open != openFolders_) return readTree();
            std::vector<Windows::Foundation::IInspectable> items;
            items.reserve(rows->size());
            for (const auto& row : *rows) items.push_back(item(row));
            treeItems_ = single_threaded_observable_vector(std::move(items));
            treeTracks_ = std::move(read->tree.tracks);
            const auto selected = FolderTree().SelectedItem();
            FolderTree().ItemsSource(treeItems_);
            if (selected) selectTreeRow(ui::LibraryCollection::rowOf(selected));
            restoreOffset();
            selectPendingTrack(FolderTree());
            pendingTrack_ = 0;
        });
    });
}

void LibraryView::selectTreeRow(const ui::BrowseRow& row) {
    for (const auto& value : treeItems_) {
        const auto& shown = ui::LibraryCollection::rowOf(value);
        if (shown.id == row.id && shown.folder == row.folder && shown.value == row.value) return FolderTree().SelectedItem(value);
    }
}

void LibraryView::stopTreeRead() {
    if (treeRead_) treeRead_->cancel();
    treeRead_.reset();
}

void LibraryView::expandTree(CamelPlayer::BrowseItem const& node) {
    auto* self = get_self<BrowseItem>(node);
    self->setExpanded(true);
    const int64_t folder = self->row().id;
    background([this, server = server_, items = treeItems_, open = openFolders_, node, folder, depth = self->row().depth + 1,
                read = treeReads_.start(folder), texts = Texts{}] {
        auto tree = std::make_shared<ui::TreeLines>(readFolders(*server, folder, depth, open, {}).tree);
        auto rows = std::make_shared<std::vector<ui::BrowseRow>>(treeRows(*tree, texts));
        return std::function<void()>([this, items, node, folder, read, tree, rows] {
            uint32_t at = 0;
            if (items != treeItems_ || !treeItems_.IndexOf(node, at) || !get_self<BrowseItem>(node)->row().expanded ||
                !treeReads_.current(folder, read))
                return;
            for (const auto& row : *rows) treeItems_.InsertAt(++at, item(row));
            for (auto& [id, tracks] : tree->tracks) treeTracks_.insert_or_assign(id, std::move(tracks));
        });
    });
}

void LibraryView::toggleTree(CamelPlayer::BrowseItem const& node) {
    auto* self = get_self<BrowseItem>(node);
    if (!self->row().folder || !treeItems_) return;
    if (!self->row().expanded) {
        openFolders_.insert(self->row().id);
        expandTree(node);
    } else {
        // Folders open inside stay remembered, so they open again with it.
        openFolders_.erase(self->row().id);
        self->setExpanded(false);
        uint32_t at = 0;
        if (treeItems_.IndexOf(node, at))
            while (at + 1 < treeItems_.Size() && ui::LibraryCollection::rowOf(treeItems_.GetAt(at + 1)).depth > self->row().depth)
                treeItems_.RemoveAt(at + 1);
    }
    saveOpenFolders();
}

std::optional<uint32_t> LibraryView::treeParent(uint32_t index) const {
    const auto depth = ui::LibraryCollection::rowOf(treeItems_.GetAt(index)).depth;
    while (index-- > 0)
        if (ui::LibraryCollection::rowOf(treeItems_.GetAt(index)).depth < depth) return index;
    return std::nullopt;
}

void LibraryView::playTree(CamelPlayer::BrowseItem const& node) {
    const auto& row = get_self<BrowseItem>(node)->row();
    if (row.folder) {
        queueFolder(row.id, false, true);
        return;
    }
    uint32_t at = 0;
    if (!treeItems_ || !treeItems_.IndexOf(node, at)) return;
    const auto parent = treeParent(at);
    if (!parent) return;
    const auto found = treeTracks_.find(ui::LibraryCollection::rowOf(treeItems_.GetAt(*parent)).id);
    if (found == treeTracks_.end()) return;
    playFolderTrack(found->second, row.id);
}

void LibraryView::playFolderTrack(const std::vector<LibraryTrackRow>& folder, int64_t track) {
    const auto found = std::ranges::find(folder, track, &LibraryTrackRow::id);
    if (found == folder.end()) return;
    if (!folderPlaysOn_ || !server_) return playTracks(folder, size_t(found - folder.begin()));
    // The track's own folder plays at once from it on; reading a library folder of tens of thousands of tracks and
    // queueing them takes seconds, so they follow.
    auto own = std::make_shared<const std::vector<LibraryTrackRow>>(found, folder.end());
    playTracks(*own, 0);
    appendFolderRest(std::move(own));
}

winrt::fire_and_forget LibraryView::appendFolderRest(std::shared_ptr<const std::vector<LibraryTrackRow>> own) {
    auto weak = get_weak();
    auto queue = DispatcherQueue();
    const auto server = server_;
    const auto play = ++folderRestPlay_;
    co_await winrt::resume_background();
    auto rest = std::make_shared<std::vector<LibraryTrackRow>>();
    try {
        *rest = server->folderTracksFrom(own->front().id);
    } catch (const std::exception& e) {
        camel::log::warn("library view: %s", e.what());
        co_return;
    }
    if (rest->size() <= own->size() ||
        !std::ranges::equal(*own, std::ranges::subrange(rest->begin(), rest->begin() + ptrdiff_t(own->size())), {},
                            &LibraryTrackRow::id, &LibraryTrackRow::id))
        co_return;
    rest->erase(rest->begin(), rest->begin() + ptrdiff_t(own->size()));
    // Only onto the queue the click made, once the Server holds it (it may still be opening the first track); another
    // play or change to the queue meanwhile means the rest no longer belongs there. Entries show the spelling the scan
    // stored, so they are matched by their library files.
    const auto holdsOwn = [&] {
        std::vector<int64_t> queued;
        for (const auto& entry : server->snapshot().queue.entries.get())
            if (!entry.automatic) queued.push_back(entry.file);
        return std::ranges::equal(queued, *own, {}, {}, [](const LibraryTrackRow& t) { return t.track.file; });
    };
    constexpr int kChecks = 150; // 15 s, as long as a sleeping NAS can take to open the first track
    for (int check = 0; !holdsOwn(); ++check) {
        if (check == kChecks) co_return;
        co_await winrt::resume_after(std::chrono::milliseconds(100));
    }
    // A double click starts two of these for the one queue the window kept, and both see it at once.
    queue.TryEnqueue([weak, rest, play] {
        if (const auto self = weak.get(); self && self->folderRestPlay_ == play) self->queueTracks(*rest, false);
    });
}

void LibraryView::saveOpenFolders() const {
    std::ofstream file(camel::dataDirectory() / L"folder-tree-open", std::ios::trunc);
    for (const auto id : openFolders_) file << id << '\n';
}

void LibraryView::OnTreeTapped(Windows::Foundation::IInspectable const& sender, Input::TappedRoutedEventArgs const&) {
    if (selecting()) return;
    if (const auto node = sender.as<FrameworkElement>().DataContext().try_as<CamelPlayer::BrowseItem>()) toggleTree(node);
}

void LibraryView::OnTreeDoubleTapped(Windows::Foundation::IInspectable const& sender,
                                     Input::DoubleTappedRoutedEventArgs const& e) {
    const auto node = sender.as<FrameworkElement>().DataContext().try_as<CamelPlayer::BrowseItem>();
    if (!node) return;
    // The first click of the two opened or closed the folder; playing it leaves it as it was.
    if (get_self<BrowseItem>(node)->row().folder) toggleTree(node);
    playTree(node);
    e.Handled(true);
}

// On the Folders grid the folder's own tracks follow its subfolders' tiles as the list's rows follow them: Down from the
// last row of tiles goes on to the first track.
void LibraryView::OnTilesKeyDown(Windows::Foundation::IInspectable const&, Input::KeyRoutedEventArgs const& e) {
    if (!folderTiles_ || e.Key() != Windows::System::VirtualKey::Down || FolderTracks().Items().Size() == 0) return;
    const auto tile = e.OriginalSource().try_as<GridViewItem>();
    const auto last = AlbumGrid().ContainerFromIndex(int32_t(AlbumGrid().Items().Size()) - 1).try_as<UIElement>();
    if (!tile || !last) return;
    const auto top = [this](UIElement const& element) { return element.TransformToVisual(AlbumGrid()).TransformPoint({}).Y; };
    if (top(tile) < top(last)) return;
    const auto first = FolderTracks().ContainerFromIndex(0).try_as<Control>();
    e.Handled(first ? first.Focus(FocusState::Keyboard) : FolderTracks().Focus(FocusState::Keyboard));
}

// Up from the first track, and Shift+Tab from any, go back to the tile last focused.
void LibraryView::OnFolderTracksKeyDown(Windows::Foundation::IInspectable const&, Input::KeyRoutedEventArgs const& e) {
    if (!folderTiles_) return;
    const auto key = e.Key();
    const bool up = key == Windows::System::VirtualKey::Up &&
                    FolderTracks().IndexFromContainer(e.OriginalSource().try_as<DependencyObject>()) == 0;
    const bool back = key == Windows::System::VirtualKey::Tab && GetKeyState(VK_SHIFT) < 0;
    if (up || back) e.Handled(AlbumGrid().Focus(FocusState::Keyboard));
}

void LibraryView::OnTreeKeyDown(Windows::Foundation::IInspectable const&, Input::KeyRoutedEventArgs const& e) {
    const auto container = e.OriginalSource().try_as<ListViewItem>();
    const auto node = container ? container.Content().try_as<CamelPlayer::BrowseItem>() : nullptr;
    if (!node || !treeItems_) return;
    const auto& row = get_self<BrowseItem>(node)->row();
    switch (e.Key()) {
    case Windows::System::VirtualKey::Enter:
        playTree(node);
        break;
    case Windows::System::VirtualKey::Right:
        if (!row.folder || row.expanded) return;
        toggleTree(node);
        break;
    case Windows::System::VirtualKey::Left: {
        if (row.folder && row.expanded) {
            toggleTree(node);
            break;
        }
        uint32_t at = 0;
        if (!treeItems_.IndexOf(node, at)) return;
        if (const auto parent = treeParent(at)) {
            FolderTree().SelectedIndex(int32_t(*parent));
            if (const auto target = FolderTree().ContainerFromIndex(int32_t(*parent)).try_as<Control>())
                target.Focus(FocusState::Keyboard);
        }
        break;
    }
    default:
        return;
    }
    e.Handled(true);
}

void LibraryView::loadFolder() {
    if (folderTree_) {
        FolderTree().ItemsSource(nullptr);
        treeTracks_.clear();
        if (!openFoldersRead_) {
            std::ifstream file(camel::dataDirectory() / L"folder-tree-open");
            for (int64_t id = 0; file >> id;) openFolders_.insert(id);
            openFoldersRead_ = true;
        }
        treeItems_ = nullptr;
        readTree();
        return;
    }
    FolderList().ItemsSource(nullptr);
    FolderTrail().ItemsSource(nullptr);
    folderTrail_.clear();
    folderTracks_.clear();
    background([this, server = server_, folder = current_.folder, texts = Texts{}] {
        auto listing = std::make_shared<LibraryFolderListing>(server->browseFolder(folder));
        return std::function<void()>([this, listing, texts] {
            auto items = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
            for (const auto& child : listing->folders) {
                ui::BrowseRow row{child.id, child.path, ui::utf8(child.name), ui::utf8(child.location)};
                row.folder = true;
                items.Append(item(row));
            }
            const bool discs = std::ranges::any_of(listing->tracks, [](const auto& t) { return t.disc > 1; });
            for (const auto& t : listing->tracks) items.Append(item(folderTrackRow(t, discs, texts)));
            folderTracks_ = listing->tracks;
            folderTiles_ = folderGrid_ && !listing->folders.empty();
            if (folderTiles_) {
                auto tracks = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
                const uint32_t count = items.Size();
                for (auto i = uint32_t(listing->folders.size()); i < count; ++i) tracks.Append(items.GetAt(i));
                while (items.Size() > listing->folders.size()) items.RemoveAtEnd();
                FolderList().Visibility(Visibility::Collapsed);
                AlbumGrid().Visibility(Visibility::Visible);
                AlbumGrid().ItemsSource(items);
                FolderTracks().ItemsSource(tracks);
                FolderTracks().Visibility(tracks.Size() ? Visibility::Visible : Visibility::Collapsed);
            } else {
                FolderList().ItemsSource(items);
            }
            restoreOffset();
            selectPendingTrack(folderTiles_ ? FolderTracks().as<ListViewBase>() : FolderList().as<ListViewBase>());
            if (listing->trail.empty()) return;
            folderTrail_ = ui::folderTrail(listing->trail, winrt::to_string(tr(L"Nav_Folders/Content")));
            auto names = single_threaded_vector<Windows::Foundation::IInspectable>();
            std::wstring path;
            for (const auto& step : folderTrail_) {
                names.Append(box_value(ui::utf8(step.name)));
                path += (path.empty() ? L"" : L" › ") + std::wstring(ui::utf8(step.name));
            }
            FolderTrail().ItemsSource(names);
            Automation::AutomationProperties::SetName(FolderTrail(), ui::format(L"Library_FolderPath", {path}));
            HeaderTitle().Text(ui::utf8(folderTrail_.back().name));
        });
    });
}

void LibraryView::playTracks(const std::vector<LibraryTrackRow>& tracks, size_t index) {
    if (!submit_ || index >= tracks.size()) return;
    ++plays_;
    Command command;
    command.kind = CommandKind::QueueReplace;
    for (const auto& t : tracks) command.sources.emplace_back(t.path);
    command.index = index;
    camel::measure::markPlayRequested();
    submit_(std::move(command));
}

void LibraryView::queueTracks(const std::vector<LibraryTrackRow>& tracks, bool playNext) {
    if (!submit_ || tracks.empty()) return;
    Command command;
    command.kind = playNext ? CommandKind::QueuePlayNext : CommandKind::QueueAdd;
    for (const auto& track : tracks) command.sources.emplace_back(track.path);
    submit_(std::move(command));
}

void LibraryView::queueAlbum(int64_t album, bool playNext) {
    if (!server_ || album <= 0) return;
    command([this, server = server_, album, playNext] {
        auto tracks = server->albumDetail(album).tracks;
        return std::function<void()>([this, tracks = std::move(tracks), playNext] { queueTracks(tracks, playNext); });
    });
}

void LibraryView::playAlbum(int64_t album) {
    if (!server_ || album <= 0) return;
    command([this, server = server_, album, play = ++plays_] {
        auto tracks = server->albumDetail(album).tracks;
        return std::function<void()>([this, tracks = std::move(tracks), play] {
            if (play == plays_) playTracks(tracks, 0);
        });
    });
}

void LibraryView::queueItem(const ui::BrowseRow& row, bool playNext) {
    if (current_.mode == Mode::Folders && row.folder) {
        queueFolder(row.id, playNext);
    } else if (current_.mode == Mode::AlbumDetail || current_.mode == Mode::Artist) {
        const auto& tracks = current_.mode == Mode::Artist ? artistTracks_ : detailTracks_;
        const auto track = std::find_if(tracks.begin(), tracks.end(), [&](const auto& t) { return t.id == row.id; });
        if (track != tracks.end()) queueTracks({*track}, playNext);
    } else if ((current_.mode == Mode::Tracks || current_.mode == Mode::Folders || current_.mode == Mode::Search) &&
               !row.value.empty()) {
        Command command;
        command.kind = playNext ? CommandKind::QueuePlayNext : CommandKind::QueueAdd;
        command.sources.emplace_back(row.value);
        if (submit_) submit_(std::move(command));
    }
}

void LibraryView::queueFolder(int64_t folder, bool playNext, bool playNow) {
    if (!server_ || folder <= 0) return;
    command([this, server = server_, folder, playNext, playNow, play = playNow ? ++plays_ : plays_] {
        auto tracks = server->folderTracks(folder);
        return std::function<void()>([this, tracks = std::move(tracks), playNext, playNow, play]() mutable {
            if (!playNow) return queueTracks(tracks, playNext);
            if (play != plays_) return;
            if (!folderPlaysOn_ || tracks.empty()) return playTracks(tracks, 0);
            // The folder plays at once and the folders after it follow, as for a track chosen in it.
            auto own = std::make_shared<const std::vector<LibraryTrackRow>>(std::move(tracks));
            playTracks(*own, 0);
            appendFolderRest(std::move(own));
        });
    });
}

std::optional<PlaylistSource> LibraryView::sourceOf(Target target, Mode mode, LibraryGroupField field, const ui::BrowseRow& row) {
    using Kind = PlaylistSource::Kind;
    if (target == Target::Albums) {
        if (row.id) return PlaylistSource{Kind::Album, row.id, {}, {}};
    } else if (target == Target::Artists || mode == Mode::Groups) {
        if (row.value.empty()) return std::nullopt;
        if (row.composer) return PlaylistSource{Kind::Composer, 0, {}, row.value};
        if (target == Target::Artists || field == LibraryGroupField::Artist)
            return PlaylistSource{Kind::Artist, 0, {}, row.value};
        if (field == LibraryGroupField::Composer) return PlaylistSource{Kind::Composer, 0, {}, row.value};
        if (field == LibraryGroupField::Genre) return PlaylistSource{Kind::Genre, 0, {}, row.value};
        size_t used = 0;
        try {
            const auto year = std::stoll(row.value, &used);
            if (used == row.value.size() && year) return PlaylistSource{Kind::Year, year, {}, {}};
        } catch (const std::exception&) {
        }
    } else if (mode == Mode::Folders && row.folder) {
        if (row.id) return PlaylistSource{Kind::Folder, row.id, {}, {}};
    } else if (row.file) {
        return PlaylistSource{Kind::Track, 0, {row.file}, {}};
    }
    return std::nullopt;
}

std::function<std::vector<ui::BrowseRow>()>
LibraryView::selectionRows(ListViewBase const& list, Windows::Foundation::IInspectable const& clicked, bool paged) const {
    if (!ui::actsOnSelection(list, list.Items(), clicked))
        return [row = ui::LibraryCollection::rowOf(clicked)] { return std::vector<ui::BrowseRow>{row}; };
    std::vector<std::pair<int64_t, int64_t>> ranges; // first index, count
    for (const auto& range : list.SelectedRanges()) ranges.emplace_back(range.FirstIndex(), int64_t(range.Length()));
    if (paged && fetch_) {
        // The rows at those indexes in the library state the list shows; a library changed since refuses the action.
        return [ranges, fetch = fetch_, revision = collection_ ? collection_->revision() : std::nullopt] {
            std::vector<ui::BrowseRow> rows;
            for (const auto& [first, count] : ranges)
                for (int64_t offset = first; offset < first + count; offset += 500) {
                    auto page = fetch(offset, std::min<int64_t>(500, first + count - offset), revision);
                    rows.insert(rows.end(), page.rows.begin(), page.rows.end());
                    if (page.rows.empty()) break;
                }
            return rows;
        };
    }
    std::vector<ui::BrowseRow> rows;
    const auto items = list.Items();
    for (const auto& [first, count] : ranges)
        for (int64_t i = first; i < first + count && std::cmp_less(i, items.Size()); ++i)
            rows.push_back(ui::LibraryCollection::rowOf(items.GetAt(uint32_t(i))));
    return [rows] { return rows; };
}

ui::SourceFetch LibraryView::menuSources() const {
    if (!menuItem_ || !menuList_) return {};
    return [rows = selectionRows(menuList_, menuItem_, menuPaged_), target = menuTarget_, mode = current_.mode,
            field = current_.field] {
        std::vector<PlaylistSource> sources;
        for (const auto& row : rows())
            if (auto source = sourceOf(target, mode, field, row)) sources.push_back(std::move(*source));
        return sources;
    };
}

void LibraryView::queueSelection(bool playNext) {
    if (!menuItem_ || !menuList_ || !server_) return;
    command([this, server = server_, rows = selectionRows(menuList_, menuItem_, menuPaged_),
             folders = current_.mode == Mode::Folders, playNext] {
        std::vector<LibraryTrackRow> tracks;
        for (const auto& row : rows()) {
            if (folders && row.folder) {
                const auto below = server->folderTracks(row.id);
                tracks.insert(tracks.end(), below.begin(), below.end());
            } else if (!row.value.empty()) {
                LibraryTrackRow track;
                track.path = row.value;
                tracks.push_back(std::move(track));
            }
        }
        return std::function<void()>([this, tracks = std::move(tracks), playNext] { queueTracks(tracks, playNext); });
    });
}

void LibraryView::markSelection(bool favorite) {
    if (!menuItem_ || !menuList_ || !submit_) return;
    command(
        [this, rows = selectionRows(menuList_, menuItem_, menuPaged_), favorite, paged = menuPaged_, generation = generation_] {
            std::vector<LibraryTrackKey> tracks;
            for (const auto& row : rows())
                if (row.file && !row.folder) tracks.push_back({row.file});
            return std::function<void()>([this, tracks = std::move(tracks), favorite, paged, generation] {
                if (tracks.empty()) return;
                submit_(ui::favoriteCommand(tracks, favorite));
                if (generation != generation_) return;
                if (paged) {
                    reloadWhenIdle();
                    return;
                }
                for (const auto& value : menuList_.Items()) {
                    auto* item = get_self<BrowseItem>(value.as<CamelPlayer::BrowseItem>());
                    if (std::ranges::find(tracks, LibraryTrackKey{item->row().file}) != tracks.end()) item->setFavorite(favorite);
                }
            });
        });
}

void LibraryView::resetSelection() {
    if (!menuItem_ || !menuList_ || !submit_) return;
    background([this, rows = selectionRows(menuList_, menuItem_, menuPaged_)] {
        std::vector<LibraryTrackKey> tracks;
        for (const auto& row : rows())
            if (row.file && !row.folder && std::ranges::find(tracks, LibraryTrackKey{row.file}) == tracks.end())
                tracks.push_back({row.file});
        return std::function<void()>([this, tracks = std::move(tracks)] {
            if (!tracks.empty()) confirmReset(tracks);
        });
    });
}

winrt::fire_and_forget LibraryView::scanNow(std::shared_ptr<IServer> server, std::optional<int64_t> folder,
                                            Microsoft::UI::Xaml::XamlRoot root) {
    if (!server) co_return;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    auto started = LibraryScanStart::Running;
    try {
        started = server->scanLibraryNow(folder);
    } catch (const std::exception& e) {
        camel::log::warn("scan now: %s", e.what());
        co_return;
    }
    if (started != LibraryScanStart::Offline) co_return;
    co_await foreground;
    ContentDialog dialog;
    ui::placeDialog(dialog, root);
    dialog.Title(box_value(tr(L"Library_ScanOfflineTitle")));
    TextBlock text;
    text.Text(tr(folder ? L"Library_ScanFolderOffline" : L"Library_ScanAllOffline"));
    text.TextWrapping(TextWrapping::Wrap);
    dialog.Content(text);
    dialog.CloseButtonText(tr(L"Library_ScanOfflineClose"));
    co_await ui::showDialog(dialog);
}

winrt::fire_and_forget LibraryView::confirmReset(std::vector<LibraryTrackKey> tracks) {
    auto strong = get_strong();
    ContentDialog dialog;
    ui::placeDialog(dialog, XamlRoot());
    dialog.Title(box_value(tr(L"Library_ResetStatisticsTitle")));
    dialog.Content(box_value(ui::counted(L"Library_ResetStatisticsText", int64_t(tracks.size()))));
    dialog.PrimaryButtonText(tr(L"Library_ResetStatisticsPrimary"));
    dialog.CloseButtonText(tr(L"Playlist_Cancel"));
    dialog.DefaultButton(ContentDialogButton::Close);
    if (co_await ui::showDialog(dialog) != ContentDialogResult::Primary || !submit_) co_return;
    Command command;
    command.kind = CommandKind::ResetPlayStatistics;
    command.tracks = std::move(tracks);
    submit_(std::move(command));
}

void LibraryView::markAlbums(bool favorite) {
    if (!menuItem_ || !menuList_ || !submit_) return;
    background([this, rows = selectionRows(menuList_, menuItem_, menuPaged_), favorite, paged = menuPaged_] {
        std::vector<int64_t> albums;
        for (const auto& row : rows())
            if (row.id) albums.push_back(row.id);
        return std::function<void()>([this, albums = std::move(albums), favorite, paged] {
            if (albums.empty()) return;
            submit_(ui::albumFavoriteCommand(albums, favorite));
            if (paged) {
                reloadWhenIdle();
                return;
            }
            for (const auto& value : menuList_.Items()) {
                auto* item = get_self<BrowseItem>(value.as<CamelPlayer::BrowseItem>());
                if (std::ranges::find(albums, item->row().id) != albums.end()) item->setFavorite(favorite);
            }
        });
    });
}

void LibraryView::markArtists(bool favorite) {
    if (!menuItem_ || !menuList_ || !submit_) return;
    const auto field = menuTarget_ == Target::Artists ? LibraryGroupField::Artist : current_.field;
    command([this, rows = selectionRows(menuList_, menuItem_, menuPaged_), field, favorite, paged = menuPaged_,
             generation = generation_] {
        std::vector<LibraryGroupFilter> artists;
        for (const auto& row : rows())
            if (!row.value.empty()) artists.push_back({row.composer ? LibraryGroupField::Composer : field, row.value});
        return std::function<void()>([this, artists = std::move(artists), favorite, paged, generation] {
            if (artists.empty()) return;
            submit_(ui::artistFavoriteCommand(artists, favorite));
            if (paged && generation == generation_) reloadWhenIdle();
        });
    });
}

void LibraryView::reloadWhenIdle() {
    background([this, server = server_] {
        server->waitIdle();
        return std::function<void()>([this] {
            if (collection_) collection_->refresh();
        });
    });
}

std::function<std::vector<ui::BrowseRow>()> LibraryView::listRows() const {
    return [fetch = fetch_] {
        std::vector<ui::BrowseRow> rows;
        if (!fetch) return rows;
        for (int64_t offset = 0;;) {
            auto page = fetch(offset, 500, std::nullopt);
            rows.insert(rows.end(), page.rows.begin(), page.rows.end());
            offset += int64_t(page.rows.size());
            if (page.rows.empty() || offset >= page.total) return rows;
        }
    };
}

// Replaces the queue with the whole list: its tracks, or the tracks of its albums in album order.
void LibraryView::playList(bool shuffle) {
    if (!submit_ || !server_) return;
    command([server = server_, rows = listRows(), albums = current_.favoriteAlbums, shuffle, play = ++plays_, this] {
        std::vector<std::string> paths;
        if (albums) {
            std::vector<int64_t> ids;
            for (const auto& row : rows()) ids.push_back(row.id);
            paths = server->albumTrackPaths(ids);
        } else {
            for (const auto& row : rows())
                if (!row.value.empty()) paths.push_back(row.value);
        }
        if (shuffle) std::ranges::shuffle(paths, std::mt19937{std::random_device{}()});
        return std::function<void()>([this, paths = std::move(paths), play] {
            if (paths.empty() || play != plays_) return;
            Command command;
            command.kind = CommandKind::QueueReplace;
            for (const auto& path : paths) command.sources.emplace_back(path);
            camel::measure::markPlayRequested();
            submit_(std::move(command));
        });
    });
}

void LibraryView::OnPlayListClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    playList(false);
}

void LibraryView::OnShuffleListClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    playList(true);
}

void LibraryView::loadArtistPicture(const std::string& name, bool allowed) {
    pictureToken_.cancel();
    pictureToken_ = {};
    if (!allowed) PictureConsent().IsOpen(server_->snapshot().settings.artistPictures == camel::OnlineLookup::Ask);
    background([server = server_, name, token = pictureToken_, allowed, this] {
        if (allowed)
            ui::consentApplied([&] { return server->snapshot().settings.artistPictures == camel::OnlineLookup::Allowed; }, token);
        auto picture = std::make_shared<ArtistPicture>(server->artistPicture(name, true, token));
        return std::function<void()>([this, picture] { showArtistPicture(*picture); });
    });
}

void LibraryView::showArtistPicture(const ArtistPicture& picture) {
    if (!current_.filter) return;
    const auto& name = current_.filter->value;
    if (picture.chosen || picture.found)
        ui::loadArtwork(ArtistPictureImage(), server_, {ArtworkKind::Artist, 0, {}, name}, pictureToken_);
    else
        ArtistPictureImage().Source(nullptr);

    PictureCredit().Visibility(ui::showPictureCredit(PictureCredit(), picture) ? Visibility::Visible : Visibility::Collapsed);

    RemovePictureItem().Visibility(picture.chosen ? Visibility::Visible : Visibility::Collapsed);
    const auto candidates = PictureCandidates();
    candidates.Items().Clear();
    for (const auto& candidate : picture.candidates) {
        RadioMenuFlyoutItem item;
        hstring text = ui::utf8(candidate.description.empty() ? candidate.name : candidate.name + " — " + candidate.description);
        if (candidate.albums) text = text + L" · " + ui::format(L"Library_CandidateAlbums", {std::to_wstring(candidate.albums)});
        item.Text(text);
        item.IsChecked(candidate.mbid == picture.mbid);
        item.Click([this, name, mbid = candidate.mbid](auto&&, auto&&) {
            changeArtistPicture(
                [name, mbid, token = pictureToken_](IServer& server) { return server.chooseArtistCandidate(name, mbid, token); },
                L"Library_PictureLookupFailed");
        });
        candidates.Items().Append(item);
    }
    candidates.Visibility(!picture.chosen && picture.candidates.size() > 1 ? Visibility::Visible : Visibility::Collapsed);
}

void LibraryView::changeArtistPicture(std::function<ArtistPicture(IServer&)> change, const wchar_t* failure) {
    PictureError().IsOpen(false);
    background([server = server_, change = std::move(change), failure, this] {
        std::shared_ptr<ArtistPicture> picture;
        try {
            picture = std::make_shared<ArtistPicture>(change(*server));
        } catch (const std::exception& e) {
            camel::log::warn("artist picture: %s", e.what());
        }
        return std::function<void()>([this, picture, failure] {
            if (picture) {
                showArtistPicture(*picture);
            } else if (failure) {
                PictureError().Message(tr(failure));
                PictureError().IsOpen(true);
            }
        });
    });
}

void LibraryView::OnChoosePictureClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (!current_.filter || !window_) return;
    constexpr COMDLG_FILTERSPEC kPictures[] = {{L"JPEG, PNG, WebP", L"*.jpg;*.jpeg;*.png;*.webp"}};
    const auto chosen = ui::pickFile(window_(), kPictures);
    if (!chosen) return;
    const std::filesystem::path& file = *chosen;
    changeArtistPicture(
        [name = current_.filter->value, file](IServer& server) {
            std::error_code ec;
            if (std::filesystem::file_size(file, ec) > kMaxArtworkBytes || ec) throw std::invalid_argument("not a picture");
            std::ifstream in(file, std::ios::binary);
            const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
            return server.setArtistPicture(name, bytes);
        },
        L"Library_PictureUnreadable");
}

void LibraryView::OnRemovePictureClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (!current_.filter) return;
    changeArtistPicture([name = current_.filter->value](IServer& server) { return server.removeArtistPicture(name); }, nullptr);
}

void LibraryView::OnAllowPicturesClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    PictureConsent().IsOpen(false);
    if (answerArtistPictures_) answerArtistPictures_(true);
    if (current_.mode == Mode::Artist && current_.filter) loadArtistPicture(current_.filter->value, true);
}

void LibraryView::OnRefusePicturesClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    PictureConsent().IsOpen(false);
    if (answerArtistPictures_) answerArtistPictures_(false);
}

// A playlist named after the list, holding what it lists now.
void LibraryView::OnSaveListClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (!savePlaylist_) return;
    const auto title = current_.title;
    savePlaylist_(
        [rows = listRows(), albums = current_.favoriteAlbums] {
            std::vector<PlaylistSource> sources;
            for (const auto& row : rows()) {
                if (albums)
                    sources.push_back({PlaylistSource::Kind::Album, row.id, {}, {}});
                else if (row.file)
                    sources.push_back({PlaylistSource::Kind::Track, 0, {row.file}, {}});
            }
            return sources;
        },
        camel::toUtf8(std::wstring_view(title.c_str(), title.size())));
}

void LibraryView::showAlbumFormats(const std::vector<LibraryAlbumFormat>& formats) {
    if (&formats != &albumBadges_.formats()) albumBadges_.set(formats);
    AlbumFormats().Children().Clear();
    for (const auto& f : formats) {
        const auto label = formatLabel(f);
        if (label.empty()) continue;
        Border badge;
        badge.Padding({8, 2, 8, 2});
        badge.CornerRadius({10, 10, 10, 10});
        badge.BorderThickness({1, 1, 1, 1});
        const auto resources = Application::Current().Resources();
        badge.Background(ui::themeBrush(ActualTheme(), L"ControlFillColorSecondaryBrush"));
        badge.BorderBrush(ui::themeBrush(ActualTheme(), L"ControlStrokeColorDefaultBrush"));
        TextBlock text;
        text.Text(label);
        text.Style(resources.Lookup(box_value(L"CaptionTextBlockStyle")).as<Microsoft::UI::Xaml::Style>());
        badge.Child(text);
        if (formats.size() > 1) ToolTipService::SetToolTip(badge, box_value(ui::counted(L"Library_Tracks", f.tracks)));
        AlbumFormats().Children().Append(badge);
    }
    AlbumFormats().Visibility(AlbumFormats().Children().Size() ? Visibility::Visible : Visibility::Collapsed);
}

void LibraryView::showAlbumFavorite(bool favorite) {
    AlbumFavoriteButton().IsChecked(favorite);
    AlbumFavoriteIcon().Glyph(favorite ? L"\xE00B" : L"\xE006");
}

void LibraryView::OnFavoriteClick(Windows::Foundation::IInspectable const& sender, RoutedEventArgs const&) {
    ui::rowFavoriteClicked(sender, submit_);
}

void LibraryView::OnAlbumFavoriteClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    const bool favorite = AlbumFavoriteButton().IsChecked() && AlbumFavoriteButton().IsChecked().Value();
    showAlbumFavorite(favorite);
    if (submit_ && current_.album) submit_(ui::albumFavoriteCommand({current_.album}, favorite));
}

void LibraryView::showArtistFavorite(bool favorite) {
    ArtistFavoriteButton().IsChecked(favorite);
    ArtistFavoriteIcon().Glyph(favorite ? L"\xE00B" : L"\xE006");
}

void LibraryView::OnArtistFavoriteClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    const bool favorite = ArtistFavoriteButton().IsChecked() && ArtistFavoriteButton().IsChecked().Value();
    showArtistFavorite(favorite);
    if (submit_ && current_.filter)
        submit_(ui::artistFavoriteCommand({{current_.filter->field, current_.filter->value}}, favorite));
}

void LibraryView::OnFavoritesOnlyClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    current_.favoritesOnly = FavoritesToggle().IsChecked().Value();
    open(current_, false);
}

void LibraryView::showMenu(MenuFlyout const& menu, FrameworkElement const& element, Input::ContextRequestedEventArgs const& e) {
    Primitives::FlyoutShowOptions options;
    if (Windows::Foundation::Point point; e.TryGetPosition(element, point)) options.Position(point);
    menu.ShowAt(element, options);
    e.Handled(true);
}

void LibraryView::OnRowContextRequested(UIElement const& sender, Input::ContextRequestedEventArgs const& e) {
    const auto element = sender.as<FrameworkElement>();
    const auto item = element.DataContext().try_as<CamelPlayer::BrowseItem>();
    if (!item) return;
    const auto& row = ui::LibraryCollection::rowOf(item);
    const bool group = current_.mode == Mode::Groups && !row.value.empty();
    if (!group && !item.IsTrack() && (current_.mode != Mode::Folders || !item.IsFolder())) return;
    menuRow_ = row;
    menuItem_ = item;
    menuList_ = current_.mode == Mode::Folders && folderTiles_ && item.IsTrack()  ? FolderTracks().as<ListViewBase>()
                : current_.mode == Mode::Folders || current_.mode == Mode::Groups ? listOf(current_.mode)
                                                                                  : RowList().as<ListViewBase>();
    menuTarget_ = Target::Rows;
    menuPaged_ = current_.mode == Mode::Groups || current_.mode == Mode::Tracks || current_.mode == Mode::Search;
    if (!rowMenu_) {
        rowMenu_ = MenuFlyout();
        MenuFlyoutItem playNow;
        playNow.Text(tr(L"Library_MenuPlayNow"));
        FontIcon playIcon;
        playIcon.Glyph(L"\xE768");
        playNow.Icon(playIcon);
        playNow.Click([this](auto&&, auto&&) { queueFolder(menuRow_.id, false, true); });
        rowMenu_.Items().Append(playNow);
        for (const auto& [key, glyph, playNext] :
             {std::tuple{L"Library_MenuPlayNext", L"\xE893", true}, std::tuple{L"Library_MenuAddQueue", L"\xE710", false}}) {
            MenuFlyoutItem entry;
            entry.Text(tr(key));
            FontIcon icon;
            icon.Glyph(glyph);
            entry.Icon(icon);
            entry.Click([this, playNext](auto&&, auto&&) { queueSelection(playNext); });
            rowMenu_.Items().Append(entry);
        }
        if (playlistMenu_) playlistMenu_(rowMenu_, [this] { return menuSources(); });
        rowMarks_ = ui::appendFavoriteMenu(rowMenu_, [this](bool favorite) { markSelection(favorite); });
        MenuFlyoutItem reset;
        reset.Text(tr(L"Library_MenuResetStatistics"));
        FontIcon resetIcon;
        resetIcon.Glyph(L"\xE72C");
        reset.Icon(resetIcon);
        reset.Click([this](auto&&, auto&&) { resetSelection(); });
        rowMenu_.Items().Append(reset);
        rowMarks_.push_back(reset);
        rowArtistMarks_ = ui::appendArtistFavoriteMenu(rowMenu_, [this](bool favorite) { markArtists(favorite); });
        for (const auto& entry :
             ui::appendFileDetailsMenu(rowMenu_, [this] { ui::openFileDetails(menuRow_.value, menuRow_.title); }))
            rowMarks_.push_back(entry);
        rowScanSeparator_ = MenuFlyoutSeparator();
        rowMenu_.Items().Append(rowScanSeparator_);
        rowScan_ = MenuFlyoutItem();
        rowScan_.Text(tr(L"Library_MenuScanFolder"));
        FontIcon scanIcon;
        scanIcon.Glyph(L"\xE895");
        rowScan_.Icon(scanIcon);
        rowScan_.Click([this](auto&&, auto&&) { scanNow(server_, menuRow_.id, XamlRoot()); });
        rowMenu_.Items().Append(rowScan_);
        rowFixSeparator_ = MenuFlyoutSeparator();
        rowMenu_.Items().Append(rowFixSeparator_);
        const auto fix = [this](const wchar_t* key, const wchar_t* glyph, const std::function<void()>& act) {
            MenuFlyoutItem entry;
            entry.Text(tr(key));
            FontIcon icon;
            icon.Glyph(glyph);
            entry.Icon(icon);
            entry.Click([act](auto&&, auto&&) { act(); });
            rowMenu_.Items().Append(entry);
            return entry;
        };
        rowSplit_ = fix(L"Library_SplitTracks", L"\xE8C6", [this] { splitSelection(); });
        rowSetDisc_ = fix(L"Library_SetDisc", L"\xE958", [this] { setSelectionDisc(false); });
        rowRestoreDisc_ = fix(L"Library_RestoreDisc", L"\xE7A7", [this] { setSelectionDisc(true); });
    }
    const bool fixes = current_.mode == Mode::AlbumDetail && item.IsTrack() && server_ && server_->serves("trackCorrections");
    for (const MenuFlyoutItemBase& entry : {MenuFlyoutItemBase(rowFixSeparator_), MenuFlyoutItemBase(rowSplit_),
                                            MenuFlyoutItemBase(rowSetDisc_), MenuFlyoutItemBase(rowRestoreDisc_)})
        entry.Visibility(fixes ? Visibility::Visible : Visibility::Collapsed);
    // A scan already running leaves the folder's scan unavailable until it ends.
    const bool folderRow = menuRow_.folder && current_.mode == Mode::Folders;
    rowScanSeparator_.Visibility(folderRow ? Visibility::Visible : Visibility::Collapsed);
    rowScan_.Visibility(folderRow ? Visibility::Visible : Visibility::Collapsed);
    if (folderRow) {
        rowScan_.IsEnabled(true);
        background([server = server_, scan = rowScan_] {
            const bool scanning = server->libraryScanProgress().scans > 0;
            return std::function<void()>([scan, scanning] { scan.IsEnabled(!scanning); });
        });
    }
    for (const auto& entry : rowMarks_) entry.Visibility(item.IsTrack() ? Visibility::Visible : Visibility::Collapsed);
    const bool named = group && (row.composer || current_.field == LibraryGroupField::Artist);
    for (const auto& entry : rowArtistMarks_) entry.Visibility(named ? Visibility::Visible : Visibility::Collapsed);
    ui::labelArtistFavoriteMenu(rowArtistMarks_, row.composer);
    // Groups have no queue actions; their first playlist entry follows a separator that is hidden with them.
    const auto queueVisibility = group ? Visibility::Collapsed : Visibility::Visible;
    rowMenu_.Items().GetAt(0).Visibility(menuRow_.folder ? Visibility::Visible : Visibility::Collapsed);
    for (uint32_t i = 1; i < 4 && i < rowMenu_.Items().Size(); ++i) rowMenu_.Items().GetAt(i).Visibility(queueVisibility);
    if (group && current_.field == LibraryGroupField::Year && !sourceOf(Target::Rows, Mode::Groups, LibraryGroupField::Year, row))
        return;
    showMenu(rowMenu_, element, e);
}

void LibraryView::OnCardContextRequested(UIElement const& sender, Input::ContextRequestedEventArgs const& e) {
    const auto element = sender.as<FrameworkElement>();
    const auto item = element.DataContext().try_as<CamelPlayer::BrowseItem>();
    if (!item || !playlistMenu_) return;
    const bool artist = unbox_value_or<hstring>(element.Tag(), L"") == L"artist";
    if (!sourceOf(artist ? Target::Artists : Target::Albums, current_.mode, current_.field, ui::LibraryCollection::rowOf(item)))
        return;
    menuItem_ = item;
    menuTarget_ = artist ? Target::Artists : Target::Albums;
    menuPaged_ = !artist && current_.mode == Mode::Albums;
    uint32_t index = 0;
    menuList_ = artist                          ? SearchArtists().as<ListViewBase>()
                : current_.mode == Mode::Search ? SearchAlbums().as<ListViewBase>()
                : current_.mode == Mode::Artist
                    ? (ArtistOwn().Items().IndexOf(item, index) ? ArtistOwn() : ArtistGuest()).as<ListViewBase>()
                    : AlbumGrid().as<ListViewBase>();
    if (!cardMenu_) {
        cardMenu_ = MenuFlyout();
        playlistMenu_(cardMenu_, [this] { return menuSources(); });
        cardMenu_.Items().RemoveAt(0); // the separator before the playlist entries
        cardMarksFirst_ = cardMenu_.Items().Size();
        ui::appendAlbumFavoriteMenu(cardMenu_, [this](bool favorite) { markAlbums(favorite); });
        cardArtistMarks_ = ui::appendArtistFavoriteMenu(cardMenu_, [this](bool favorite) { markArtists(favorite); });
        cardMergeSeparator_ = MenuFlyoutSeparator();
        cardMerge_ = MenuFlyoutItem();
        cardMerge_.Text(tr(L"Library_MergeAlbums/Text"));
        cardMerge_.Click([this](auto&&, auto&&) {
            if (menuItem_) mergeAlbum(ui::LibraryCollection::rowOf(menuItem_).id, ui::LibraryCollection::rowOf(menuItem_).title);
        });
        cardUnmerge_ = MenuFlyoutItem();
        cardUnmerge_.Text(tr(L"Library_Unmerge/Text"));
        cardUnmerge_.Click([this](auto&&, auto&&) {
            if (menuItem_) unmergeAlbum(ui::LibraryCollection::rowOf(menuItem_).id);
        });
        cardUndoSplit_ = MenuFlyoutItem();
        cardUndoSplit_.Text(tr(L"Library_UndoSplit/Text"));
        cardUndoSplit_.Click([this](auto&&, auto&&) {
            if (menuItem_) undoSplit(ui::LibraryCollection::rowOf(menuItem_).id);
        });
        for (const MenuFlyoutItemBase& entry : {MenuFlyoutItemBase(cardMergeSeparator_), MenuFlyoutItemBase(cardMerge_),
                                                MenuFlyoutItemBase(cardUnmerge_), MenuFlyoutItemBase(cardUndoSplit_)})
            cardMenu_.Items().Append(entry);
    }
    for (uint32_t i = cardMarksFirst_; i < cardMenu_.Items().Size() - uint32_t(cardArtistMarks_.size()); ++i)
        cardMenu_.Items().GetAt(i).Visibility(artist ? Visibility::Collapsed : Visibility::Visible);
    for (const auto& entry : cardArtistMarks_) entry.Visibility(artist ? Visibility::Visible : Visibility::Collapsed);
    const bool merges = !artist && server_ && server_->serves("albumMerge");
    cardMergeSeparator_.Visibility(merges ? Visibility::Visible : Visibility::Collapsed);
    cardMerge_.Visibility(merges ? Visibility::Visible : Visibility::Collapsed);
    cardUnmerge_.Visibility(Visibility::Collapsed);
    cardUndoSplit_.Visibility(Visibility::Collapsed);
    if (merges)
        background(
            [server = server_, album = ui::LibraryCollection::rowOf(item).id, unmerge = cardUnmerge_, undo = cardUndoSplit_] {
                const bool merged = server->albumsMergedInto(album) > 0;
                const bool split = server->serves("trackCorrections") && server->albumHasSplit(album);
                return std::function<void()>([merged, split, unmerge, undo] {
                    unmerge.Visibility(merged ? Visibility::Visible : Visibility::Collapsed);
                    undo.Visibility(split ? Visibility::Visible : Visibility::Collapsed);
                });
            });
    showMenu(cardMenu_, element, e);
}

void LibraryView::OnItemContextRequested(UIElement const& sender, Input::ContextRequestedEventArgs const& e) {
    const auto container = e.OriginalSource().try_as<ContentControl>();
    if (!container || !e.OriginalSource().try_as<Primitives::SelectorItem>()) return;
    const auto root = container.ContentTemplateRoot().try_as<UIElement>();
    if (!root) return;
    if (sender == SearchArtists() ||
        sender.as<ItemsControl>().ItemTemplate() == Resources().Lookup(box_value(L"AlbumTemplate")).as<DataTemplate>())
        OnCardContextRequested(root, e);
    else
        OnRowContextRequested(root, e);
}

void LibraryView::OnMergeAlbumClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    mergeAlbum(current_.album, HeaderTitle().Text());
}

void LibraryView::OnUnmergeAlbumClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    unmergeAlbum(current_.album);
}

void LibraryView::OnUndoSplitClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    undoSplit(current_.album);
}

// The selected tracks of the album's page move to an album of their own, named as the user types (OP-R138).
winrt::fire_and_forget LibraryView::splitSelection() {
    auto strong = get_strong();
    if (!server_ || !menuItem_ || !menuList_) co_return;
    auto server = server_;
    auto rows = selectionRows(menuList_, menuItem_, false);
    ContentDialog dialog;
    ui::placeDialog(dialog, XamlRoot());
    dialog.Title(box_value(tr(L"Library_SplitTitle")));
    StackPanel content;
    content.Spacing(12);
    TextBlock note;
    note.Text(tr(L"Library_SplitNote"));
    note.TextWrapping(TextWrapping::Wrap);
    content.Children().Append(note);
    TextBox name;
    name.Header(box_value(tr(L"Library_SplitName")));
    name.Text(HeaderTitle().Text());
    name.SelectAll();
    content.Children().Append(name);
    dialog.Content(content);
    dialog.PrimaryButtonText(tr(L"Library_SplitPrimary"));
    dialog.CloseButtonText(tr(L"Reset_Cancel"));
    dialog.DefaultButton(ContentDialogButton::Primary);
    // The album's own title would join the tracks to it again.
    const auto own = camel::toUtf8(std::wstring(HeaderTitle().Text()));
    const auto usable = [own](hstring const& text) {
        const auto typed = trimmed(camel::toUtf8(std::wstring(text)));
        return !typed.empty() && typed != own;
    };
    dialog.IsPrimaryButtonEnabled(usable(name.Text()));
    name.TextChanged([shown = winrt::make_weak(dialog), usable](auto&& sender, auto&&) {
        if (const auto open = shown.get()) open.IsPrimaryButtonEnabled(usable(sender.template as<TextBox>().Text()));
    });
    if (co_await ui::showDialog(dialog) != ContentDialogResult::Primary) co_return;
    const auto title = trimmed(camel::toUtf8(std::wstring(name.Text())));
    if (title.empty()) co_return;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::vector<int64_t> tracks;
    for (const auto& row : rows())
        if (row.id && !row.folder) tracks.push_back(row.id);
    std::optional<hstring> failure;
    try {
        if (!tracks.empty()) server->splitTracks(tracks, title);
    } catch (const std::exception& e) {
        failure = ui::failureText(e);
        camel::log::warn("split tracks: %s", e.what());
    }
    co_await foreground;
    if (failure) {
        changeFailed_(*failure);
        co_return;
    }
    announce(ui::format(L"Library_SplitDone", {camel::toWide(title)}));
    open(current_, false);
}

// A disc number for the selected tracks in place of what their tags or folders give, or back to that.
winrt::fire_and_forget LibraryView::setSelectionDisc(bool restore) {
    auto strong = get_strong();
    if (!server_ || !menuItem_ || !menuList_) co_return;
    auto server = server_;
    auto rows = selectionRows(menuList_, menuItem_, false);
    std::optional<int64_t> disc;
    if (!restore) {
        ContentDialog dialog;
        ui::placeDialog(dialog, XamlRoot());
        dialog.Title(box_value(tr(L"Library_SetDiscTitle")));
        NumberBox number;
        number.Header(box_value(tr(L"Library_SetDiscNumber")));
        number.Minimum(1);
        number.Maximum(999);
        number.Value(1);
        number.SpinButtonPlacementMode(NumberBoxSpinButtonPlacementMode::Inline);
        dialog.Content(number);
        dialog.PrimaryButtonText(tr(L"Library_SetDiscPrimary"));
        dialog.CloseButtonText(tr(L"Reset_Cancel"));
        dialog.DefaultButton(ContentDialogButton::Primary);
        if (co_await ui::showDialog(dialog) != ContentDialogResult::Primary || std::isnan(number.Value())) co_return;
        disc = std::clamp<int64_t>(int64_t(number.Value()), 1, 999);
    }
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::vector<int64_t> tracks;
    for (const auto& row : rows())
        if (row.id && !row.folder) tracks.push_back(row.id);
    std::optional<hstring> failure;
    try {
        if (!tracks.empty()) server->setTrackDisc(tracks, disc);
    } catch (const std::exception& e) {
        failure = ui::failureText(e);
        camel::log::warn("set disc: %s", e.what());
    }
    co_await foreground;
    if (failure) {
        changeFailed_(*failure);
        co_return;
    }
    announce(tr(disc ? L"Library_DiscSetDone" : L"Library_DiscRestoredDone"));
    open(current_, false);
}

void LibraryView::forgetAlbums(const std::vector<int64_t>& gone) {
    std::erase_if(back_, [&](const View& view) {
        return view.mode == Mode::AlbumDetail && std::ranges::find(gone, view.album) != gone.end();
    });
}

winrt::fire_and_forget LibraryView::undoSplit(int64_t album) {
    auto strong = get_strong();
    if (!server_ || !album) co_return;
    auto server = server_;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::optional<hstring> failure;
    try {
        server->undoSplit(album);
    } catch (const std::exception& e) {
        failure = ui::failureText(e);
        camel::log::warn("undo split: %s", e.what());
    }
    if (failure) {
        co_await foreground;
        changeFailed_(*failure);
        co_return;
    }
    bool gone = false;
    try {
        gone = server->albumDetail(album).tracks.empty();
    } catch (const std::exception&) {
        gone = true;
    }
    co_await foreground;
    announce(tr(L"Library_UndoSplitDone"));
    if (gone) forgetAlbums({album});
    if (!gone || current_.mode != Mode::AlbumDetail || current_.album != album)
        open(current_, false);
    else
        leaveAlbum(album);
}

namespace {

hstring mergeRowText(const std::string& title, const std::string& artist, int64_t tracks, const CountText& count) {
    std::wstring text(ui::utf8(title));
    if (!artist.empty()) text += L" \x2014 " + std::wstring(ui::utf8(artist));
    if (tracks) text += L" \x00B7 " + std::wstring(counted(count, tracks));
    return hstring(text);
}

// A row of the merge dialog: the album's cover, then its title, artist and track count over its folder, which tell a copy
// or an edition apart (OP-R160).
Grid mergeRow(const std::shared_ptr<IServer>& server, int64_t id, hstring const& text, hstring const& folder) {
    Grid row;
    row.ColumnSpacing(12);
    row.ColumnDefinitions().Append(ColumnDefinition());
    row.ColumnDefinitions().GetAt(0).Width(GridLengthHelper::FromPixels(40));
    row.ColumnDefinitions().Append(ColumnDefinition());
    Image cover;
    cover.Width(40);
    cover.Height(40);
    cover.Stretch(Media::Stretch::UniformToFill);
    ui::loadArtwork(cover, server, {ArtworkKind::Album, id, {}}, {});
    row.Children().Append(cover);
    StackPanel lines;
    lines.VerticalAlignment(VerticalAlignment::Center);
    TextBlock name;
    name.Text(text);
    name.TextTrimming(TextTrimming::CharacterEllipsis);
    lines.Children().Append(name);
    if (!folder.empty()) {
        TextBlock where;
        where.Text(folder);
        where.TextTrimming(TextTrimming::CharacterEllipsis);
        where.Style(Application::Current().Resources().Lookup(box_value(L"CaptionTextBlockStyle")).as<Style>());
        where.Foreground(ui::themeBrush(ElementTheme::Default, L"TextFillColorSecondaryBrush"));
        lines.Children().Append(where);
    }
    Grid::SetColumn(lines, 1);
    row.Children().Append(lines);
    Automation::AutomationProperties::SetName(row, folder.empty() ? text : text + L", " + folder);
    return row;
}

// Albums matching what is typed, read off the interface's thread; only the latest typing's answer is shown (OP-R161).
winrt::fire_and_forget searchMergeAlbums(AutoSuggestBox box, std::shared_ptr<IServer> server, std::string query, int64_t album,
                                         std::shared_ptr<uint64_t> latest, uint64_t mine,
                                         std::shared_ptr<std::vector<LibraryAlbumResult>> found, CountText count) {
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::vector<LibraryAlbumResult> albums;
    try {
        albums = server->searchLibrary(query, 0, 10, std::nullopt, {}, false).albums;
    } catch (const std::exception&) {
    }
    std::erase_if(albums, [album](const LibraryAlbumResult& a) { return a.id == album; });
    co_await foreground;
    if (*latest != mine) co_return;
    *found = albums;
    auto items = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
    for (const auto& a : albums) items.Append(box_value(mergeRowText(a.title, a.artist, 0, count)));
    box.ItemsSource(items);
}

// The folder and track count of an album added from the search, which the search does not give.
winrt::fire_and_forget describeMergeRow(Grid row, std::shared_ptr<IServer> server, int64_t id, std::string title,
                                        std::string artist, CountText count, std::function<void()> described) {
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    hstring text, folder;
    try {
        const auto detail = server->albumDetail(id);
        text = mergeRowText(title, artist, detail.album.tracks, count);
        // Named as on disk, after its parent, as the suggestions are.
        if (detail.album.folder) {
            const auto trail = server->browseFolder(detail.album.folder).trail;
            if (trail.size() > 1)
                folder = ui::utf8(trail[trail.size() - 2].name) + L" \x203A " + ui::utf8(trail.back().name);
            else if (!trail.empty())
                folder = ui::utf8(trail.back().name);
        }
    } catch (const std::exception&) {
        co_return;
    }
    co_await foreground;
    const auto lines = row.Children().GetAt(1).as<StackPanel>();
    lines.Children().GetAt(0).as<TextBlock>().Text(text);
    if (!folder.empty() && lines.Children().Size() == 1) {
        TextBlock where;
        where.Text(folder);
        where.TextTrimming(TextTrimming::CharacterEllipsis);
        where.Style(Application::Current().Resources().Lookup(box_value(L"CaptionTextBlockStyle")).as<Style>());
        where.Foreground(ui::themeBrush(ElementTheme::Default, L"TextFillColorSecondaryBrush"));
        lines.Children().Append(where);
    }
    Automation::AutomationProperties::SetName(row, folder.empty() ? text : text + L", " + folder);
    described();
}

} // namespace

// Said once an album change is done, for a screen reader (OP-R162).
void LibraryView::announce(hstring const& text) {
    if (const auto peer = Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(HeaderTitle()))
        peer.RaiseNotificationEvent(Automation::Peers::AutomationNotificationKind::ActionCompleted,
                                    Automation::Peers::AutomationNotificationProcessing::ImportantMostRecent, text,
                                    L"CamelPlayer.AlbumChange");
}

// Lists the albums likely the same first, each to tick, with a search for any other; the album asked from is kept as the
// main one unless another is chosen. Nothing is written to the files (OP-R137).
winrt::fire_and_forget LibraryView::mergeAlbum(int64_t album, hstring title) {
    auto strong = get_strong();
    if (!server_ || !album) co_return;
    auto server = server_;
    const Texts texts;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::vector<LibraryAlbumInFolder> likely;
    try {
        likely = server->mergeCandidates(album);
    } catch (const std::exception& e) {
        camel::log::warn("merge candidates: %s", e.what());
    }
    co_await foreground;
    ContentDialog dialog;
    ui::placeDialog(dialog, XamlRoot());
    dialog.Title(box_value(ui::format(L"Library_MergeTitle", {std::wstring(title)})));
    StackPanel content;
    content.Spacing(12);
    content.MinWidth(420);
    TextBlock note;
    note.Text(tr(likely.empty() ? L"Library_MergeNone" : L"Library_MergeNote"));
    note.TextWrapping(TextWrapping::Wrap);
    content.Children().Append(note);
    ListView choices;
    choices.SelectionMode(ListViewSelectionMode::Multiple);
    choices.MaxHeight(300);
    Automation::AutomationProperties::SetName(choices, tr(L"Library_MergeChoices"));
    auto ids = std::make_shared<std::vector<int64_t>>();
    const auto addChoice = [shown = winrt::make_weak(choices), ids, server](int64_t id, hstring const& text,
                                                                            hstring const& folder) {
        const auto choices = shown.get();
        if (!choices || std::ranges::find(*ids, id) != ids->end()) return Grid{nullptr};
        ids->push_back(id);
        auto row = mergeRow(server, id, text, folder);
        choices.Items().Append(row);
        return row;
    };
    for (const auto& c : likely)
        addChoice(c.album.id, mergeRowText(c.album.title, c.album.artist, c.album.tracks, texts.tracks), ui::utf8(c.folder));
    const hstring own = ui::format(L"Library_MergeThis", {std::wstring(title)});
    ComboBox keep;
    keep.Header(box_value(tr(L"Library_MergeKeep")));
    keep.Items().Append(box_value(own));
    keep.SelectedIndex(0);
    keep.HorizontalAlignment(HorizontalAlignment::Stretch);
    auto kept = std::make_shared<std::vector<int64_t>>(std::vector<int64_t>{album});
    const auto listKept = [ids, kept, album, own, shownChoices = winrt::make_weak(choices), shownKeep = winrt::make_weak(keep),
                           shown = winrt::make_weak(dialog)] {
        const auto choices = shownChoices.get();
        const auto keep = shownKeep.get();
        const auto dialog = shown.get();
        if (!choices || !keep || !dialog) return;
        const auto was = kept->at(size_t(std::max(0, keep.SelectedIndex())));
        kept->assign({album});
        keep.Items().Clear();
        keep.Items().Append(box_value(own));
        for (const auto& range : choices.SelectedRanges())
            for (int32_t i = range.FirstIndex(); i <= range.LastIndex(); ++i) {
                kept->push_back((*ids)[size_t(i)]);
                keep.Items().Append(box_value(Automation::AutomationProperties::GetName(choices.Items().GetAt(i).as<Grid>())));
            }
        const auto at = std::ranges::find(*kept, was);
        keep.SelectedIndex(at == kept->end() ? 0 : int32_t(at - kept->begin()));
        dialog.IsPrimaryButtonEnabled(kept->size() > 1);
    };
    choices.SelectionChanged([listKept](auto&&, auto&&) { listKept(); });
    AutoSuggestBox search;
    search.Header(box_value(tr(L"Library_MergeSearchLabel")));
    search.PlaceholderText(tr(L"Library_MergeSearch"));
    auto found = std::make_shared<std::vector<LibraryAlbumResult>>();
    auto latest = std::make_shared<uint64_t>(0);
    search.TextChanged(
        [server, found, album, texts, latest](AutoSuggestBox const& box, AutoSuggestBoxTextChangedEventArgs const& args) {
            if (args.Reason() != AutoSuggestionBoxTextChangeReason::UserInput) return;
            const auto query = camel::toUtf8(std::wstring(box.Text()));
            const auto mine = ++*latest;
            if (query.size() < 2) return box.ItemsSource(nullptr);
            searchMergeAlbums(box, server, query, album, latest, mine, found, texts.tracks);
        });
    search.UpdateTextOnSelect(false);
    search.PreviewKeyDown([shown = winrt::make_weak(dialog)](auto&& sender, Input::KeyRoutedEventArgs const& args) {
        const auto box = sender.template as<AutoSuggestBox>();
        const auto dialog = shown.get();
        if (args.Key() != Windows::System::VirtualKey::Escape || box.IsSuggestionListOpen() || !dialog) return;
        args.Handled(true);
        dialog.Hide();
    });
    search.QuerySubmitted([found, addChoice, listKept, shown = winrt::make_weak(choices), texts,
                           server](AutoSuggestBox const& box, AutoSuggestBoxQuerySubmittedEventArgs const& args) {
        const auto choices = shown.get();
        if (!choices || !args.ChosenSuggestion()) return;
        const auto chosen = unbox_value_or<hstring>(args.ChosenSuggestion(), L"");
        for (const auto& a : *found)
            if (mergeRowText(a.title, a.artist, 0, texts.tracks) == chosen) {
                if (const auto row = addChoice(a.id, chosen, {})) {
                    choices.SelectRange(Data::ItemIndexRange(int32_t(choices.Items().Size()) - 1, 1));
                    describeMergeRow(row, server, a.id, a.title, a.artist, texts.tracks, listKept);
                }
            }
        box.Text(L"");
    });
    content.Children().Append(choices);
    content.Children().Append(search);
    dialog.IsPrimaryButtonEnabled(false);
    content.Children().Append(keep);
    dialog.Content(content);
    dialog.PrimaryButtonText(tr(L"Library_MergePrimary"));
    dialog.CloseButtonText(tr(L"Reset_Cancel"));
    dialog.DefaultButton(ContentDialogButton::Close);
    if (co_await ui::showDialog(dialog) != ContentDialogResult::Primary || kept->size() < 2) co_return;
    const auto main = kept->at(size_t(std::max(0, keep.SelectedIndex())));
    std::vector<int64_t> others;
    for (const auto id : *kept)
        if (id != main) others.push_back(id);
    co_await winrt::resume_background();
    std::optional<hstring> failure;
    try {
        server->mergeAlbums(main, others);
    } catch (const std::exception& e) {
        failure = ui::failureText(e);
        camel::log::warn("merge albums: %s", e.what());
    }
    co_await foreground;
    if (failure) {
        changeFailed_(*failure);
        co_return;
    }
    announce(tr(L"Library_MergedDone"));
    forgetAlbums(others);
    if (current_.mode == Mode::AlbumDetail && std::ranges::find(others, current_.album) != others.end()) current_.album = main;
    open(current_, false);
}

winrt::fire_and_forget LibraryView::unmergeAlbum(int64_t album) {
    auto strong = get_strong();
    if (!server_ || !album) co_return;
    auto server = server_;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::optional<hstring> failure;
    try {
        server->unmergeAlbum(album);
    } catch (const std::exception& e) {
        failure = ui::failureText(e);
        camel::log::warn("unmerge album: %s", e.what());
    }
    co_await foreground;
    if (failure) {
        changeFailed_(*failure);
        co_return;
    }
    announce(tr(L"Library_UnmergedDone"));
    open(current_, false);
}

void LibraryView::OnHeaderSizeChanged(Windows::Foundation::IInspectable const&, SizeChangedEventArgs const& args) {
    const double side = args.NewSize().Width < 480 ? 96 : 160;
    DetailCover().Width(side);
    DetailCover().Height(side);
}

void LibraryView::OnAddAlbumClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    queueAlbum(current_.album, false);
}

void LibraryView::OnPlayNextAlbumClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    queueAlbum(current_.album, true);
}

void LibraryView::OnPlayAlbumClick(SplitButton const&, SplitButtonClickEventArgs const&) {
    playAlbum(current_.album);
}

void LibraryView::OnPlayFolderClick(SplitButton const&, SplitButtonClickEventArgs const&) {
    if (current_.folder) queueFolder(*current_.folder, false, true);
}

void LibraryView::OnPlayNextFolderClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (current_.folder) queueFolder(*current_.folder, true);
}

void LibraryView::OnQueueFolderClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (current_.folder) queueFolder(*current_.folder, false);
}

void LibraryView::background(std::function<std::function<void()>()> work) {
    run(std::move(work), [weak = get_weak(), generation = generation_] {
        const auto self = weak.get();
        return self && self->generation_ == generation;
    });
}

void LibraryView::command(std::function<std::function<void()>()> work) {
    run(std::move(work), [weak = get_weak()] { return bool(weak.get()); });
}

void LibraryView::run(std::function<std::function<void()>()> work, std::function<bool()> current) {
    auto queue = DispatcherQueue();
    ui::background(queue, std::move(work), std::move(current), [weak = get_weak(), queue](const std::exception_ptr& error) {
        try {
            std::rethrow_exception(error);
        } catch (const camel::server::LibraryRevisionChanged&) {
            queue.TryEnqueue([weak] {
                auto self = weak.get();
                if (!self) return;
                if (self->collection_) self->collection_->refresh();
                if (self->listChanged_) self->listChanged_();
            });
        } catch (const std::exception& e) {
            camel::log::warn("library view: %s", e.what());
        }
    });
}

void LibraryView::cancelArtwork() {
    detailArtwork_.cancel();
    detailArtwork_ = {};
    pictureToken_.cancel();
    pictureToken_ = {};
    for (auto& [key, slot] : artworkSlots_) slot.token.cancel();
    artworkSlots_.clear();
}

// A scan refills the rows shown with each state of the library; a row still asking for what its image shows keeps it.
void LibraryView::loadRowArtwork(Image const& image) {
    const auto it = artworkSlots_.find(get_abi(image));
    if (it == artworkSlots_.end()) return;
    std::optional<ui::RowArtwork> wanted;
    if (const auto value = image.DataContext().try_as<CamelPlayer::BrowseItem>()) {
        const auto& row = get_self<BrowseItem>(value)->row();
        const bool trackCover = image.Name() == L"TrackCover";
        if (image.Name() == L"ArtistAvatar") {
            if (row.avatar) wanted = ui::RowArtwork{ArtworkKind::Artist, 0, row.value};
        } else if (row.id && (image.Name() != L"FolderCover" || row.folder) && (!trackCover || !row.folder)) {
            const auto kind = row.folder ? ArtworkKind::Folder : trackCover ? ArtworkKind::Track : ArtworkKind::Album;
            const auto id = ui::albumShownBy(image, row);
            if (id) wanted = ui::RowArtwork{kind, id, trackCover ? row.value : std::string{}};
        }
    }
    auto& slot = it->second;
    if (ui::keepsArtwork(slot.asked, wanted)) return;
    slot.token.cancel();
    slot.token = {};
    slot.asked = wanted;
    image.Source(nullptr);
    if (!wanted) return;
    ArtworkRequest request{wanted->kind, wanted->id};
    (wanted->kind == ArtworkKind::Artist ? request.name : request.path) = wanted->value;
    ui::loadArtwork(image, server_, request, slot.token);
}

void LibraryView::bindArtwork(Image const& image) {
    if (const auto old = artworkSlots_.find(get_abi(image)); old != artworkSlots_.end()) {
        old->second.token.cancel();
        artworkSlots_.erase(old);
    }
    image.Source(nullptr);
    if (!image.IsLoaded()) return;
    const auto value = image.DataContext().try_as<CamelPlayer::BrowseItem>();
    if (!value) return;
    auto& slot = artworkSlots_[get_abi(image)];
    slot.changed = value.PropertyChanged(
        auto_revoke, [weak = get_weak(), target = make_weak(image)](auto&&, Data::PropertyChangedEventArgs const& args) {
            if (!ui::changesRowArtwork(args.PropertyName())) return;
            if (auto self = weak.get())
                if (auto image = target.get()) self->loadRowArtwork(image);
        });
    loadRowArtwork(image);
}

void LibraryView::OnArtworkLoaded(Windows::Foundation::IInspectable const& sender, RoutedEventArgs const&) {
    bindArtwork(sender.as<Image>());
}

void LibraryView::OnArtworkUnloaded(Windows::Foundation::IInspectable const& sender, RoutedEventArgs const&) {
    const auto it = artworkSlots_.find(get_abi(sender.as<Image>()));
    if (it != artworkSlots_.end()) {
        it->second.token.cancel();
        artworkSlots_.erase(it);
    }
    sender.as<Image>().Source(nullptr);
}

void LibraryView::OnArtworkContextChanged(FrameworkElement const& sender, DataContextChangedEventArgs const&) {
    bindArtwork(sender.as<Image>());
}

// The size of a whole list (all albums, artists, tracks…) under its title; filtered lists keep their own detail.
void LibraryView::showCount(int64_t total) {
    if (!current_.detail.empty() || current_.fetch || current_.smartList() || current_.favoriteArtists) return;
    const wchar_t* key = nullptr;
    if (current_.mode == Mode::Albums && !current_.filter) key = L"Library_Albums";
    if (current_.mode == Mode::Tracks) key = L"Library_Tracks";
    if (current_.mode == Mode::Groups) {
        using Field = LibraryGroupField;
        key = current_.field == Field::Artist     ? L"Search_ArtistCount"
              : current_.field == Field::Composer ? L"Library_ComposerCount"
              : current_.field == Field::Genre    ? L"Library_GenreCount"
                                                  : L"Library_YearCount";
    }
    if (key) HeaderDetail().Text(ui::counted(key, total));
}

// Whole lists in a name order get the jump bar: albums by title or artist, artists, composers and genres.
void LibraryView::loadInitials() {
    if (current_.fetch || current_.smartList() || current_.filter || current_.favoriteArtists || current_.favoritesOnly) return;
    const bool albums = current_.mode == Mode::Albums && (albumSort_ == AlbumSort::Title || albumSort_ == AlbumSort::Artist);
    const bool groups = current_.mode == Mode::Groups && current_.field != LibraryGroupField::Year;
    if (!albums && !groups) return;
    background([this, server = server_, albums, sort = albumSort_, descending = albumsReversed(), field = current_.field] {
        auto initials = std::make_shared<std::vector<LibraryInitial>>(albums ? server->albumInitials(sort, {}, descending)
                                                                             : server->groupInitials(field));
        return std::function<void()>([this, initials] { showInitials(std::move(*initials)); });
    });
}

void LibraryView::showInitials(std::vector<LibraryInitial> initials) {
    initials_ = std::move(initials);
    initialSlots_ = 0;
    InitialsBar().Visibility(Visibility::Visible);
    layoutInitials();
}

void LibraryView::OnInitialsBarSizeChanged(Windows::Foundation::IInspectable const&, SizeChangedEventArgs const&) {
    layoutInitials();
}

// On the album page a track's artists replace its subtitle, each name a link to that artist's albums.
void LibraryView::OnRowContainerContentChanging(ListViewBase const&, ContainerContentChangingEventArgs const& args) {
    if (args.InRecycleQueue()) return;
    const auto root = args.ItemContainer().ContentTemplateRoot().try_as<FrameworkElement>();
    if (!root) return;
    const auto subtitle = root.FindName(L"SubtitleText").try_as<TextBlock>();
    const auto credit = root.FindName(L"CreditPanel").try_as<StackPanel>();
    if (!subtitle || !credit) return;
    const auto& row = ui::LibraryCollection::rowOf(args.Item());
    const auto found = credits_.find(winrt::to_string(row.subtitle));
    const bool linked = found != credits_.end();
    ToolTipService::SetToolTip(credit, linked ? box_value(row.subtitle) : nullptr);
    if (linked)
        ui::showCreditButtons(
            credit, found->second, [this](hstring const& name) { showArtist(name, nullptr, true); }, creditSeparator(),
            subtitle.FontSize());
    Grid::SetColumnSpan(credit, row.detail.empty() ? 2 : 1);
    credit.Visibility(linked ? Visibility::Visible : Visibility::Collapsed);
    subtitle.Visibility(linked ? Visibility::Collapsed : Visibility::Visible);
    fitCredit(root);
    // A row with neither artists nor detail, as on an album with one artist, leaves their columns to the title.
    if (const auto title = root.FindName(L"TitleCell").try_as<FrameworkElement>())
        Grid::SetColumnSpan(title, !linked && row.subtitle.empty() && row.detail.empty() ? 3 : 1);
}

void LibraryView::OnRowSizeChanged(Windows::Foundation::IInspectable const& sender, SizeChangedEventArgs const& e) {
    if (e.PreviousSize().Width != e.NewSize().Width) fitCredit(sender.as<FrameworkElement>());
}

// The credit gets the width of the columns it spans; a panel of links reports its own width, wider than they are.
void LibraryView::fitCredit(FrameworkElement const& root) {
    const auto row = root.try_as<Grid>();
    const auto credit = root.FindName(L"CreditPanel").try_as<StackPanel>();
    const auto subtitle = root.FindName(L"SubtitleText").try_as<TextBlock>();
    if (!row || !credit || !subtitle || credit.Visibility() != Visibility::Visible) return;
    const auto first = uint32_t(Grid::GetColumn(credit)), span = uint32_t(Grid::GetColumnSpan(credit));
    double room = row.ColumnSpacing() * (span - 1);
    for (auto column = first; column < first + span; ++column) room += row.ColumnDefinitions().GetAt(column).ActualWidth();
    ui::fitCreditButtons(credit, room, creditSeparator(), subtitle.FontSize());
}

Microsoft::UI::Xaml::Style LibraryView::creditSeparator() {
    return Resources().Lookup(box_value(L"CreditSeparatorStyle")).as<Microsoft::UI::Xaml::Style>();
}

// The column headers of lists that do not sort by them; on an album's tracks the credits take the album column too.
// Rows without hearts leave their column empty, and the headers do the same to stay over the rows' columns.
void LibraryView::showListColumns(bool shown, bool album, bool marks) {
    ListColumns().Visibility(shown ? Visibility::Visible : Visibility::Collapsed);
    if (!shown) return;
    ListMarksColumn().Width(GridLengthHelper::FromPixels(marks ? 32 : 0));
    ListTitleColumn().Text(tr(L"Library_SortTitle"));
    ListArtistColumn().Text(tr(L"Library_SortArtist"));
    ListAlbumColumn().Text(album ? hstring{} : tr(current_.albumColumn));
    ListDurationColumn().Text(tr(current_.durationColumn));
    Automation::AutomationProperties::SetName(
        ListAlbumDivider(),
        ui::format(L"Columns_Divider", {std::wstring(tr(L"Library_SortArtist")), std::wstring(tr(current_.albumColumn))}));
    Grid::SetColumnSpan(ListArtistColumn(), album ? 2 : 1);
    ListAlbumDivider().Visibility(album ? Visibility::Collapsed : Visibility::Visible);
}

void LibraryView::OnTextTrimmedChanged(TextBlock const& text, IsTextTrimmedChangedEventArgs const&) {
    ui::tipWhenTrimmed(text);
}

void LibraryView::OnAlbumGridSizeChanged(Windows::Foundation::IInspectable const&, SizeChangedEventArgs const& e) {
    constexpr double kTileExtra = 20;      // a tile's padding and its container margin
    constexpr double kSearchRowExtra = 90; // the search album row's height beyond its covers
    const auto fit = ui::fitCovers(e.NewSize().Width, kTileExtra);
    Resources().Lookup(box_value(L"WallCards")).as<CamelPlayer::CardSize>().Cover(fit.cover);
    for (const auto& row : {SearchAlbums(), ArtistOwn(), ArtistGuest()}) row.Height(fit.cover + kSearchRowExtra);
    const auto panel = AlbumGrid().ItemsPanelRoot().try_as<ItemsWrapGrid>();
    if (!panel) return;
    if (panel.Children().Size() == 0) {
        panel.ItemWidth(std::numeric_limits<double>::quiet_NaN());
        panel.ItemHeight(std::numeric_limits<double>::quiet_NaN());
        return;
    }
    const auto tile = panel.Children().GetAt(0).as<FrameworkElement>();
    tile.Measure({float(fit.cover + kTileExtra), std::numeric_limits<float>::infinity()});
    panel.ItemWidth(fit.cover + kTileExtra);
    panel.ItemHeight(tile.DesiredSize().Height);
}

// Every row keeps an easy target; when they do not all fit, evenly spaced letters stay and a dot between two of
// them stands for the letters left out, jumping to the first of those with names.
void LibraryView::layoutInitials() {
    const double rowHeight = 18 * textSize_.TextScaleFactor();
    const auto& labels = libraryInitialLabels();
    auto bar = InitialsBar();
    if (bar.Visibility() != Visibility::Visible || bar.ActualHeight() <= 0) return;
    size_t slots = std::min(labels.size(), std::max<size_t>(3, size_t(bar.ActualHeight() / rowHeight)));
    if (slots < labels.size() && slots % 2 == 0) --slots;
    if (slots == initialSlots_) return;
    initialSlots_ = slots;

    // Each row covers labels [first, last).
    std::vector<std::pair<size_t, size_t>> rows;
    if (slots == labels.size()) {
        for (size_t i = 0; i < labels.size(); ++i) rows.emplace_back(i, i + 1);
    } else {
        const size_t letters = slots / 2 + 1;
        size_t previous = 0;
        for (size_t i = 0; i < letters; ++i) {
            const size_t shown = (i * (labels.size() - 1) + (letters - 1) / 2) / (letters - 1);
            if (i > 0) rows.emplace_back(previous + 1, shown);
            rows.emplace_back(shown, shown + 1);
            previous = shown;
        }
    }

    bar.Children().Clear();
    bar.RowDefinitions().Clear();
    for (size_t row = 0; row < rows.size(); ++row) {
        const auto [first, last] = rows[row];
        bar.RowDefinitions().Append(RowDefinition());
        const LibraryInitial* found = nullptr;
        for (size_t i = first; i < last && !found; ++i)
            for (const auto& initial : initials_)
                if (initial.label == labels[i]) found = &initial;
        const bool dot = last - first > 1;
        const hstring name = dot ? ui::utf8(labels[first]) + L"–" + ui::utf8(labels[last - 1]) : ui::utf8(labels[first]);
        Button jump;
        jump.Content(box_value(dot ? hstring(L"•") : name));
        Automation::AutomationProperties::SetName(jump, name);
        if (dot) ToolTipService::SetToolTip(jump, box_value(name));
        jump.FontSize(12);
        jump.Padding(Thickness{});
        jump.MinWidth(0);
        jump.MinHeight(0);
        jump.BorderThickness(Thickness{});
        jump.Background(Media::SolidColorBrush(Microsoft::UI::Colors::Transparent()));
        jump.HorizontalAlignment(HorizontalAlignment::Stretch);
        jump.VerticalAlignment(VerticalAlignment::Stretch);
        jump.IsEnabled(found != nullptr);
        if (found)
            jump.Click([this, offset = found->offset](auto&&, auto&&) {
                if (!collection_ || std::cmp_greater_equal(offset, collection_->Size())) return;
                listOf(current_.mode).ScrollIntoView(collection_->GetAt(uint32_t(offset)), ScrollIntoViewAlignment::Leading);
            });
        Grid::SetRow(jump, int32_t(row));
        bar.Children().Append(jump);
    }
}

bool LibraryView::canGoBack() const {
    return !back_.empty() || leave_;
}

void LibraryView::goBack() {
    OnBackClick(nullptr, nullptr);
}

bool LibraryView::backToStart() {
    auto start = ui::backToStart(back_);
    if (!start) return false;
    const double offset = start->offset;
    open(std::move(*start), false);
    restoreOffset_ = offset;
    return true;
}

void LibraryView::OnBackClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (back_.empty() && leave_) {
        const auto leave = std::exchange(leave_, nullptr);
        leave();
        return;
    }
    if (back_.empty()) return;
    auto previous = std::move(back_.back());
    back_.pop_back();
    const double offset = previous.offset;
    open(std::move(previous), false);
    restoreOffset_ = offset;
}

void LibraryView::OnSortChanged(Windows::Foundation::IInspectable const&, SelectionChangedEventArgs const&) {
    const int index = SortCombo().SelectedIndex();
    if (populating_ || index < 0) return;
    if (current_.mode == Mode::Albums)
        albumSort_ = AlbumSort(index);
    else if (current_.mode == Mode::Tracks)
        trackSort_ = TrackSort(index);
    keepOrder();
    open(current_, false);
}

void LibraryView::OnOrderClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    auto& descending = current_.mode == Mode::Albums ? albumDescending_ : descending_;
    descending = !descending;
    keepOrder();
    open(current_, false);
}

// A Server of 0.6.1 or earlier lists albums in its own order only.
bool LibraryView::albumsReversed() const {
    return albumDescending_ && server_ && server_->serves("albumDescending");
}

// The arrow and the words say which way the list runs, and so does the name a screen reader reads.
void LibraryView::showOrder() {
    const bool albums = current_.mode == Mode::Albums;
    const bool descending = albums ? albumDescending_ : descending_;
    const hstring words = tr(albums ? ui::orderWords(albumSort_, descending) : ui::orderWords(trackSort_, descending));
    OrderArrow().Glyph(descending ? L"\xE70D" : L"\xE70E");
    OrderText().Text(words);
    Automation::AutomationProperties::SetName(OrderButton(), ui::format(L"Library_OrderButton", {std::wstring(words)}));
}

void LibraryView::OnTrackColumnClick(Windows::Foundation::IInspectable const& sender, RoutedEventArgs const&) {
    const auto sort = TrackSort(std::stoi(std::wstring(unbox_value<hstring>(sender.as<Button>().Tag()))));
    descending_ = sort == trackSort_ && !descending_;
    trackSort_ = sort;
    keepOrder();
    open(current_, false);
}

void LibraryView::OnAlbumClick(Windows::Foundation::IInspectable const& sender, ItemClickEventArgs const& e) {
    if (current_.mode == Mode::Groups) return OnRowClick(sender, e);
    if (current_.mode == Mode::Folders) return OnFolderItemClick(sender, e);
    if (selecting()) return;
    const auto clicked = e.ClickedItem();
    if (!clicked) return; // a click landing as the list is replaced names no item
    const auto& row = ui::LibraryCollection::rowOf(clicked);
    if (!row.id) return; // still a placeholder
    if (!row.month.empty()) return openMonth(row.month, row.title, true);
    View view;
    view.mode = Mode::AlbumDetail;
    view.album = row.id;
    view.title = row.title;
    open(std::move(view), true);
}

void LibraryView::OnRowClick(Windows::Foundation::IInspectable const&, ItemClickEventArgs const& e) {
    if (selecting()) return;
    const auto clicked = e.ClickedItem();
    if (!clicked) return;
    const auto& row = ui::LibraryCollection::rowOf(clicked);
    if (current_.mode == Mode::Groups) {
        if (row.value.empty()) return;
        const auto field = row.composer ? LibraryGroupField::Composer : current_.field;
        const bool named = field == LibraryGroupField::Artist || field == LibraryGroupField::Composer;
        openGroup(field, row.value, row.title, named ? hstring{} : current_.title, true);
    } else if (current_.mode == Mode::AlbumDetail || current_.mode == Mode::Artist) {
        const auto& tracks = current_.mode == Mode::Artist ? artistTracks_ : detailTracks_;
        const auto found = std::find_if(tracks.begin(), tracks.end(), [&](const auto& t) { return t.id == row.id; });
        if (found != tracks.end()) playTracks(tracks, size_t(found - tracks.begin()));
    } else if ((current_.mode == Mode::Tracks || current_.mode == Mode::Search) && !row.value.empty()) {
        LibraryTrackRow track;
        track.path = row.value;
        playTracks({track}, 0);
    }
}

void LibraryView::OnSearchRowScroll(Windows::Foundation::IInspectable const& sender, RoutedEventArgs const&) {
    const auto button = sender.as<Button>();
    const std::wstring tag(unbox_value_or<hstring>(button.Tag(), L""));
    const auto list = tag.starts_with(L"albums")  ? SearchAlbums().as<DependencyObject>()
                      : tag.starts_with(L"own")   ? ArtistOwn().as<DependencyObject>()
                      : tag.starts_with(L"guest") ? ArtistGuest().as<DependencyObject>()
                                                  : SearchArtists().as<DependencyObject>();
    if (const auto viewer = scrollViewerOf(list)) {
        const bool forward = tag.ends_with(L"-forward");
        const double step = viewer.ViewportWidth() * 0.8;
        viewer.ChangeView(std::max(0.0, viewer.HorizontalOffset() + (forward ? step : -step)), nullptr, nullptr);
    }
}

void LibraryView::OnSearchArtistClick(Windows::Foundation::IInspectable const&, ItemClickEventArgs const& e) {
    const auto clicked = e.ClickedItem();
    if (!clicked) return;
    const auto& row = ui::LibraryCollection::rowOf(clicked);
    if (row.value.empty()) return;
    openGroup(LibraryGroupField::Artist, row.value, row.title, {}, true);
}

// The artist page's full lists: every track credited to them, or every album of one of its album rows.
void LibraryView::OnArtistViewAllClick(Windows::Foundation::IInspectable const& sender, RoutedEventArgs const&) {
    if (current_.mode != Mode::Artist || !current_.filter) return;
    const std::wstring tag(unbox_value_or<hstring>(sender.as<FrameworkElement>().Tag(), L""));
    View view;
    view.filter = current_.filter;
    view.title = current_.title;
    if (tag == L"tracks") {
        view.mode = Mode::Tracks;
    } else {
        view.mode = Mode::Albums;
        view.filter->role = tag == L"own" ? LibraryAlbumRole::Own : LibraryAlbumRole::Guest;
        view.detail = tr(tag == L"own" ? L"Search_Albums" : L"Artist_AppearsOn");
    }
    open(std::move(view), true);
}

void LibraryView::OnTrailClicked(BreadcrumbBar const&, BreadcrumbBarItemClickedEventArgs const& e) {
    const auto index = size_t(e.Index());
    if (index + 1 >= folderTrail_.size()) return; // the folder already shown
    View view;
    view.mode = Mode::Folders;
    view.folder = folderTrail_[index].folder; // none: every library folder
    view.title = ui::utf8(folderTrail_[index].name);
    open(std::move(view), true);
}

void LibraryView::OnFolderItemClick(Windows::Foundation::IInspectable const&, ItemClickEventArgs const& e) {
    if (selecting()) return;
    const auto clicked = e.ClickedItem();
    if (!clicked) return;
    const auto& row = ui::LibraryCollection::rowOf(clicked);
    if (row.folder) {
        View view;
        view.mode = Mode::Folders;
        view.folder = row.id;
        view.title = row.title;
        open(std::move(view), true);
        return;
    }
    playFolderTrack(folderTracks_, row.id);
}

} // namespace winrt::CamelPlayer::implementation
