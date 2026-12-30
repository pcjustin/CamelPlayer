// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include "HomeView.g.h"
#include <chrono>
#include <map>
#include <unordered_map>
#include "LibraryCollection.h"
#include "LoadingRing.h"
#include "Server/Api/ServerApi.h"

namespace winrt::CamelPlayer::implementation {

struct HomeView : HomeViewT<HomeView> {
    HomeView() = default;
    ~HomeView() override { cancelCovers(); }

    struct Handlers {
        std::function<void(int64_t album, hstring const& title)> openAlbum;
        std::function<void(hstring const& artist)> openArtist;
        // played and added list every album; topAlbums, topArtists, topTracks and history come with the title and
        // rows of the chosen period.
        std::function<void(hstring const& list, hstring const& title, ui::BrowseFetch fetch, bool byTime)> viewAll;
        std::function<void(camel::server::Command)> submit;
        std::function<void()> openListening;
        std::function<void(const std::string& start, hstring const& title)> openMonth;
    };
    void attach(std::shared_ptr<camel::server::IServer> server, Handlers handlers);
    // Shows the Home page or the Listening page.
    void show(bool listening);
    // Rereads totals and rows; called whenever a page is shown, and again while it shows when the library changes.
    winrt::fire_and_forget refresh();
    // Stops watching the library while the window sits in the notification area.
    void setActive(bool active);

    void OnAlbumClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnMonthClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnArtistClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnTrackClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::ItemClickEventArgs const&);
    void OnTextTrimmedChanged(Microsoft::UI::Xaml::Controls::TextBlock const& text,
                              Microsoft::UI::Xaml::Controls::IsTextTrimmedChangedEventArgs const&);
    void OnViewAllClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnMonthSummaryClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnStatTileChecked(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnMetricChanged(Windows::Foundation::IInspectable const&,
                         Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnRowSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnChartSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnCoverLoaded(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnCoverUnloaded(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // A row changed in place gives a tile another album without loading it again.
    void OnCoverContextChanged(Microsoft::UI::Xaml::FrameworkElement const& sender,
                               Microsoft::UI::Xaml::DataContextChangedEventArgs const&);
    void loadCover(Microsoft::UI::Xaml::Controls::Image const& image);
    void OnItemContextRequested(Microsoft::UI::Xaml::UIElement const&,
                                Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);
    void OnArtistContextRequested(Microsoft::UI::Xaml::UIElement const&,
                                  Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);

private:
    // The days or months the chart shows for the chosen period, and the listening in each.
    struct ChartData {
        std::chrono::year_month_day first, last;
        camel::server::PlayBucketSize step = camel::server::PlayBucketSize::Day;
        std::vector<camel::server::PlayBucket> buckets;
    };

    // A row shows as many of its items as fit its width.
    void fill(Microsoft::UI::Xaml::Controls::ItemsControl const& row);
    void cancelCovers();
    // Reads the chart, the most played and the history of the chosen period.
    winrt::fire_and_forget loadPeriod();
    void showTiles();
    void showMonthSummary(const camel::server::PlayOverview& month, const std::optional<camel::server::PlayRankedGroup>& album);
    void drawChart();
    camel::server::PlayMetric metric();
    // The rows of a period list's "View all", paged like the library lists.
    ui::BrowseFetch periodFetch(std::wstring_view list);
    winrt::fire_and_forget refreshIfChanged();

    std::shared_ptr<camel::server::IServer> server_;
    Handlers handlers_;
    uint64_t generation_ = 0, periodGeneration_ = 0;
    bool periodPending_ = false;
    ui::LoadingRing loading_;
    Microsoft::UI::Dispatching::DispatcherQueueTimer changeTimer_{nullptr};
    uint64_t revision_ = 0;    // the library revision Home last read
    int64_t summaryAlbum_ = 0; // the month's album whose cover the summary shows
    bool probing_ = false;
    std::map<std::wstring, std::vector<Windows::Foundation::IInspectable>> rows_; // by the row's x:Name
    std::unordered_map<void*, camel::server::CancellationToken> covers_;
    std::unordered_map<void*, int64_t> coverAlbums_; // the album each tile's cover shows or is reading
    hstring period_ = L"month";                      // the chosen card's tag
    bool listening_ = false;                         // the Listening page shows rather than Home
    ChartData chart_;
    Microsoft::UI::Xaml::Controls::MenuFlyout artistMenu_{nullptr};
    std::string menuArtist_; // the artist the menu marks
};

} // namespace winrt::CamelPlayer::implementation

namespace winrt::CamelPlayer::factory_implementation {

struct HomeView : HomeViewT<HomeView, implementation::HomeView> {};

} // namespace winrt::CamelPlayer::factory_implementation
