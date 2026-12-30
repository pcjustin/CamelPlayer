// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <map>

#include "MainWindow.g.h"
#include "LibraryView.xaml.h"
#include "PlaylistView.xaml.h"
#include "QueueCollection.h"
#include "QueueUndo.h"
#include "Server/Api/ServerApi.h"
#include "Server/Playback/Outputs.h"
#include "Server/Remote/Discovery.h"
#include "Server/Remote/RemoteAccess.h"
#include "Server/Remote/RemoteServer.h"
#include "Server/Support/Updates.h"
#include "TrayIcon.h"
#include "GlobalHotkeys.h"
#include "MediaControls.h"
#include "EqEditor.h"
#include "FileDetailsWindow.h"
#include "WaveformBar.h"
#include "Common/util/DataMove.h"
#include "Engine/ImpulseResponse.h"
#include "OwnWork.h"
#include "RepeatedPlay.h"
#include "SettingsPages.h"
#include "SkippedTrack.h"
#include "NowPlaying.h"

namespace winrt::CamelPlayer::implementation {

struct MainWindow : MainWindowT<MainWindow> {
    explicit MainWindow(std::shared_ptr<camel::server::IServer> server = {}) : server_(std::move(server)) {}
    // C++/WinRT calls this after construction; named XAML elements exist from here on.
    void InitializeComponent();

    // XAML event handlers
    void OnTextTrimmedChanged(Microsoft::UI::Xaml::Controls::TextBlock const& text,
                              Microsoft::UI::Xaml::Controls::IsTextTrimmedChangedEventArgs const&);
    void OnArtistCreditSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const& e);
    void OnPlayPauseClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnStopClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPreviousClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnNextClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnShuffleClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRepeatClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnSearchTextChanged(Microsoft::UI::Xaml::Controls::AutoSuggestBox const&,
                                               Microsoft::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs const&);
    void OnSearchQuerySubmitted(Microsoft::UI::Xaml::Controls::AutoSuggestBox const&,
                                Microsoft::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs const&);
    void OnSearchAccelerator(Microsoft::UI::Xaml::Input::KeyboardAccelerator const&,
                             Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs const&);
    void OnGoToPlayingAccelerator(Microsoft::UI::Xaml::Input::KeyboardAccelerator const&,
                                  Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs const&);
    winrt::fire_and_forget OnResetClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOpenDataFolderClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnMoveDataClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnDiagnosticBundleClick(Windows::Foundation::IInspectable const&,
                                                   Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnGuideClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnQueueToggleClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnQueueClearClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // Settings › Interface › Accent colour.
    void OnAccentWindowsClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnAccentCustomClick(Windows::Foundation::IInspectable const&,
                                               Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnQueueSaveClick(Windows::Foundation::IInspectable const&,
                                            Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnQueueDoubleTapped(Windows::Foundation::IInspectable const&,
                             Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&);
    void OnQueueRemoveEntryClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnQueueKeyDown(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
    void OnQueuePreviewKeyDown(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
    void OnItemContextRequested(Microsoft::UI::Xaml::UIElement const&,
                                Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);
    void OnQueueContextRequested(Microsoft::UI::Xaml::UIElement const&,
                                 Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);
    void OnQueueDragItemsCompleted(Microsoft::UI::Xaml::Controls::ListViewBase const&,
                                   Microsoft::UI::Xaml::Controls::DragItemsCompletedEventArgs const&);
    void OnCoverClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayerBarTapped(Windows::Foundation::IInspectable const& sender,
                           Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const& e);
    void OnPlayerTrackContextRequested(Microsoft::UI::Xaml::UIElement const&,
                                       Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);
    void OnPlaybackFavoriteClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void showPlaybackFavorite(bool favorite);
    void OnAlbumLinkClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSliderValueChanged(Windows::Foundation::IInspectable const&,
                              Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
    void OnSleepClick(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnFileCheckClick(Windows::Foundation::IInspectable const&,
                                            Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnFileCheckMonthlyToggled(Windows::Foundation::IInspectable const&,
                                                     Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnNavItemInvoked(Microsoft::UI::Xaml::Controls::NavigationView const&,
                          Microsoft::UI::Xaml::Controls::NavigationViewItemInvokedEventArgs const& e);
    void OnNavSelectionChanged(Microsoft::UI::Xaml::Controls::NavigationView const&,
                               Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const&);
    void OnQueueAutoplayClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnHotkeyDefaultsClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // Shortcuts while the window is in front (docs/Plan.md §8.4); never while text is typed or a dialog or menu is open.
    void OnWindowKeyDown(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
    void OnSettingChanged(Windows::Foundation::IInspectable const&,
                          Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnNumberChanged(Microsoft::UI::Xaml::Controls::NumberBox const&,
                         Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&);
    // A window takes its language when it is built, so a new language needs a new window on the same Server.
    void onReplace(std::function<void(std::shared_ptr<camel::server::IServer>)> replace) { replaceWindow_ = std::move(replace); }
    // The window a language change replaces: where it stood, for this one to stand there.
    void takeOverFrom(MainWindow& old);
    void OnTitleBarSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnSettingsSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const& e);
    void OnSettingsPlaceSelected(Windows::Foundation::IInspectable const&,
                                 Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnSettingsPlaceClick(Windows::Foundation::IInspectable const&,
                              Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& e);
    void OnSettingsCrumbClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSettingsSearchChanged(Windows::Foundation::IInspectable const&,
                                 Microsoft::UI::Xaml::Controls::TextChangedEventArgs const&);
    void OnSettingsSearchKeyDown(Windows::Foundation::IInspectable const&,
                                 Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& e);
    void OnSettingsResultClick(Windows::Foundation::IInspectable const&,
                               Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& e);
    void OnLanguageChanged(Windows::Foundation::IInspectable const&,
                           Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    winrt::fire_and_forget OnAsioPanelClick(Windows::Foundation::IInspectable const&,
                                            Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRefreshDevicesClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnAddFolderClick(Windows::Foundation::IInspectable const&,
                                            Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnScanNowClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // Automatic updates (docs/Plan.md §8.6).
    void OnDiscordToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAnalysisTimeChanged(Microsoft::UI::Xaml::Controls::TimePicker const&,
                               Microsoft::UI::Xaml::Controls::TimePickerSelectedValueChangedEventArgs const&);
    void OnPositionPointerMoved(Windows::Foundation::IInspectable const&,
                                Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnEqToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnEqPresetChanged(Windows::Foundation::IInspectable const&,
                           Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    winrt::fire_and_forget OnEqSavePresetClick(Windows::Foundation::IInspectable const&,
                                               Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnEqDeletePresetClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnEqImportClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnEqExportClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnEqResetClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnDspMenuOpening(Windows::Foundation::IInspectable const&, Windows::Foundation::IInspectable const&);
    void OnOutputButtonClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnQueueMenuOpening(Windows::Foundation::IInspectable const&, Windows::Foundation::IInspectable const&);
    void OnStartWithWindowsToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnLyricsScrollerSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnNowPlayingSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const& e);
    void OnNowPlayingLyricsClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnFullScreenClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnNowPlayingLampClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnUpNextClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAddFirewallRuleClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    // This computer and others (docs/Plan.md §17.8).
    void useRemoteAccess(std::shared_ptr<camel::server::RemoteAccess> access);
    void OnAllowControlToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnCodeRequiredToggled(Windows::Foundation::IInspectable const&,
                                                 Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAddControlFirewallRuleClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnNetworkSettingsClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnShowPairingCodeClick(Windows::Foundation::IInspectable const&,
                                                  Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnResetOwnerClick(Windows::Foundation::IInspectable const&,
                                             Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnControlAnotherClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayHereClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnRenameDeviceClick(Windows::Foundation::IInspectable const&,
                                               Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnOwnNameClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnConnectListenBrainzClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnDisconnectListenBrainzClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnListenBrainzTokenChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnListenBrainzTokenKeyDown(Windows::Foundation::IInspectable const&,
                                    Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
    void OnConnectionUpdateClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnUpdateServerClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnVolumeChanged(Windows::Foundation::IInspectable const&,
                         Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
    void OnVolumeWheel(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
    void OnMuteClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayerVolumeChanged(Windows::Foundation::IInspectable const&,
                               Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
    void OnPlayerMuteClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSettingToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnVolumeSettingsClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPlayerRowSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    void OnReplayGainChanged(Windows::Foundation::IInspectable const&,
                             Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnReplayGainValueChanged(Microsoft::UI::Xaml::Controls::NumberBox const&,
                                  Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&);
    void OnReplayGainToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnCrossfadeSecondsChanged(Microsoft::UI::Xaml::Controls::NumberBox const&,
                                   Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&);
    void OnDspRestoreOrderClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnCrossfeedToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnCrossfeedPresetChanged(Windows::Foundation::IInspectable const&,
                                  Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnCrossfeedValueChanged(Microsoft::UI::Xaml::Controls::NumberBox const&,
                                 Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&);
    void OnConvolutionToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnMonoToggled(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnConvolutionChooseClick(Windows::Foundation::IInspectable const&,
                                                    Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnConvolutionRemoveClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnCheckUpdatesClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnUpdateInstallClick(Windows::Foundation::IInspectable const&,
                                                Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnUpdateNotesClick(Windows::Foundation::IInspectable const&,
                                              Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnUpdateSkipClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnUpdateBarClosed(Microsoft::UI::Xaml::Controls::InfoBar const&,
                           Microsoft::UI::Xaml::Controls::InfoBarClosedEventArgs const&);
    void OnUpdateCancelClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnPaneToggleRequested(Microsoft::UI::Xaml::Controls::TitleBar const&, Windows::Foundation::IInspectable const&);
    void OnTitleBackRequested(Microsoft::UI::Xaml::Controls::TitleBar const&, Windows::Foundation::IInspectable const&);
    // The installation check (docs/Plan.md §8.6).
    void OnCheckInstallClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnRepairClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    winrt::fire_and_forget OnRepairDetailsClick(Windows::Foundation::IInspectable const&,
                                                Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRepairSkipClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnRepairCancelClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);

private:
    // The brush `key` in the theme the window's content shows.
    Microsoft::UI::Xaml::Media::Brush themeBrush(const wchar_t* key) const;
    void fitPlayerArtist();
    void populateSettings(); // fills every control from settings_
    void buildSettings();
    void addLibraryPage();
    void addOutputsPage();
    void addOutputPage();
    void addPlaybackPage();
    void addDspPage();
    void addDspNodePages();
    void addInterfacePage();
    void addConnectionsPage();
    void addAboutPage();
    bool settingsBack();
    void addReset(ui::SettingsPage& page, const std::function<void()>& then, const wchar_t* textKey);
    winrt::fire_and_forget askReset(hstring title, hstring text, std::function<void()> then);
    void resetSettings(camel::SettingsPage page);
    void showLibraryFolders();
    winrt::fire_and_forget readOneAtATime(int64_t root, bool on);
    winrt::fire_and_forget removeFolder(camel::server::LibraryRootInfo root);
    void openSettings(ui::SettingsPlace place, const std::optional<ui::OutputKey>& output = {});
    void showSettingsPlace(ui::SettingsPlace place, const std::optional<ui::OutputKey>& output = {},
                           const std::optional<hstring>& focus = {});
    void showSettingsHeader();
    hstring settingsOwner(ui::SettingsOwner owner) const;
    void showSettingsOwners();
    void layOutSettings();
    void findSettings();
    void lightSetting(hstring const& key);
    void enableAnalysisHours();
    std::unique_ptr<ui::SettingsPages> pages_;

    ui::OutputKey outputInUse() const;
    ui::OutputKey dspOutput() const;
    hstring labelOf(const ui::OutputKey& output) const;
    camel::server::SettingsDto parametersOf(const ui::OutputKey& output) const;
    void changeOutput(const ui::OutputKey& output, const std::function<void(camel::server::SettingsDto&)>& change);
    void listOutputs(const std::vector<camel::server::OutputRow>& rows, const std::vector<hstring>& states);
    void addOutputRow(ui::SettingGroup& group, const camel::server::OutputRow& row, hstring const& state);
    void enableOutput(const camel::server::OutputRow& row, bool enabled);
    void fillOutputPage();
    void refreshShownOutput();
    void setOutputPageDsp(const camel::OutputDsp& dsp);

    void showEq();
    void eqChanged(bool final);
    uint32_t eqRate() const;
    void showDsp();
    void showChain();
    void setDspOutput(const ui::OutputKey& output);
    void changeDsp(const std::function<void(camel::server::SettingsDto&)>& change, bool final = true);
    void changeDspOf(const ui::OutputKey& output, const std::function<void(camel::server::SettingsDto&)>& change,
                     bool final = true);
    void moveDspNode(camel::audio::DspNode node, int by);
    void placeDspNode(camel::audio::DspNode node, size_t to);
    void pressStep(camel::audio::DspNode node, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
    void dragStep(camel::audio::DspNode node, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
    void dropStep(camel::audio::DspNode node, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
    void cancelStep(camel::audio::DspNode node, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
    void showVolume();
    void showVolumeMode(const camel::server::SettingsDto& p);
    void showVolumeLevel();
    void fitStatus();
    void changeLanguage();
    winrt::fire_and_forget replaceOnceIdle(std::shared_ptr<camel::server::IServer> server);
    // One row of the signal path (docs/Plan.md §8.1): a step, what follows it, its state and the stage it belongs to.
    camel::VolumeMode chosenVolumeMode(camel::Backend backend);
    enum class PathState : uint8_t { BitPerfect, Lossless, Processed, Lossy, AtTrackChanges };
    enum class PathStage : uint8_t { Source, Processing, Output };
    struct PathStep {
        hstring name;
        hstring detail;
        PathState state = PathState::BitPerfect;
        PathStage stage = PathStage::Source;
        hstring device; // the device or receiver a step plays through, on its own line above the detail
        bool operator==(const PathStep&) const = default;
    };
    // `group` counts the devices or receivers of a group playing, 0 for one.
    void showSignalPath(std::vector<PathStep> steps, size_t group = 0);
    void repaintTheme();
    void showLoudnessProgress();
    void showDiscordStatus(const camel::server::DiscordStatus& status);
    void showListenBrainz();
    void allowListenBrainz();
    winrt::fire_and_forget connectListenBrainz(std::string token);
    void showDspSummary();
    winrt::fire_and_forget loadConvolution();
    void populateOutputs();
    void showOutputsOf(const camel::server::SettingsDto& server);
    void changeOutputs(std::function<void(camel::Settings&, const camel::server::DeviceCatalog&)> const& change);
    winrt::fire_and_forget askAddHQPlayer();
    winrt::fire_and_forget askRenameOutput(camel::Backend backend, std::string id, std::string alias, hstring label);
    winrt::fire_and_forget askDeleteOutput(camel::Backend backend, std::string id, hstring label);
    winrt::fire_and_forget askAirPlayPairing(camel::server::OutputRow row, hstring label, std::function<void()> then);
    winrt::fire_and_forget askFirewallRule();
    winrt::fire_and_forget addFirewallRule();
    winrt::fire_and_forget readFirewallRule();
    void readSettingsFromUi(); // controls -> settings_
    void showOutputParameters(const camel::server::SettingsDto& p);
    void readOutputParameters(camel::server::SettingsDto& p);
    void settingsChanged();
    void submitSettings();
    void updateBackendGroups();
    void refreshFromServer();
    void applySnapshot(const camel::server::Snapshot& snapshot);
    // The playing track's place: the slider, the waveform's played part, the time and the lyrics line; returns the
    // position and the length in seconds.
    std::pair<double, double> showPosition(const camel::server::PlaybackSnapshot& s);
    bool movesOnlyThePosition(const camel::server::Snapshot& snapshot) const;
    // The command's id at the Server, or 0 when it was not sent.
    uint64_t submitCommand(camel::server::Command command);
    void showPage(winrt::hstring const& tag);
    // Selects the navigation item with this tag; its page opens through the selection handler.
    void selectPage(winrt::hstring const& tag);
    void viewAll(winrt::hstring const& list, winrt::hstring const& title, ui::BrowseFetch fetch, bool byTime);
    void showSearchResults(winrt::hstring const& query);
    void returnToPage(winrt::hstring const& tag);
    std::function<void()> openLibraryOverPage();
    void showSuggestions(const camel::server::LibrarySearchResults& results, winrt::hstring const& text);
    // What a suggestion opens; the list holds them in display order next to their items.
    struct Suggestion {
        enum class Kind : uint8_t { Track, Album, Artist, All } kind;
        int64_t id = 0;
        std::string value; // track path or artist name
        winrt::hstring title;
    };
    std::vector<Suggestion> suggestions_;
    winrt::Windows::Foundation::Collections::IVector<winrt::Windows::Foundation::IInspectable> suggestionItems_{nullptr};
    camel::server::CancellationToken searchToken_;
    uint64_t searchGeneration_ = 0;
    int64_t frameLast_ = 0, frameWindow_ = 0;
    std::vector<double> frameIntervals_;
    void recordFrame();
    winrt::hstring shownTag_ = L"albums", pageTitle_;
    winrt::hstring shownArtist_; // the player bar's artist credit
    void removeSelectedQueueEntries();
    void moveQueueEntries(int step);
    void nameDspButton();
    // The selected queue entries in queue order, or the right-clicked one when it is not selected.
    std::vector<Windows::Foundation::IInspectable> queueMenuItems();
    // Lists the library folders once pending commands have run; the Server is queried off the UI thread.
    winrt::fire_and_forget refreshRoots();
    void showRoots(Microsoft::UI::Xaml::Controls::ListView const& list);
    winrt::fire_and_forget showDataLocation();
    void showLibraryGrids();
    void showLibraryOrder();
    winrt::fire_and_forget offerDataMove(std::filesystem::path current, std::filesystem::path chosen,
                                         camel::DataMoveRefusal refusal, bool holds, uintmax_t size);
    void applySettingsNow();
    // First-run guide (docs/Plan.md release section): folders, then output; finishing or skipping records it.
    winrt::fire_and_forget showFirstRunGuide();
    winrt::fire_and_forget showFirstRunGuideIfDue();
    // This computer and others: the Server's own window serves the API through access_, a Control point pairs through
    // its RemoteServer.
    std::shared_ptr<camel::server::DevicePairing> devicePairing() const;
    void populateComputers();
    winrt::fire_and_forget refreshComputers();
    void showCodeRequired(bool required);
    winrt::fire_and_forget allowControl();
    winrt::fire_and_forget stopControl();
    Windows::Foundation::IAsyncAction addControlFirewallRule();
    winrt::fire_and_forget revokeDevice(std::string id, std::wstring name, bool mine);
    // The CamelPlayers found to control, `preferred` chosen and tried at once when it is among them.
    winrt::fire_and_forget chooseServerToControl(std::string preferred = {});
    winrt::fire_and_forget switchToControl(camel::ControlledServer target);
    winrt::fire_and_forget playHere();
    winrt::fire_and_forget restartInRole();
    // A music folder on the Server's computer, for a Control point (docs/Plan.md §17.8).
    winrt::fire_and_forget chooseServerFolder();
    // Several Control points at once (docs/Plan.md §17.8): the link to another computer's Server, and what another
    // device did to the zone this window follows or to them all.
    void showLink();
    void showConnectionUpdate();
    void sayOwnUpdate(hstring const& said);
    std::shared_ptr<camel::server::RemoteServer> serverToUpdate();
    winrt::fire_and_forget updateServer();
    winrt::fire_and_forget tellServerIsBack(std::weak_ptr<camel::server::RemoteServer> server,
                                            Microsoft::UI::Xaml::Controls::ContentDialog told, std::wstring name,
                                            std::string asked);
    std::shared_ptr<camel::server::RemoteServer> asked_;
    bool askingServer_ = false;
    void enablePlayerBar();
    // "CamelPlayer on <name>" in the title bar while this computer controls another (docs/Plan.md §17.8).
    void showComputerName();
    void forgetTheRunShown();
    void showChanges(const camel::server::Snapshot& snapshot);
    std::string ownDevice() const;
    std::optional<camel::server::IServer::Link> shownLink_;
    std::string changesZone_; // the zone whose changes are shown, the one followed
    bool pauseTold_ = false;
    bool fetching_ = false;
    uint64_t shownChange_ = 0;                   // its last change shown or passed over
    uint64_t shownNotice_ = 0;                   // the last change of no one zone shown or passed over
    uint64_t shownTransfer_ = 0;                 // the last Transfer to… seen
    bool changesKnown_ = false;                  // the first snapshot set where the changes start
    bool offeredOwnUpdate_ = false;              // this Control point, older than its Server, looked for its own update
    uint64_t settingsStamp_ = 0;                 // the last settings this window sent
    uint64_t refreshStamp_ = 0, refreshRun_ = 0; // the device scan this window asked for, while it runs
    camel::server::SettingsDto serverSettings_;  // the Server's, as the last snapshot had them
    std::shared_ptr<camel::server::RemoteAccess> access_;
    uint64_t computersRefresh_ = 0;
    hstring serverName_;
    int computersTicks_ = 0;     // refresh ticks since the paired devices were last read
    bool refreshFailed_ = false; // the Server did not answer the last refresh, which the log said once
    bool guideOpen_ = false;
    Microsoft::UI::Xaml::Controls::ListView guideFolders_{nullptr};
    // Shows the running library scan in Settings; reads counters, not the database.
    void showScanProgress(const camel::server::LibraryScanProgress& progress);
    winrt::fire_and_forget refreshProgress();
    bool progressReading_ = false;
    std::optional<camel::server::LoudnessProgress> loudness_;

    camel::server::CancellationToken artworkToken_;
    std::string artworkPath_;
    camel::server::SettingsDto settings_;
    std::shared_ptr<camel::server::IServer> server_;
    camel::server::SnapshotCursor cursor_;
    camel::server::Snapshot shown_; // the snapshot last applied
    std::vector<camel::server::LibraryRootInfo> roots_;
    void setSleep(std::optional<camel::server::SleepRequest> sleep);
    winrt::fire_and_forget askSleepMinutes();
    void showSleep(const camel::server::Snapshot& snapshot);
    winrt::fire_and_forget refreshFileCheck();
    void showFileCheck(const camel::server::FileCheckProgress& progress,
                       std::optional<std::vector<camel::server::FileProblem>> problems);
    std::optional<camel::server::FileCheckProgress> shownFileCheck_;
    std::optional<camel::server::ListenBrainzStatus> listenBrainz_;
    bool listenBrainzAsking_ = false;
    uint64_t listenBrainzAsked_ = 0;
    bool fileCheckReading_ = false;
    bool showingFileCheck_ = false;
    int fileCheckTicks_ = 0;
    Microsoft::UI::Dispatching::DispatcherQueueTimer uiTimer_{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer seekTimer_{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer eqTimer_{nullptr};
    std::unique_ptr<ui::EqEditor> eqEditor_;
    std::unique_ptr<ui::WaveformBar> waveformBar_;
    std::string waveformPath_;
    std::chrono::steady_clock::time_point waveformAsked_;
    bool waveformFetching_ = false;
    double positionTotal_ = 0.0;
    Microsoft::UI::Xaml::Controls::ToolTip positionTip_{nullptr};
    winrt::fire_and_forget fetchWaveform();
    ui::FileDetailsWindow fileDetails_;
    Microsoft::UI::Xaml::Controls::MenuFlyout playerTrackMenu_{nullptr};
    void showFileDetails(const std::string& pathUtf8, hstring const& title);
    bool openFocusedFileDetails();
    // The impulse response the DSP card shows, read for `impulseRate_`; `impulseLoads_` drops a superseded read.
    camel::audio::Impulse impulse_;
    std::string impulseFile_;
    uint32_t impulseRate_ = 0;
    uint64_t impulseLoads_ = 0;
    // The last play request and when it came, so the second click of a double click does not play it again.
    ui::RepeatedPlay repeatedPlay_;
    ui::OwnWork ownWork_;
    std::vector<PathStep> shownPath_;
    size_t shownPathGroup_ = 0;
    // The theme brushes the playback state shows now, painted again when the theme changes.
    const wchar_t* lampColor_ = L"ControlStrongFillColorDisabledBrush";
    const wchar_t* dspColor_ = L"TextFillColorPrimaryBrush";
    bool dspActive_ = false;
    winrt::hstring dspButtonName_;         // what the DSP button is named while DSP leaves the signal as it is
    int volumeWheel_ = 0;                  // the part of a wheel notch not yet applied
    std::optional<uint32_t> playerVolume_; // the network player's own level, as the Server last reported it
    bool playerMuted_ = false;
    std::optional<double> playerVolumeDb_;                      // HQPlayer's level in dB, which `playerVolume_` stands for
    std::chrono::steady_clock::time_point playerVolumeMovedAt_; // until it settles, the slider stays where the user left it
    std::vector<camel::server::ReceiverState> receivers_;       // the AirPlay group in use
    std::map<std::string, std::chrono::steady_clock::time_point> receiverMovedAt_;
    uint64_t shownReceiverLeft_ = 0;
    // A skip from before the first snapshot of the zone followed is not told.
    ui::SkipsTold skipsTold_;
    std::pair<std::string, std::vector<uint64_t>> shownDamage_;
    void showReceiverVolumes();
    void showStartWithWindows();
    void openNowPlaying(ui::NowPlayingState state);
    void showFullScreen(bool fullScreen);
    void wakeNowPlaying();
    void restNowPlaying();
    void layOutNowPlaying();
    void showBackdrop();
    void redrawBackdrop();
    void showNowPlayingCover();
    Microsoft::UI::Xaml::Media::Brush nowPlayingLampBrush();
    void showNowPlayingArtist(const std::vector<camel::server::LibraryNamePart>& parts,
                              const std::function<void(hstring const&)>& open);
    void fitNowPlayingArtist();
    void showNowPlayingExtras(const camel::server::Snapshot& snapshot);
    winrt::fire_and_forget loadBitrate(std::string path);
    winrt::fire_and_forget loadArtistBackdrop();
    winrt::fire_and_forget loadLyrics(std::string path);
    void showLyrics();
    void followLyrics(double seconds);
    ui::NowPlayingState nowPlaying_ = ui::NowPlayingState::Closed;
    Microsoft::UI::Windowing::AppWindowPresenter windowedPresenter_{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer stillTimer_{nullptr};
    std::optional<Windows::Foundation::Point> pointerAt_;
    bool pointerHidden_ = false;
    std::string coverPath_;
    std::string bitratePath_;
    std::optional<uint32_t> bitrateKbps_;
    std::string upNextPath_;
    camel::server::CancellationToken upNextToken_;
    hstring leadArtist_, backdropArtist_;
    camel::server::CancellationToken pictureToken_;
    bool artistPicture_ = false;
    bool pictureCredit_ = false;
    ui::NowPlayingBackdrop shownBackdrop_ = ui::NowPlayingBackdrop::Cover;
    bool lyricsReading_ = false;
    std::string lyricsPath_; // the track whose lyrics are shown or asked for
    camel::server::Lyrics lyrics_;
    std::optional<size_t> lyricsLit_; // the first line of the stamp being sung
    bool lyricsCentered_ = false;     // the lit line was brought to the middle since the user last scrolled
    std::chrono::steady_clock::time_point lyricsScrolledAt_;
    bool populating_ = false;     // ignore control events while filling controls
    bool sliderUpdating_ = false; // ignore slider events caused by position updates
    bool queueOpen_ = false;
    hstring shownPlayName_, shownPlayTip_;
    bool navCompacted_ = false;
    double pendingSeek_ = 0;
    uint64_t shownRevision_ = 0;
    std::string shownAsking_;
    uint64_t shownCommandId_ = 0;
    uint64_t shownFinishedId_ = 0;
    // The pairing an AirPlay pairing dialog waits for: its command, and what it does with the command's error.
    struct PendingPairing {
        uint64_t command = 0;
        std::function<void(const std::optional<camel::server::Failure>&)> done;
    };
    std::optional<PendingPairing> pairing_;
    uint64_t shownQueueRevision_ = UINT64_MAX;
    std::string shownQueueZone_;
    uint64_t shownQueueMarks_ = UINT64_MAX;
    camel::server::RepeatMode shownRepeat_ = camel::server::RepeatMode::Off;
    std::wstring shownStatus_; // the badges' texts when their fit was last checked
    // The playing track's library file and whether the playback bar shows it as a favorite.
    int64_t playbackFile_ = 0;
    bool playbackFavorite_ = false;
    uint64_t shownQueueEntryId_ = UINT64_MAX;
    bool queueShownMeasured_ = false;
    winrt::com_ptr<ui::QueueCollection> queueItems_ = winrt::make_self<ui::QueueCollection>();
    void updateQueuePanel();
    void colorCaptionButtons();
    void showTitleBack();
    void showPlayerArtist(hstring const& artist);
    void openArtist(hstring const& artist);
    // The zone picker the output button opens (docs/Plan.md §5.12): a row for each zone while it is open.
    struct ZoneRow {
        std::string zone;
        camel::server::OutputRow output;
        Microsoft::UI::Xaml::Controls::Button select{nullptr};
        Microsoft::UI::Xaml::Controls::FontIcon icon{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock title{nullptr}, detail{nullptr};
        Microsoft::UI::Xaml::Controls::Button pause{nullptr};
    };
    Microsoft::UI::Xaml::Controls::Flyout zonePicker_{nullptr};
    std::vector<ZoneRow> zoneRows_;
    Microsoft::UI::Xaml::Controls::Button pauseAllButton_{nullptr};
    // The other CamelPlayers on the LAN at the zone picker's foot, the last ones found shown while it looks again.
    std::vector<camel::server::FoundServer> otherComputers_;
    Microsoft::UI::Xaml::Controls::StackPanel otherComputerRows_{nullptr};
    bool findingComputers_ = false;
    winrt::fire_and_forget findOtherComputers();
    void showOtherComputers();
    void showZoneRows(const camel::server::Snapshot& snapshot);
    void fillZoneActions(Microsoft::UI::Xaml::Controls::MenuFlyout const& menu, const std::string& id);
    winrt::fire_and_forget askGroupZones(std::string id);
    // Transfer to… (docs/Plan.md §5.12): the other zones, one of which takes `from`'s queue.
    void fillTransferMenu(Microsoft::UI::Xaml::Controls::MenuFlyoutSubItem const& menu, const std::string& from);
    winrt::fire_and_forget transferZone(std::string from, std::string to);
    winrt::hstring zoneLabel(const camel::server::Snapshot& snapshot, const camel::server::ZoneSnapshot& zone) const;
    // A member of a group of this computer's outputs, by its output's name as the window shows it.
    winrt::hstring memberLabel(const camel::server::Snapshot& snapshot, const std::string& member) const;
    void nameZoneButton(const camel::server::Snapshot& snapshot);
    bool zonePlays(const camel::server::OutputRow& row) const;
    winrt::fire_and_forget askTurnOffOutput(camel::server::OutputRow row, winrt::hstring label);
    void selectZone(const std::string& id);
    void selectZoneOf(const camel::server::ZoneSnapshot& zone);
    void openZonePicker();
    bool askSameNamedOutputs(std::function<void()> then);
    winrt::fire_and_forget askOutputName(camel::server::OutputRow row, bool enable, std::function<void()> then);
    bool askingName_ = false; // a question for an output's name is open
    std::vector<winrt::hstring> zonesPlaying() const;
    winrt::fire_and_forget requestExit();
    bool exitAsking_ = false; // Exit's question is open
    winrt::hstring zoneName(const camel::server::Snapshot& snapshot, const std::string& id) const;
    winrt::hstring dspOutputLabel_; // the output in use, as the DSP cards and menu name it
    // Whether the network players' firewall rule exists, read in the background: listing the rules takes 15-25 ms.
    std::optional<bool> firewallRule_;
    bool firewallReading_ = false;
    bool firewallAsk_ = false; // a player was enabled before the rule was known
    // Goes back in the library pages, or from Listening to Home, when the title bar offers Back.
    bool goBack();
    bool listeningShown();
    void applyTheme();
    // Notification-area residency (docs/Plan.md §8.4).
    void hideToTray();
    void takePlace();
    void keepPlace(); // kept in the interface settings for the next start
    void showFromTray();
    int iconCopy_ = 0; // which of the icons' two copies the window holds

public:
    // Started with Windows: the window is not shown until the tray opens it.
    void startInTray();
    // The icons again with new handles once the UI thread is idle after the window was shown, for the taskbar to ask for
    // them again (OP-R60).
    void showIconAgain();

private:
    // Hidden or minimized, the window stops refreshing what it shows.
    void setRefreshing(bool refreshing);
    std::unique_ptr<ui::TrayIcon> tray_;
    // System integration (docs/Plan.md §8.4): media keys and the Windows media flyout, and global hotkeys.
    std::unique_ptr<ui::MediaControls> media_;
    std::unique_ptr<ui::GlobalHotkeys> hotkeys_;
    std::array<bool, ui::GlobalHotkeys::kActions> hotkeysTaken_{};
    std::optional<ui::GlobalHotkeys::Action> capturing_;
    void applyHotkeys();
    void showHotkeys();
    void submitKind(camel::server::CommandKind kind);
    bool exiting_ = false;
    bool replaced_ = false; // a new window goes on with the Server
    bool openInterfacePage_ = false;
    std::function<void(std::shared_ptr<camel::server::IServer>)> replaceWindow_;
    bool inTray_ = false;
    bool minimized_ = false;
    // Switching backend keeps the same hardware; false when the new backend lists no matching device.
    void showStatusNotices(const camel::server::PlaybackSnapshot& s);
    void showError(camel::audio::ErrorCode code, const std::string& detail, camel::Backend backend);
    std::string loggedError_;
    void showFailedWork(const ui::FailedWork& work, camel::Backend backend);
    void showErrorDot();
    void showReceiverAsking();
    void showNowPlaying(const ui::NowPlaying& was);
    winrt::fire_and_forget readPlayingFolders(int64_t file);

    // Playlists (docs/Plan.md §7.9, §8.3).
    void extendPlaylistMenu(Microsoft::UI::Xaml::Controls::MenuFlyout const& menu,
                            const std::function<ui::SourceFetch()>& selection);
    // Creates a playlist from, or adds to `playlist`, what `fetch` collects; over 1,000 tracks are confirmed first.
    void runPlaylistAction(ui::SourceFetch fetch, std::optional<int64_t> playlist, std::string name);
    winrt::fire_and_forget applyPlaylistAction(std::vector<camel::server::PlaylistSource> sources,
                                               camel::server::SelectionPreview preview, std::optional<int64_t> playlist,
                                               std::string name);
    winrt::fire_and_forget askNewPlaylist(ui::SourceFetch fetch);
    void showPlaylistChange(const camel::server::PlaylistChange& change, bool created);
    // An action on a library selection was refused: the library changed after the selection was made.
    void showSelectionChanged();
    void showPlaylistNotice(winrt::hstring const& title, winrt::hstring const& message, bool error,
                            std::optional<camel::server::PlaylistUndo> undo = std::nullopt, int64_t playlist = 0);
    void undoPlaylistNotice();
    void showQueueCleared(const ui::ClearedQueue& cleared);
    void populateAccent();
    std::string shownAccent_; // the accent the window shows, as settings_.accentColor had it
    void chooseAccent(std::string accent);
    winrt::fire_and_forget undoClear(ui::ClearedQueue cleared);
    // Lists the playlists under Playlists in the navigation pane; `then` runs once they are shown.
    winrt::fire_and_forget refreshPlaylists(std::function<void()> then = {});
    void showPlaylistsInNavigation();
    // Puts a new playlist's name in an edit box beside its navigation item, without leaving the current page.
    void renameInNavigation(int64_t playlist);
    std::vector<camel::server::PlaylistSummary> playlists_;
    std::optional<camel::server::PlaylistUndo> noticeUndo_;
    Microsoft::UI::Dispatching::DispatcherQueueTimer noticeTimer_{nullptr};
    bool navUpdating_ = false;
    Microsoft::UI::Xaml::Controls::MenuFlyout queueMenu_{nullptr};
    Windows::Foundation::IInspectable queueMenuItem_{nullptr};
    std::wstring shownNotices_;
    // Collapses the navigation pane to icons while the queue panel would leave too little content width.
    void fitNavigationPane();
    winrt::hstring shownScan_;
    uint64_t shownDevicesRevision_ = 0;

    // Automatic updates (docs/Plan.md §8.6): the offered release, its verified files once downloaded, and the download.
    winrt::fire_and_forget checkForUpdates(bool manual);
    void showUpdateOffer();
    winrt::fire_and_forget restartToUpdate(camel::server::update::Release release, camel::server::update::Prepared prepared);
    // What the updater left from the previous run: the changelog after an update, or the undone or cancelled update.
    winrt::fire_and_forget showUpdateResult();
    std::optional<camel::server::update::Release> release_;
    camel::server::update::Prepared updateFiles_;
    bool tempCleaned_ = false;
    bool updateResultOpen_ = false;
    camel::server::CancellationToken updateToken_;
    Microsoft::UI::Dispatching::DispatcherQueueTimer updateTimer_{nullptr};
    // The installation check: at each start (a full one for a version not verified yet) and from Settings › About.
    winrt::fire_and_forget checkInstallation(bool manual);
    // A settings file or library database that was damaged at startup and how it was replaced.
    void showDataRecovery();
    void showRepairOffer();
    void showRepairResult(wchar_t const* title, wchar_t const* text, Microsoft::UI::Xaml::Controls::InfoBarSeverity severity);
    std::optional<camel::server::update::InstallCheck> installCheck_; // the last check that found problems
    camel::server::CancellationToken repairToken_;
};

} // namespace winrt::CamelPlayer::implementation

namespace winrt::CamelPlayer::factory_implementation {

struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};

} // namespace winrt::CamelPlayer::factory_implementation
