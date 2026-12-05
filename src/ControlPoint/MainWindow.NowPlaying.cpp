// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "MainWindow.xaml.h"
#include "MainWindowParts.h"

#include <algorithm>
#include <filesystem>
#include <utility>
#include <vector>

#include "ArtworkLoader.h"
#include "Common/util/Log.h"
#include "Common/util/Text.h"
#include "CreditText.h"
#include "NowPlaying.h"
#include "PictureCredit.h"
#include "PlayerBarClick.h"
#include "ThemeBrush.h"
#include "UiText.h"
#include "Server/Library/Lyrics.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace camel;
using namespace camel::audio;
using ui::tr;
using namespace camel::server;

namespace winrt::CamelPlayer::implementation {

using namespace mainwindow;
using ui::NowPlayingState;

namespace {

constexpr unsigned kNowPlayingCoverPixels = 1024;
constexpr double kNowPlayingCreditSize = 20;
constexpr double kNowPlayingTextWidth = 900;

Style creditSeparator(StackPanel const& credit) {
    return credit.Resources().Lookup(box_value(L"CreditSeparatorStyle")).as<Style>();
}

} // namespace

void MainWindow::OnCoverClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    openNowPlaying(nowPlaying_ == NowPlayingState::Closed ? NowPlayingState::Open : NowPlayingState::Closed);
}

void MainWindow::OnPlayerBarTapped(Windows::Foundation::IInspectable const& sender, Input::TappedRoutedEventArgs const& e) {
    std::vector<ui::BarPart> parts;
    const auto bar = sender.as<DependencyObject>();
    for (auto at = e.OriginalSource().try_as<DependencyObject>(); at; at = Media::VisualTreeHelper::GetParent(at)) {
        const bool control = at.try_as<Primitives::ButtonBase>() || at.try_as<Primitives::RangeBase>() ||
                             at.try_as<Primitives::Selector>() || at.try_as<TextBox>() || at.try_as<InfoBar>();
        parts.push_back(control ? ui::BarPart::Control : ui::BarPart::Plain);
        if (at == bar) break;
    }
    if (!ui::togglesNowPlaying(parts)) return;
    e.Handled(true);
    openNowPlaying(nowPlaying_ == NowPlayingState::Closed ? NowPlayingState::Open : NowPlayingState::Closed);
}

void MainWindow::OnNowPlayingLyricsClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    settings_.nowPlayingLyrics = !settings_.nowPlayingLyrics;
    applySettingsNow();
}

void MainWindow::OnFullScreenClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    openNowPlaying(nowPlaying_ == NowPlayingState::FullScreen ? NowPlayingState::Open : NowPlayingState::FullScreen);
}

void MainWindow::OnNowPlayingLampClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    SignalPathFlyout().ShowAt(NowPlayingLampButton());
}

void MainWindow::OnUpNextClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    openNowPlaying(NowPlayingState::Closed);
    queueOpen_ = true;
    updateQueuePanel();
}

void MainWindow::OnNowPlayingSizeChanged(Windows::Foundation::IInspectable const&, SizeChangedEventArgs const& e) {
    if (e.PreviousSize().Width != e.NewSize().Width) layOutNowPlaying();
}

void MainWindow::openNowPlaying(NowPlayingState state) {
    const bool opening = nowPlaying_ == NowPlayingState::Closed && state != NowPlayingState::Closed;
    nowPlaying_ = state;
    const bool open = state != NowPlayingState::Closed;
    const bool fullScreen = state == NowPlayingState::FullScreen;
    showFullScreen(fullScreen);
    NowPlayingView().Visibility(open ? Visibility::Visible : Visibility::Collapsed);
    Grid::SetRow(NowPlayingView(), fullScreen ? 0 : 2);
    Grid::SetRowSpan(NowPlayingView(), fullScreen ? 3 : 1);
    Nav().IsEnabled(!open);
    AppTitleBar().Visibility(fullScreen ? Visibility::Collapsed : Visibility::Visible);
    const hstring tip = tr(open ? L"NowPlaying_Hide" : L"NowPlaying_Show");
    ToolTipService::SetToolTip(CoverButton(), box_value(tip));
    Automation::AutomationProperties::SetName(CoverButton(), tip);
    const hstring screen = tr(fullScreen ? L"NowPlaying_LeaveFullScreen" : L"NowPlaying_FullScreen");
    FullScreenText().Text(screen);
    FullScreenIcon().Glyph(fullScreen ? L"\xE73F" : L"\xE740");
    ToolTipService::SetToolTip(FullScreenButton(),
                               box_value(tr(fullScreen ? L"NowPlaying_LeaveFullScreenTip" : L"NowPlaying_FullScreenTip")));
    Automation::AutomationProperties::SetName(FullScreenButton(), screen);
    wakeNowPlaying();
    showTitleBack();
    if (!opening) return;
    lyricsCentered_ = false;
    lyricsScrolledAt_ = {};
    const auto path = server_ ? server_->snapshot().playback.pathUtf8 : std::string();
    if (path != lyricsPath_) loadLyrics(path);
    showLyrics();
    showNowPlayingCover();
    showNowPlayingExtras(shown_);
    loadArtistBackdrop();
}

Media::Brush MainWindow::nowPlayingLampBrush() {
    if (!ui::highContrast())
        if (const auto dark = NowPlayingView().Resources().ThemeDictionaries().TryLookup(box_value(L"Default")))
            if (const auto brush =
                    dark.as<ResourceDictionary>().TryLookup(box_value(hstring(L"NowPlaying" + std::wstring(lampColor_)))))
                return brush.as<Media::Brush>();
    return ui::shapeBrush(ElementTheme::Dark, lampColor_);
}

void MainWindow::showFullScreen(bool fullScreen) {
    using Microsoft::UI::Windowing::AppWindowPresenterKind;
    if (fullScreen == (AppWindow().Presenter().Kind() == AppWindowPresenterKind::FullScreen)) return;
    if (fullScreen) {
        windowedPresenter_ = AppWindow().Presenter();
        AppWindow().SetPresenter(AppWindowPresenterKind::FullScreen);
        return;
    }
    if (windowedPresenter_)
        AppWindow().SetPresenter(windowedPresenter_);
    else
        AppWindow().SetPresenter(AppWindowPresenterKind::Overlapped);
    windowedPresenter_ = nullptr;
}

void MainWindow::wakeNowPlaying() {
    NowPlayingControls().Opacity(1);
    NowPlayingControls().IsHitTestVisible(true);
    if (pointerHidden_) {
        ShowCursor(TRUE);
        pointerHidden_ = false;
    }
    stillTimer_.Stop();
    if (nowPlaying_ == NowPlayingState::FullScreen) stillTimer_.Start();
}

void MainWindow::restNowPlaying() {
    if (nowPlaying_ != NowPlayingState::FullScreen) return;
    NowPlayingControls().Opacity(0);
    NowPlayingControls().IsHitTestVisible(false);
    if (!pointerHidden_) {
        ShowCursor(FALSE);
        pointerHidden_ = true;
    }
}

void MainWindow::layOutNowPlaying() {
    if (lyricsReading_) return;
    const bool hasLyrics = !lyrics_.lines.empty();
    const auto layout =
        ui::nowPlayingLayout(settings_.nowPlayingLyrics, hasLyrics, Content().as<FrameworkElement>().ActualWidth());
    const bool split = layout == ui::NowPlayingLayout::Split;
    const bool lyricsShown = layout != ui::NowPlayingLayout::Details;
    NowPlayingDetails().Visibility(layout == ui::NowPlayingLayout::LyricsOnly ? Visibility::Collapsed : Visibility::Visible);
    Grid::SetColumnSpan(NowPlayingDetails(), split ? 1 : 2);
    if (lyricsShown && LyricsScroller().Visibility() == Visibility::Collapsed) lyricsCentered_ = false;
    LyricsScroller().Visibility(lyricsShown ? Visibility::Visible : Visibility::Collapsed);
    Grid::SetColumn(LyricsScroller(), split ? 1 : 0);
    Grid::SetColumnSpan(LyricsScroller(), split ? 1 : 2);
    NowPlayingLyricsButton().IsEnabled(hasLyrics);
    NowPlayingLyricsButton().IsChecked(hasLyrics && settings_.nowPlayingLyrics);
    const hstring name = tr(hasLyrics ? L"NowPlaying_Lyrics" : L"NowPlaying_NoLyrics");
    NowPlayingLyricsText().Text(name);
    Automation::AutomationProperties::SetName(NowPlayingLyricsButton(), name);
    ToolTipService::SetToolTip(
        NowPlayingLyricsButton(),
        hasLyrics ? box_value(tr(settings_.nowPlayingLyrics ? L"NowPlaying_HideLyrics" : L"NowPlaying_ShowLyrics")) : nullptr);
    const auto backdrop = ui::nowPlayingBackdrop(layout, artistPicture_);
    if (backdrop == shownBackdrop_) return;
    shownBackdrop_ = backdrop;
    redrawBackdrop();
}

void MainWindow::showBackdrop() {
    const bool artist = shownBackdrop_ == ui::NowPlayingBackdrop::ArtistPicture;
    NowPlayingArtistBackdrop().Visibility(artist ? Visibility::Visible : Visibility::Collapsed);
    NowPlayingBackdrop().Visibility(artist ? Visibility::Collapsed : Visibility::Visible);
    NowPlayingPictureCredit().Visibility(artist && pictureCredit_ ? Visibility::Visible : Visibility::Collapsed);
    NowPlayingAcrylic().Visibility(Visibility::Visible);
}

void MainWindow::redrawBackdrop() {
    NowPlayingBackdrop().Visibility(Visibility::Collapsed);
    NowPlayingArtistBackdrop().Visibility(Visibility::Collapsed);
    NowPlayingAcrylic().Visibility(Visibility::Collapsed);
    DispatcherQueue().TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()] {
        if (const auto self = weak.get()) self->showBackdrop();
    });
}

void MainWindow::showNowPlayingCover() {
    if (nowPlaying_ == NowPlayingState::Closed || coverPath_ == artworkPath_) return;
    coverPath_ = artworkPath_;
    NowPlayingCover().Source(nullptr);
    if (!coverPath_.empty())
        ui::loadArtwork(NowPlayingCover(), server_, {ArtworkKind::Track, 0, coverPath_, {}, kNowPlayingCoverPixels},
                        artworkToken_);
}

void MainWindow::showNowPlayingArtist(const std::vector<LibraryNamePart>& parts,
                                      const std::function<void(hstring const&)>& open) {
    ui::showCreditButtons(NowPlayingArtist(), parts, open, creditSeparator(NowPlayingArtist()), kNowPlayingCreditSize);
    fitNowPlayingArtist();
    const auto lead = std::ranges::find_if(parts, &LibraryNamePart::name);
    leadArtist_ = lead == parts.end() ? hstring{} : ui::utf8(lead->text);
    if (nowPlaying_ != NowPlayingState::Closed) loadArtistBackdrop();
}

void MainWindow::fitNowPlayingArtist() {
    ui::fitCreditButtons(NowPlayingArtist(), std::min(kNowPlayingTextWidth, NowPlayingDetails().ActualWidth()),
                         creditSeparator(NowPlayingArtist()), kNowPlayingCreditSize);
}

void MainWindow::showNowPlayingExtras(const Snapshot& snapshot) {
    if (nowPlaying_ == NowPlayingState::Closed) return;
    const auto& s = snapshot.playback;
    if (s.format && s.source) {
        if (isLossy(*s.format) && s.pathUtf8 != bitratePath_) loadBitrate(s.pathUtf8);
        NowPlayingFormat().Text(
            ui::nowPlayingFormat(*s.format, *s.source, s.pathUtf8 == bitratePath_ ? bitrateKbps_ : std::nullopt));
    } else {
        NowPlayingFormat().Text({});
    }
    const auto next = ui::upNext(snapshot.queue);
    UpNextButton().Visibility(next ? Visibility::Visible : Visibility::Collapsed);
    if (!next) return;
    const auto& path = next->source.pathUtf8();
    const hstring title =
        next->title.empty() ? hstring(std::filesystem::path(toWide(path)).stem().wstring()) : ui::utf8(next->title);
    const hstring artist = ui::utf8(next->artist);
    UpNextTitle().Text(title);
    UpNextArtist().Text(artist);
    UpNextArtist().Visibility(artist.empty() ? Visibility::Collapsed : Visibility::Visible);
    Automation::AutomationProperties::SetName(
        UpNextButton(), ui::format(L"NowPlaying_UpNextName", {std::wstring(artist.empty() ? title : title + L", " + artist)}));
    ToolTipService::SetToolTip(UpNextButton(), box_value(tr(L"NowPlaying_ShowQueue")));
    if (path == upNextPath_) return;
    upNextPath_ = path;
    upNextToken_.cancel();
    upNextToken_ = {};
    ui::loadArtwork(UpNextCover(), server_, {ArtworkKind::Track, 0, path}, upNextToken_);
}

winrt::fire_and_forget MainWindow::loadBitrate(std::string path) {
    auto strong = get_strong();
    bitratePath_ = path;
    bitrateKbps_.reset();
    if (!server_) co_return;
    auto server = server_;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::optional<uint32_t> kbps;
    try {
        if (const auto details = server->fileDetails(path); details.bitrateKbps) kbps = details.bitrateKbps;
    } catch (const std::exception& e) {
        camel::log::warn("now playing bitrate: %s", e.what());
    }
    co_await foreground;
    if (bitratePath_ != path) co_return;
    bitrateKbps_ = kbps;
    showNowPlayingExtras(shown_);
}

winrt::fire_and_forget MainWindow::loadArtistBackdrop() {
    auto strong = get_strong();
    if (leadArtist_ == backdropArtist_) co_return;
    backdropArtist_ = leadArtist_;
    pictureToken_.cancel();
    pictureToken_ = {};
    artistPicture_ = false;
    pictureCredit_ = false;
    NowPlayingArtistBackdrop().Source(nullptr);
    layOutNowPlaying();
    if (backdropArtist_.empty() || !server_) co_return;
    const auto name = to_string(backdropArtist_);
    auto server = server_;
    auto token = pictureToken_;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::optional<ArtistPicture> picture;
    try {
        picture = server->artistPicture(name, false, token);
    } catch (const std::exception& e) {
        camel::log::warn("now playing artist picture: %s", e.what());
    }
    co_await foreground;
    if (token.cancelled() || !picture || !(picture->chosen || picture->found)) co_return;
    artistPicture_ = true;
    pictureCredit_ = ui::showPictureCredit(NowPlayingPictureCredit(), *picture);
    ui::loadArtwork(NowPlayingArtistBackdrop(), server_, {ArtworkKind::Artist, 0, {}, name}, pictureToken_);
    layOutNowPlaying();
}

constexpr auto kLyricsFollowAgain = std::chrono::seconds(3);
constexpr double kLyricsDimmed = 0.6;

// Asked when a track starts, open or not, so that opening finds them; the Server reads them off this thread.
winrt::fire_and_forget MainWindow::loadLyrics(std::string path) {
    auto strong = get_strong();
    lyricsPath_ = path;
    lyrics_ = {};
    lyricsLit_.reset();
    LyricsLines().Children().Clear();
    lyricsReading_ = !path.empty() && server_;
    if (!lyricsReading_) {
        if (nowPlaying_ != NowPlayingState::Closed) showLyrics();
        co_return;
    }
    auto server = server_;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    auto read = server->lyrics(path);
    co_await foreground;
    if (lyricsPath_ != path) co_return;
    lyrics_ = std::move(read);
    lyricsReading_ = false;
    if (nowPlaying_ != NowPlayingState::Closed) showLyrics();
}

void MainWindow::showLyrics() {
    lyricsLit_.reset();
    lyricsCentered_ = false;
    auto lines = LyricsLines().Children();
    lines.Clear();
    layOutNowPlaying();
    if (lyrics_.lines.empty()) return;
    for (const auto& line : lyrics_.lines) {
        TextBlock text;
        text.Text(ui::utf8(line.text));
        text.Style(Application::Current()
                       .Resources()
                       .Lookup(box_value(lyrics_.synced ? L"TitleTextBlockStyle" : L"SubtitleTextBlockStyle"))
                       .as<Style>());
        text.TextAlignment(TextAlignment::Center);
        text.HorizontalAlignment(HorizontalAlignment::Center);
        text.TextWrapping(TextWrapping::Wrap);
        text.Opacity(lyrics_.synced ? kLyricsDimmed : 0.9);
        if (line.ms) {
            text.Tapped([this, ms = *line.ms](auto&&, auto&&) {
                const auto s = server_ ? server_->snapshot().playback : PlaybackSnapshot{};
                if (!s.source) return;
                Command seek;
                seek.kind = CommandKind::Seek;
                seek.frame = secondsToFrames(ms / 1000.0, s.source->sampleRate);
                submitCommand(std::move(seek));
                lyricsScrolledAt_ = {};
                lyricsCentered_ = false;
            });
        }
        lines.Append(text);
    }
    LyricsScroller().ChangeView(nullptr, 0.0, nullptr, true);
    // Paused, no snapshot follows to light the line, so the position is read once the lines are laid out.
    DispatcherQueue().TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()] {
        const auto self = weak.get();
        if (!self || !self->server_) return;
        const auto s = self->server_->snapshot().playback;
        if (s.source && s.source->sampleRate) self->followLyrics(framesToSeconds(s.position, s.source->sampleRate));
    });
}

// The lines of the stamp being sung lit and brought to the middle, unless the user scrolled in the last seconds.
void MainWindow::followLyrics(double seconds) {
    if (nowPlaying_ == NowPlayingState::Closed || !lyrics_.synced || lyrics_.lines.empty() ||
        LyricsScroller().Visibility() == Visibility::Collapsed)
        return;
    const auto at = camel::server::lyricLineAt(lyrics_, uint32_t(std::max(0.0, seconds) * 1000));
    auto lines = LyricsLines().Children();
    if (at != lyricsLit_) {
        lyricsLit_ = at;
        lyricsCentered_ = false;
        for (uint32_t i = 0; i < lines.Size(); ++i) {
            const bool lit = at && lyrics_.lines[i].ms == lyrics_.lines[*at].ms;
            lines.GetAt(i).as<TextBlock>().Opacity(lit ? 1.0 : kLyricsDimmed);
        }
    }
    if (!at || lyricsCentered_ || std::chrono::steady_clock::now() - lyricsScrolledAt_ < kLyricsFollowAgain) return;
    size_t last = *at;
    while (last + 1 < lyrics_.lines.size() && lyrics_.lines[last + 1].ms == lyrics_.lines[*at].ms) ++last;
    const auto first = lines.GetAt(uint32_t(*at)).as<FrameworkElement>();
    const auto end = lines.GetAt(uint32_t(last)).as<FrameworkElement>();
    const auto top = first.TransformToVisual(LyricsLines()).TransformPoint({0, 0}).Y;
    const auto bottom = end.TransformToVisual(LyricsLines()).TransformPoint({0, 0}).Y + float(end.ActualHeight());
    const double middle = (top + bottom) / 2.0 - LyricsScroller().ViewportHeight() / 2.0;
    LyricsScroller().ChangeView(nullptr, std::max(0.0, middle), nullptr, false);
    lyricsCentered_ = true;
}

void MainWindow::OnLyricsScrollerSizeChanged(Windows::Foundation::IInspectable const&, SizeChangedEventArgs const& e) {
    // Room above the first line and below the last, so that either can stand in the middle.
    const double half = e.NewSize().Height / 2;
    LyricsLines().Padding(ThicknessHelper::FromLengths(32, half, 32, half));
    lyricsCentered_ = false;
}

} // namespace winrt::CamelPlayer::implementation
