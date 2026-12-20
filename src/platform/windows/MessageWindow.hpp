#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <unordered_map>

namespace st::platform::windows {

/// Invisible top-level message window that stays alive for the entire process
/// lifetime to receive tray icon callbacks, TaskbarCreated broadcasts,
/// WM_QUERYENDSESSION/WM_ENDSESSION, WM_SETTINGCHANGE, and single-instance show intents.
/// Note: Must be a real top-level window (NOT HWND_MESSAGE) to receive broadcasts.
class MessageWindow {
public:
    static constexpr UINT kTrayCallbackMsg = WM_APP + 1;
    static constexpr UINT kInvokeCallbackMsg = WM_APP + 2;
    static constexpr UINT_PTR kDelayedInvokeTimerBase = 9500;

    struct Callbacks {
        std::function<void(WPARAM wParam, LPARAM lParam)> onTrayMessage;
        std::function<void(UINT commandId)> onCommand;
        std::function<void()> onTaskbarCreated;
        std::function<void()> onShowIntent;
        std::function<void()> onEndSession;
        std::function<void(const wchar_t* area)> onSettingChange;
        std::function<void(int hotkeyId)> onHotkey;
        std::function<void(bool locked)> onSessionLockChanged;
        std::function<void(bool suspending)> onPowerStateChanged;
        std::function<void()> onAccentColorChanged;
    };

    MessageWindow() = default;
    ~MessageWindow();

    MessageWindow(const MessageWindow&) = delete;
    MessageWindow& operator=(const MessageWindow&) = delete;

    bool Create(HINSTANCE hInstance, Callbacks callbacks);
    void Destroy();

    HWND hwnd() const noexcept { return hwnd_; }

    /// Posts a callback to run on the message window's UI thread.
    bool PostInvoke(std::function<void()> fn) const;
    bool PostInvokeDelayed(UINT delayMs, std::function<void()> fn);

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    HINSTANCE hInstance_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    UINT showIntentMsg_ = 0;
    Callbacks callbacks_;
    UINT_PTR nextDelayedTimerId_{kDelayedInvokeTimerBase};
    std::unordered_map<UINT_PTR, std::function<void()>> delayedTasks_;
};

}  // namespace st::platform::windows
