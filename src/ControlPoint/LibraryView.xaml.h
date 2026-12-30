// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include "LibraryView.g.h"
#include "GridPages.h"
#include "LibraryCollection.h"
#include "LoadingRing.h"
#include "PlaylistMenu.h"
#include "RowArtwork.h"
#include "TrackMarks.h"
#include "TreeReads.h"
#include <set>
#include <unordered_map>
#include <winrt/Windows.UI.ViewManagement.h>
#include "Server/Api/ServerApi.h"
#include "AlbumBadges.h"
#include "FolderTrail.h"

namespace winrt::CamelPlayer::implementation {

struct LibraryView : LibraryViewT<LibraryView> {
    LibraryView() = default;
    ~LibraryView() override { cancelArtwork(); }
    void InitializeComponent();

    // The window supplies the Server, the command path its player bar follows, the playlist menu entries, how a smart
    // list is saved as a playlist named after it, its handle for file dialogs and where the answer to looking artist
    // pictures up online goes; `listChanged` tells that an action on a selection was refused, the library having changed.
    void attach(std::shared_ptr<camel::server::IServer> server, std::function<void(camel::server::Command)> submit,
                ui::PlaylistMenu playlistMenu, std::function<void(ui::SourceFetch, std::string name)> savePlaylist,
                std::function<HWND()> window, std::function<void(bool allow)> answerArtistPictures,
                std::function<void()> listChanged, std::function<void(hstring const& why)> changeFailed);
    // albums, artists, composers, genres, years, tracks, folders or a smart list (smart:added, smart:mostPlayed,
    // smart:recentlyPlayed, smart:favorites, smart:favoriteAlbums, smart:favoriteArtists, smart:neverPlayed); starts a
    // fresh navigation history.
    void show(hstring const& tag, hstring const& title);
    // Scan now (no folder) and Scan this folder; says so when the library folders, or the folder's, are offline.
    static winrt::fire_and_forget scanNow(std::shared_ptr<camel::server::IServer> server, std::optional<int64_t> folder,
                                          Microsoft::UI::Xaml::XamlRoot root);
    // `leave`, when set, is what Back runs: return to the page the album or artist was opened from. `keepHistory` opens
    // it over the current library view instead, so Back returns there.
    void showAlbum(int64_t album, hstring const& title, std::function<void()> leave = nullptr, bool keepHistory = false);
    void showArtist(hstring const& artist, std::function<void()> leave = nullptr, bool keepHistory = false);
    // Full results for `query`. `leave` returns to the page the search started from when it was not a library page.
    void showSearch(hstring const& query, std::function<void()> leave);
    // Home's "View all": an album wall, artist list or track list read through `fetch`; Back runs `leave`.
    void showAlbumList(hstring const& title, ui::BrowseFetch fetch, std::function<void()> leave);
    // Albums as the library's walls show them, cards the playing album is marked on.
    static ui::BrowsePage albumRows(const camel::server::LibraryAlbumPage& page);
    void showArtistList(hstring const& title, ui::BrowseFetch fetch, std::function<void()> leave);
    void showMonths(hstring const& title, std::function<void()> leave);
    void showMonth(const std::string& start, hstring const& title, std::function<void()> leave);
    void showTrackList(hstring const& title, ui::BrowseFetch fetch, std::function<void()> leave, const wchar_t* albumColumn,
                       const wchar_t* durationColumn);
    void hide();
    // Settings › Interface: the Folders page as one tree, as in foobar2000, instead of one folder at a time.
    void setFolderTree(bool on);
    // The Folders, Artists and Composers pages as a grid rather than a list; `changed` hears the page's button.
    void setGrids(bool folders, bool artists, bool composers, std::function<void(ui::GridPage, bool)> changed);
    void setOrder(const camel::LibraryOrder& order, std::function<void(const camel::LibraryOrder&)> changed);
    // Settings › Playback: a track played from a folder goes on to the end of its library folder instead of stopping at
    // the end of its own folder.
    void setFolderPlaysOn(bool on) { folderPlaysOn_ = on; }
    // Stops refreshing while the window sits in the notification area; the view keeps its place.
    void setActive(bool active);
    // Marks the playing track afresh after ui::setNowPlaying, given the file that played before.
    void showNowPlaying(const ui::NowPlaying& was);
    // Shows the playing track where the page is: its album on the album wall, its row in a track list, its folder on the
    // Folders page; on any other page its album's page.
    void goToPlaying();
    // Selects and shows the playing track in the next track list that loads.
    void selectPlayingWhenLoaded() { pendingTrack_ = ui::nowPlaying().file; }
    // Whether Back has somewhere to go; `changed` hears it after every page change. The window's title bar shows Back.
    bool canGoBack() const;
    void goBack();
    bool backToStart();
    void setBackChanged(std::function<void(bool)> changed) { backChanged_ = std::move(changed); }

    void OnTextTrimmedChanged(Microsoft::UI::Xaml::Controls::TextBlock const& text,
                              Microsoft::UI::Xaml::Controls::IsTextTrimmedChangedEventArgs const&);
    void OnRowSizeChanged(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::SizeChangedEventArgs const& e);
    void OnBackClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSortChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnOrderClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnTrackColumnClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAlbumClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnRowClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnTrailClicked(Microsoft::UI::Xaml::Controls::BreadcrumbBar const&,
                        Microsoft::UI::Xaml::Controls::BreadcrumbBarItemClickedEventArgs const&);
    void OnFolderItemClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnHeaderSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnAddAlbumClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // Shift+F10 or the Menu key on a focused tile or row: its content's own menu, which the container's request misses.
    void OnItemContextRequested(Microsoft::UI::Xaml::UIElement const& sender,
                                Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const& e);
    void OnMergeAlbumClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnUnmergeAlbumClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnUndoSplitClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayNextAlbumClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayAlbumClick(Microsoft::UI::Xaml::Controls::SplitButton const&,
                          Microsoft::UI::Xaml::Controls::SplitButtonClickEventArgs const&);
    void OnGoToPlayingClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnLayoutClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayFolderClick(Microsoft::UI::Xaml::Controls::SplitButton const&,
                           Microsoft::UI::Xaml::Controls::SplitButtonClickEventArgs const&);
    void OnPlayNextFolderClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnQueueFolderClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSearchRowScroll(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSearchArtistClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnArtistViewAllClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRowContextRequested(Microsoft::UI::Xaml::UIElement const&,
                               Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);
    void OnCardContextRequested(Microsoft::UI::Xaml::UIElement const&,
                                Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);

    void OnArtworkLoaded(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnInitialsBarSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnAlbumGridSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnRowContainerContentChanging(Microsoft::UI::Xaml::Controls::ListViewBase const&,
                                       Microsoft::UI::Xaml::Controls::ContainerContentChangingEventArgs const&);
    void OnArtworkUnloaded(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnArtworkContextChanged(Microsoft::UI::Xaml::FrameworkElement const&,
                                 Microsoft::UI::Xaml::DataContextChangedEventArgs const&);
    void OnFavoriteClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // Clicks on a row's heart stay its own: they neither play nor select the row.
    void OnMarksPointer(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e) {
        e.Handled(true);
    }
    void OnMarksDoubleTapped(Windows::Foundation::IInspectable const&,
                             Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const& e) {
        e.Handled(true);
    }
    void OnAlbumFavoriteClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnArtistFavoriteClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnFavoritesOnlyClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayListClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnShuffleListClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSaveListClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnChoosePictureClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRemovePictureClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAllowPicturesClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRefusePicturesClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // The folder tree: a click opens or closes a folder, a double click plays it or a track, and the arrows and Enter do
    // the same from the keyboard.
    void OnTreeTapped(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const&);
    void OnTreeDoubleTapped(Windows::Foundation::IInspectable const&,
                            Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&);
    void OnTreeKeyDown(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
    void OnTilesKeyDown(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
    void OnFolderTracksKeyDown(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);

private:
    Microsoft::UI::Xaml::Style creditSeparator();
    void showListColumns(bool shown, bool album = false, bool marks = true);
    void fitCredit(Microsoft::UI::Xaml::FrameworkElement const& root);
    Microsoft::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker columnsChanged_;
    bool refitCredits_ = false; // the columns changed: fit the rows' credits once the rows have their new widths
    struct ArtworkSlot {
        CamelPlayer::BrowseItem::PropertyChanged_revoker changed;
        camel::server::CancellationToken token;
        std::optional<ui::RowArtwork> asked; // what the image shows or is reading
    };
    void bindArtwork(Microsoft::UI::Xaml::Controls::Image const& image);
    void loadRowArtwork(Microsoft::UI::Xaml::Controls::Image const& image);
    void cancelArtwork();
    std::unordered_map<void*, ArtworkSlot> artworkSlots_;
    camel::server::CancellationToken detailArtwork_;
    camel::server::CancellationToken pictureToken_; // the artist page's picture lookup
    enum class Mode { Albums, Groups, Tracks, AlbumDetail, Artist, Folders, Search, Health, Months };
    struct View {
        Mode mode = Mode::Albums;
        camel::server::LibraryGroupField field = camel::server::LibraryGroupField::Artist;
        std::optional<camel::server::LibraryGroupFilter> filter;
        int64_t album = 0;
        std::optional<int64_t> folder; // absent: the library roots
        std::string query;             // search text
        ui::BrowseFetch fetch;         // replaces the browse query for Home's lists
        std::optional<camel::server::SmartList> smart;
        bool favoriteAlbums = false;
        std::string month;
        bool smartList() const { return smart || favoriteAlbums || !month.empty(); }
        bool favoriteArtists = false; // artists and composers, so it lists groups of both fields
        bool favoritesOnly = false;   // the Artists or Composers list narrowed to its favorites
        hstring title, detail;
        const wchar_t* albumColumn = L"Library_SortAlbum";
        const wchar_t* durationColumn = L"Library_SortDuration";
        double offset = 0; // where its list was scrolled when another view opened over it
    };

    void open(View view, bool push);
    void showList(Mode mode);
    Microsoft::UI::Xaml::Controls::ListViewBase listOf(Mode mode);
    void openPlayingAlbum();
    void openMonth(const std::string& start, hstring const& title, bool push);
    void loadMonths();
    std::optional<std::vector<camel::server::PlayedMonth>> months_;
    bool monthsReading_ = false;
    void openPlayingFolder(std::vector<int64_t> folders);
    void scrollToIndex(int64_t index);
    // Selects the row of `pendingTrack_` in `list` and scrolls to it, if the list has it.
    void selectPendingTrack(Microsoft::UI::Xaml::Controls::ListViewBase const& list);
    int64_t pendingTrack_ = 0;
    // Scrolls a list reopened by Back to where it was, once its items are there.
    void restoreOffset();
    void fillSortChoices();
    void showOrder();
    bool albumsReversed() const;
    void startCollection();
    // Explains an empty view: no library folder yet, or no album grouped by the scan yet.
    void showEmpty(int64_t total);
    void showCount(int64_t total);
    void loadInitials();
    void showInitials(std::vector<camel::server::LibraryInitial> initials);
    void layoutInitials();
    void loadAlbumDetail();
    void checkAlbum();
    void leaveAlbum(int64_t album);
    uint64_t albumRevision_ = 0;
    bool albumChecking_ = false;
    void loadArtist();
    void loadHealth();
    void showHealth(const camel::server::LibraryHealth& health);
    void showDuplicates(const std::vector<camel::server::LibraryDuplicateGroup>& groups, int64_t count);
    uint64_t healthRevision_ = 0;
    bool healthChecking_ = false;
    // The page of an artist or composer, or the albums of a genre or year.
    void openGroup(camel::server::LibraryGroupField field, std::string value, hstring const& title, hstring const& detail,
                   bool push);
    void loadFolder();
    void readTree();
    void stopTreeRead();
    void selectTreeRow(const ui::BrowseRow& row);
    void expandTree(CamelPlayer::BrowseItem const& node);
    void toggleTree(CamelPlayer::BrowseItem const& node);
    // Plays a folder of the tree, or its folder's tracks from a track on.
    void playTree(CamelPlayer::BrowseItem const& node);
    // The row of the folder holding the tree row at `index`, if any.
    std::optional<uint32_t> treeParent(uint32_t index) const;
    void saveOpenFolders() const;
    void loadSearchGroups();
    void loadSearchCounts(std::string query);
    void playTracks(const std::vector<camel::server::LibraryTrackRow>& tracks, size_t index);
    void queueItem(const ui::BrowseRow& row, bool playNext);
    void queueAlbum(int64_t album, bool playNext);
    void playAlbum(int64_t album);
    void queueFolder(int64_t folder, bool playNext, bool playNow = false);
    void queueTracks(const std::vector<camel::server::LibraryTrackRow>& tracks, bool playNext);
    // What a context menu acts on: rows of the current view, album cards or artist chips.
    enum class Target { Rows, Albums, Artists };
    static std::optional<camel::server::PlaylistSource> sourceOf(Target target, Mode mode, camel::server::LibraryGroupField field,
                                                                 const ui::BrowseRow& row);
    // The selected rows in list order, read off the UI thread; just `clicked` when it is not part of the selection.
    // A paged list reads the selected rows it has not loaded through the current listing.
    std::function<std::vector<ui::BrowseRow>()> selectionRows(Microsoft::UI::Xaml::Controls::ListViewBase const& list,
                                                              Windows::Foundation::IInspectable const& clicked, bool paged) const;
    ui::SourceFetch menuSources() const;
    void queueSelection(bool playNext);
    // Every row of the current smart list, read off the UI thread.
    std::function<std::vector<ui::BrowseRow>()> listRows() const;
    void playList(bool shuffle);
    // Marks or clears the menu's tracks or albums as favorites; paged lists reread once the Server applied the change.
    void markSelection(bool favorite);
    // Deletes the plays of the selected tracks, or of the right-clicked one, after a confirmation; not undoable.
    void resetSelection();
    winrt::fire_and_forget confirmReset(std::vector<camel::server::LibraryTrackKey> tracks);
    void markAlbums(bool favorite);
    // Marks or clears the menu's artists or composers as favorites.
    void markArtists(bool favorite);
    void reloadWhenIdle();
    void showAlbumFavorite(bool favorite);
    void showArtistFavorite(bool favorite);
    void showAlbumFormats(const std::vector<camel::server::LibraryAlbumFormat>& formats);
    ui::AlbumBadges albumBadges_;
    // The artist page's picture: what the library keeps, after a lookup when one is due. `allowed` waits until the
    // Server has the answer the page just gave.
    void loadArtistPicture(const std::string& name, bool allowed);
    void showArtistPicture(const camel::server::ArtistPicture& picture);
    // Runs `change` off the UI thread and shows the picture it returns; a failure shows `failure`, when set.
    void changeArtistPicture(std::function<camel::server::ArtistPicture(camel::server::IServer&)> change, const wchar_t* failure);
    void showMenu(Microsoft::UI::Xaml::Controls::MenuFlyout const& menu, Microsoft::UI::Xaml::FrameworkElement const& element,
                  Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const& e);
    // Runs `work` off the UI thread and applies its result on it, unless the view moved on meanwhile.
    void background(std::function<std::function<void()>()> work);
    void command(std::function<std::function<void()>()> work);
    void run(std::function<std::function<void()>()> work, std::function<bool()> current);
    void forgetAlbums(const std::vector<int64_t>& gone);

    std::shared_ptr<camel::server::IServer> server_;
    std::function<void(camel::server::Command)> submit_;
    ui::PlaylistMenu playlistMenu_;
    ui::BrowseFetch fetch_; // the current collection's listing
    View current_;
    std::vector<View> back_;
    std::optional<double> restoreOffset_;
    std::function<void()> leave_; // Back from a search that began outside the library pages
    std::function<void(bool)> backChanged_;
    std::function<void(ui::SourceFetch, std::string)> savePlaylist_;
    std::function<HWND()> window_;
    std::function<void(bool)> answerArtistPictures_;
    std::function<void()> listChanged_;
    std::function<void(hstring const&)> changeFailed_;
    uint64_t generation_ = 0; // changes whenever another view opens
    ui::LoadingRing loading_;
    camel::server::AlbumSort albumSort_ = camel::server::AlbumSort::Title;
    camel::server::TrackSort trackSort_ = camel::server::TrackSort::Title;
    bool descending_ = false;      // the Tracks page's
    bool albumDescending_ = false; // the Albums page's
    bool populating_ = false;
    std::optional<bool> hasRoots_;
    winrt::com_ptr<ui::LibraryCollection> collection_;
    std::vector<camel::server::LibraryInitial> initials_;
    size_t initialSlots_ = 0; // rows the jump bar shows now
    Windows::UI::ViewManagement::UISettings textSize_;
    Windows::UI::ViewManagement::UISettings::TextScaleFactorChanged_revoker textSizeChanged_;
    std::vector<camel::server::LibraryTrackRow> detailTracks_, folderTracks_, artistTracks_;
    bool folderTree_ = false;
    bool folderGrid_ = false, artistGrid_ = false, composerGrid_ = false;
    bool folderTiles_ = false; // the folder shown has subfolders as tiles, its tracks in FolderTracks
    std::function<void(ui::GridPage, bool)> gridChanged_;
    std::function<void(const camel::LibraryOrder&)> orderChanged_;
    void keepOrder() const;
    ui::GridPage gridPage() const;
    bool gridShown() const;
    void showLayoutButton();
    bool folderPlaysOn_ = false;
    // Plays `track` from the tracks of its folder, or on through its library folder when folderPlaysOn_ is set.
    void playFolderTrack(const std::vector<camel::server::LibraryTrackRow>& folder, int64_t track);
    // Queues the tracks after `own`, the folder tracks a click just queued, to the end of their library folder.
    winrt::fire_and_forget appendFolderRest(std::shared_ptr<const std::vector<camel::server::LibraryTrackRow>> own);
    uint64_t plays_ = 0;
    uint64_t folderRestPlay_ = 0; // the latest appendFolderRest; only it appends
    Windows::Foundation::Collections::IObservableVector<Windows::Foundation::IInspectable> treeItems_{nullptr};
    ui::FolderTracks treeTracks_;
    std::set<int64_t> openFolders_; // kept in the data folder, so the tree opens as it was left
    bool openFoldersRead_ = false;
    ui::TreeReads treeReads_;
    std::optional<camel::server::CancellationToken> treeRead_;
    // The track artists of the album or artist page split into names, by credit; empty on other pages.
    std::unordered_map<std::string, std::vector<camel::server::LibraryNamePart>> credits_;
    std::vector<ui::FolderStep> folderTrail_;
    Microsoft::UI::Dispatching::DispatcherQueueTimer refreshTimer_{nullptr};
    Microsoft::UI::Xaml::Controls::MenuFlyout rowMenu_{nullptr}, cardMenu_{nullptr};
    Microsoft::UI::Xaml::Controls::MenuFlyoutItemBase rowScanSeparator_{nullptr};
    Microsoft::UI::Xaml::Controls::MenuFlyoutItem rowScan_{nullptr};          // Scan this folder, for folders only
    std::vector<Microsoft::UI::Xaml::Controls::MenuFlyoutItemBase> rowMarks_; // favorites and statistics, for tracks only
    // Favorite artist entries, for artist and composer rows and artist chips only.
    std::vector<Microsoft::UI::Xaml::Controls::MenuFlyoutItemBase> rowArtistMarks_, cardArtistMarks_;
    uint32_t cardMarksFirst_ = 0; // album entries, hidden for artists
    // Merging albums by hand (OP-R137): the card menu's entries, and the dialog that picks the albums.
    Microsoft::UI::Xaml::Controls::MenuFlyoutSeparator cardMergeSeparator_{nullptr};
    Microsoft::UI::Xaml::Controls::MenuFlyoutItem cardMerge_{nullptr}, cardUnmerge_{nullptr};
    winrt::fire_and_forget mergeAlbum(int64_t album, hstring title);
    winrt::fire_and_forget unmergeAlbum(int64_t album);
    void announce(hstring const& text);
    // Splitting an album's tracks and setting their disc by hand (OP-R138), from the album page's track menu.
    Microsoft::UI::Xaml::Controls::MenuFlyoutSeparator rowFixSeparator_{nullptr};
    Microsoft::UI::Xaml::Controls::MenuFlyoutItem rowSplit_{nullptr}, rowSetDisc_{nullptr}, rowRestoreDisc_{nullptr},
        cardUndoSplit_{nullptr};
    winrt::fire_and_forget splitSelection();
    winrt::fire_and_forget setSelectionDisc(bool restore);
    winrt::fire_and_forget undoSplit(int64_t album);
    ui::BrowseRow menuRow_;
    Windows::Foundation::IInspectable menuItem_{nullptr};
    Microsoft::UI::Xaml::Controls::ListViewBase menuList_{nullptr};
    Target menuTarget_ = Target::Rows;
    bool menuPaged_ = false;
};

} // namespace winrt::CamelPlayer::implementation

namespace winrt::CamelPlayer::factory_implementation {

struct LibraryView : LibraryViewT<LibraryView, implementation::LibraryView> {};

} // namespace winrt::CamelPlayer::factory_implementation
