// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Notification-area icon (docs/Plan.md §8.4). A hidden top-level window receives its clicks, Explorer's restart
// message and the request a second launch sends; a popup menu needs such a window to become foreground and close.
#pragma once

#include <functional>
#include <optional>
#include <string>

namespace ui {

class TrayIcon {
public:
    static constexpr wchar_t kWindowClass[] = L"CamelPlayer.TrayWindow";
    // Posted by a second launch: show the window of the running instance.
    static constexpr UINT kShowMessage = WM_APP + 2;

    struct Handlers {
        std::function<void()> open, exit;
        std::function<bool()> dark; // whether the menu is drawn dark, as the window is
        // Play or pause the selected zone, whether it plays now, Pause all and whether any zone plays (docs/Plan.md §5.12).
        std::function<void()> playPause, pauseAll;
        std::function<bool()> playing, anyPlaying;
        // The zone's sleep timer: minutes, 0 after the track, -1 after the album, -2 cancelling it; and whether one is
        // set, nothing when the Server has none.
        std::function<void(int)> sleep;
        std::function<std::optional<bool>()> sleeping;
    };
    struct Texts {
        std::wstring open, exit, play, pause, pauseAll;
        std::wstring sleep, afterTrack, afterAlbum, minutes, cancelSleep; // minutes: "{0} minutes"
    };
    TrayIcon(Handlers handlers, Texts texts);
    ~TrayIcon();
    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    // A notification from the icon, shown once by Windows.
    void notify(const std::wstring& title, const std::wstring& text);

private:
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    void add();
    void showMenu();

    Handlers handlers_;
    Texts texts_;
    HWND window_ = nullptr;
    HICON icon_ = nullptr;
    UINT taskbarCreated_ = 0;
};

} // namespace ui
