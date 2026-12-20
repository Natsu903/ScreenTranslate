#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace st::platform::windows {

enum class TrayCommandId : UINT {
    OpenMainWindow = 40001,
    CaptureScreenshot = 40002,
    ToggleDragTranslate = 40003,
    ToggleHoverTranslate = 40004,
    LoadModelNow = 40005,
    UnloadModel = 40006,
    ToggleKeepLoaded = 40007,
    TogglePauseAutoLoad = 40008,
    ToggleLocalApi = 40009,
    OpenModelSettings = 40010,
    ExitApp = 40011,
};

struct TrayMenuState {
    bool dragTranslateEnabled = false;
    bool hoverTranslateEnabled = false;
    std::wstring targetLanguageLabel = L"简体中文";
    std::wstring modelSummaryLabel = L"未选择模型 · 未加载";
    bool canLoadModel = false;
    bool canUnloadModel = false;
    bool unloadWhenDone = false;  // true when busy -> shows "完成后释放"
    bool keepLoaded = false;
    bool pauseAutoLoad = false;
    bool localApiEnabled = false;
    std::wstring hotkeyLabel = L"Ctrl+Alt+T";
};

/// Manages the Win32 Shell_NotifyIconW tray icon, TaskbarCreated recovery,
/// and the §9.7 native Win32 context menu.
class TrayIcon {
public:
    static constexpr UINT kTrayIconId = 1;

    TrayIcon() = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool Register(HWND ownerHwnd, UINT callbackMsg, HICON icon = nullptr);
    bool ReRegister();
    void Unregister();

    bool IsRegistered() const noexcept { return registered_; }

    void UpdateTooltip(const std::wstring& tooltip);
    void ShowInfoNotification(const std::wstring& title, const std::wstring& message);

    /// Handles tray callback messages from MessageWindow.
    /// Returns true if the user requested opening the main window (left click).
    bool HandleTrayMessage(WPARAM wParam, LPARAM lParam, const TrayMenuState& menuState,
                           bool& outOpenMainWindow);

    /// Shows the §9.7 Win32 context menu at the specified screen coordinates.
    void ShowContextMenu(POINT anchorPt, const TrayMenuState& state);

private:
    bool AddIconInternal();

    HWND ownerHwnd_ = nullptr;
    UINT callbackMsg_ = 0;
    HICON icon_ = nullptr;
    bool ownsIcon_ = false;
    bool registered_ = false;
    bool version4_ = false;
    bool menuOpen_ = false;
    ULONGLONG lastMenuClosedTick_ = 0;
    std::wstring tooltip_ = L"截屏翻译";
};

}  // namespace st::platform::windows
