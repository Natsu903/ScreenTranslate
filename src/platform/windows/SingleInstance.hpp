#pragma once

#include <wil/resource.h>

#include <optional>
#include <string>
#include <vector>

namespace st::platform::windows {

struct LaunchOptions {
    bool background = false;
    bool autostart = false;
#ifdef _DEBUG
    std::optional<std::wstring> uiDevUrl;
#endif
};

/// Parses command-line arguments from GetCommandLineW / CommandLineToArgvW.
LaunchOptions ParseLaunchOptions(const wchar_t* commandLine = nullptr);

/// Enforces single-instance per user desktop session via a Local\ named mutex
/// and forwards show-main-window intent to an existing instance when needed.
class SingleInstanceGuard {
public:
    static constexpr const wchar_t* kMutexName = L"Local\\ScreenTranslate_SingleInstance_v1";
    static constexpr const wchar_t* kMessageWindowClass = L"ScreenTranslate_MessageWindow_v1";
    static constexpr const wchar_t* kShowIntentMessageName = L"ScreenTranslate_ShowIntent_v1";

    SingleInstanceGuard() = default;
    ~SingleInstanceGuard() = default;

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    /// Attempts to acquire the per-session single-instance mutex.
    /// Returns true if this process is the primary instance.
    bool TryAcquire();

    /// Returns the registered window message ID for forwarding show intent.
    static unsigned int GetShowIntentMessageId();

    /// If another instance is already running and this launch is NOT a silent
    /// background/autostart launch, forwards the show intent to the existing
    /// instance's message window. Returns true if a message was posted.
    static bool ForwardShowIntentToExisting();

private:
    wil::unique_mutex mutex_;
};

}  // namespace st::platform::windows
