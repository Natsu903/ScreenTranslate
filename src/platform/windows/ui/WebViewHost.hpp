#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <unknwn.h>
#include <wrl.h>

#include <WebView2.h>
#include <wil/com.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "MainWindow.hpp"

namespace st::platform::windows::ui {

enum class UiHostState {
    Absent,
    CreatingShell,
    LoadingWeb,
    Visible,
    Disposing,
};

struct WebViewHostCallbacks {
    std::function<void(std::uint64_t uiGeneration, const std::string& jsonUtf8)> onWebMessage;
    std::function<void()> onCloseToExitRequested;
    std::function<void()> onFirstMinimizeToTray;
    std::function<void(const std::string& code, const std::string& detail)> onDiagnosticEvent;
    std::function<void(UiHostState newState)> onStateChanged;
    std::function<bool()> shouldExitOnClose;  // returns true if closeAction == "exit"
};

/// Sole lifecycle manager for MainWindow + Evergreen WebView2:
/// - State machine: Absent -> CreatingShell -> LoadingWeb -> Visible -> Disposing -> Absent
/// - Runtime probe via GetAvailableCoreWebView2BrowserVersionString
/// - Virtual host https://ui.screentranslate.example/ -> ui/web with DENY_CORS
/// - Security hardening (§11.2)
/// - session.flush (250ms budget) + BrowserProcessExited (3s warn / 5s PID-scoped fallback)
class WebViewHost {
public:
    static constexpr const wchar_t* kVirtualHostName = L"ui.screentranslate.example";
    static constexpr const wchar_t* kVirtualOrigin = L"https://ui.screentranslate.example/";
    static constexpr const wchar_t* kVirtualEntryUrl = L"https://ui.screentranslate.example/index.html";
    static constexpr const wchar_t* kWebView2DownloadUrl =
        L"https://developer.microsoft.com/en-us/microsoft-edge/webview2/";

    WebViewHost() = default;
    ~WebViewHost();

    WebViewHost(const WebViewHost&) = delete;
    WebViewHost& operator=(const WebViewHost&) = delete;

    void Initialize(HINSTANCE hInstance, HWND messageWindowHwnd,
                    std::optional<std::wstring> devUrl, WebViewHostCallbacks callbacks);

    /// Opens or activates the main window, creating the shell & WebView2 if Absent.
    void ShowMainWindow(const MainWindowAppearance& appearance,
                        const std::string& initialPage = "translator");

    /// Requests hiding to tray (releases WebView2 + MainWindow).
    void HideToTray();

    /// Requests graceful exit (disposes WebView2 and waits for BrowserProcessExited
    /// before invoking onCloseToExitRequested).
    void RequestExit();

    /// Synchronous/bounded shutdown for OS end-session.
    void Shutdown();

    /// Called by UiBridge when frontend sends `ui.ready`.
    void NotifyUiReady(std::uint64_t uiGeneration);

    /// Called by UiBridge when frontend replies to `session.flush`.
    void NotifySessionFlushed(std::uint64_t uiGeneration);

    /// Sends a JSON message to the active WebView2 (no-op if not LoadingWeb/Visible).
    bool PostWebMessageJson(const std::string& jsonUtf8);

    void UpdateAppearance(const MainWindowAppearance& appearance);

    UiHostState state() const noexcept { return state_; }
    std::uint64_t uiGeneration() const noexcept { return uiGeneration_; }
    HWND mainHwnd() const noexcept { return mainWindow_.hwnd(); }
    bool isMicaActive() const noexcept { return mainWindow_.isMicaActive(); }

private:
    void SetState(UiHostState next);
    void StartWebViewCreation();
    void OnEnvironmentCreated(HRESULT result, ICoreWebView2Environment* env);
    void OnControllerCreated(HRESULT result, ICoreWebView2Controller* controller);
    void ConfigureWebViewSecurity();
    void RegisterWebViewEvents();
    std::filesystem::path ResolveWebContentDirectory() const;

    void BeginDisposeWebView(bool exitAfterDispose);
    void FinalizeDisposeAfterFlush();
    void OnBrowserProcessExited(UINT32 browserProcessId);
    void OnFlushTimeout();
    void OnExitWarnTimeout();
    void OnExitKillTimeout();

    static void CALLBACK FlushTimerProc(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);
    static void CALLBACK WarnTimerProc(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);
    static void CALLBACK KillTimerProc(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);
    static void CALLBACK DeferredStartTimerProc(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);

    bool IsAllowedSource(const wchar_t* sourceUrl) const;
    void HandleProcessFailed(COREWEBVIEW2_PROCESS_FAILED_KIND kind);

    HINSTANCE hInstance_ = nullptr;
    HWND messageHwnd_ = nullptr;
    std::optional<std::wstring> devUrl_;
    WebViewHostCallbacks callbacks_;

    UiHostState state_ = UiHostState::Absent;
    std::uint64_t uiGeneration_ = 0;
    std::string pendingPage_ = "translator";
    bool reopenRequestedDuringDispose_ = false;
    bool exitAfterDispose_ = false;
    bool hasNotifiedFirstTrayMinimize_ = false;
    int consecutiveBrowserFailures_ = 0;

    MainWindow mainWindow_;
    MainWindowAppearance appearance_;

    wil::com_ptr<ICoreWebView2Environment> env_;
    wil::com_ptr<ICoreWebView2Controller> controller_;
    wil::com_ptr<ICoreWebView2> webview_;

    UINT32 activeBrowserPid_ = 0;
    EventRegistrationToken browserExitedToken_{};
    bool hasBrowserExitedToken_ = false;
    EventRegistrationToken navStartingToken_{};
    EventRegistrationToken navCompletedToken_{};
    EventRegistrationToken newWindowToken_{};
    EventRegistrationToken permissionToken_{};
    EventRegistrationToken downloadToken_{};
    EventRegistrationToken webMessageToken_{};
    EventRegistrationToken processFailedToken_{};
    bool hasWebViewEvents_ = false;
    std::chrono::steady_clock::time_point disposeStartTime_{};
};

}  // namespace st::platform::windows::ui
