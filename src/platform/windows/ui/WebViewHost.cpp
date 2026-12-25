#include "WebViewHost.hpp"
#include "../PathUtils.hpp"
#include "domain/logger.hpp"

#include <shellapi.h>
#include <wil/resource.h>

#include <algorithm>
#include <unordered_map>

namespace st::platform::windows::ui {

namespace {

constexpr UINT_PTR kFlushTimerId = 9101;
constexpr UINT_PTR kWarnTimerId = 9102;
constexpr UINT_PTR kKillTimerId = 9103;
constexpr UINT_PTR kDeferredStartTimerId = 9104;

std::unordered_map<HWND, WebViewHost*>& TimerRegistry() {
    static std::unordered_map<HWND, WebViewHost*> reg;
    return reg;
}

std::wstring ToLowerW(std::wstring_view s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
    return out;
}

}  // namespace

WebViewHost::~WebViewHost() {
    Shutdown();
    if (messageHwnd_) {
        TimerRegistry().erase(messageHwnd_);
    }
}

void WebViewHost::Initialize(HINSTANCE hInstance, HWND messageWindowHwnd,
                             std::optional<std::wstring> devUrl,
                             WebViewHostCallbacks callbacks) {
    hInstance_ = hInstance ? hInstance : ::GetModuleHandleW(nullptr);
    messageHwnd_ = messageWindowHwnd;
    devUrl_ = std::move(devUrl);
    callbacks_ = std::move(callbacks);
    if (messageHwnd_) {
        TimerRegistry()[messageHwnd_] = this;
    }
}

void WebViewHost::SetState(UiHostState next) {
    if (state_ == next) {
        return;
    }
    state_ = next;
    if (callbacks_.onStateChanged) {
        callbacks_.onStateChanged(next);
    }
}

void WebViewHost::ShowMainWindow(const MainWindowAppearance& appearance,
                                 const std::string& initialPage) {
    appearance_ = appearance;
    pendingPage_ = initialPage;

    if (state_ == UiHostState::Visible || state_ == UiHostState::LoadingWeb) {
        mainWindow_.ShowAndActivate();
        return;
    }

    if (state_ == UiHostState::Disposing) {
        reopenRequestedDuringDispose_ = true;
        return;
    }

    if (state_ == UiHostState::CreatingShell) {
        mainWindow_.ShowAndActivate();
        return;
    }

    // Absent -> CreatingShell
    SetState(UiHostState::CreatingShell);
    ++uiGeneration_;

    MainWindowCallbacks winCb;
    winCb.onBoundsChanged = [this](RECT bounds) {
        if (controller_) {
            controller_->put_Bounds(bounds);
        }
    };
    winCb.onMinimizeRequested = [this]() { HideToTray(); };
    winCb.onCloseRequested = [this]() {
        const bool shouldExit = callbacks_.shouldExitOnClose && callbacks_.shouldExitOnClose();
        BeginDisposeWebView(shouldExit);
    };
    winCb.onInstallWebView2Clicked = []() {
        ::ShellExecuteW(nullptr, L"open", kWebView2DownloadUrl, nullptr, nullptr, SW_SHOWNORMAL);
    };
    winCb.onRetryUiClicked = [this]() {
        mainWindow_.ClearFallbackError();
        consecutiveBrowserFailures_ = 0;
        StartWebViewCreation();
    };
    winCb.onDestroyed = [this]() {
        if (state_ == UiHostState::CreatingShell) {
            SetState(UiHostState::Absent);
        }
    };

    if (!mainWindow_.Create(hInstance_, appearance_, std::move(winCb))) {
        SetState(UiHostState::Absent);
        return;
    }

    mainWindow_.ShowAndActivate();
    // Defer WebView2 creation by 1ms so MainWindow's Mica + DComp shell presents first (§9.3).
    if (messageHwnd_) {
        ::SetTimer(messageHwnd_, kDeferredStartTimerId, 1, &WebViewHost::DeferredStartTimerProc);
    } else {
        StartWebViewCreation();
    }
}

void WebViewHost::StartWebViewCreation() {
    if (!mainWindow_.hwnd()) {
        SetState(UiHostState::Absent);
        return;
    }

    // Probe Evergreen WebView2 runtime before creating environment (§9.9).
    wil::unique_cotaskmem_string versionStr;
    const HRESULT probeHr = ::GetAvailableCoreWebView2BrowserVersionString(nullptr, &versionStr);
    if (FAILED(probeHr) || !versionStr || *versionStr.get() == L'\0') {
        st::domain::log_error("webview", "runtime_missing",
                              "GetAvailableCoreWebView2BrowserVersionString failed",
                              "webview2_runtime_missing");
        if (callbacks_.onDiagnosticEvent) {
            callbacks_.onDiagnosticEvent("webview2_runtime_missing",
                                         "GetAvailableCoreWebView2BrowserVersionString failed");
        }
        mainWindow_.ShowFallbackError(
            L"缺少 WebView2 运行时，暂无法打开主窗口",
            L"托盘、全局热键、取词、截图与本机 API 仍可正常使用。\n请安装 Microsoft Edge WebView2 运行时后重试。",
            true, true);
        return;
    }

    // Apply owner-only DACL on WebView2 userDataDir (§11.2)
    const auto userDataDir = GetAppLocalDataDirectory() / L"WebView2";
    std::error_code ec;
    std::filesystem::create_directories(userDataDir, ec);

    const std::uint64_t gen = uiGeneration_;
    const HRESULT hr = ::CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userDataDir.c_str(), nullptr,
        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, gen](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (gen != uiGeneration_ || state_ == UiHostState::Disposing ||
                    state_ == UiHostState::Absent) {
                    return S_OK;
                }
                OnEnvironmentCreated(result, env);
                return S_OK;
            })
            .Get());

    if (FAILED(hr)) {
        st::domain::log_error("webview", "env_create_failed",
                              "CreateCoreWebView2EnvironmentWithOptions failed", "ui_start_failed");
        if (callbacks_.onDiagnosticEvent) {
            callbacks_.onDiagnosticEvent("ui_start_failed",
                                         "CreateCoreWebView2EnvironmentWithOptions failed");
        }
        mainWindow_.ShowFallbackError(
            L"翻译窗口未能启动",
            L"后台、取词与截图仍在运行。您可以重试或从托盘继续使用其他功能。",
            false, true);
    }
}

void WebViewHost::OnEnvironmentCreated(HRESULT result, ICoreWebView2Environment* env) {
    if (FAILED(result) || !env || !mainWindow_.hwnd()) {
        st::domain::log_error("webview", "env_callback_failed",
                              "WebView2 environment creation failed", "ui_start_failed");
        if (callbacks_.onDiagnosticEvent) {
            callbacks_.onDiagnosticEvent("ui_start_failed", "WebView2 environment creation failed");
        }
        mainWindow_.ShowFallbackError(
            L"翻译窗口未能启动",
            L"后台、取词与截图仍在运行。您可以重试或从托盘继续使用其他功能。",
            false, true);
        return;
    }

    env_ = env;
    const std::uint64_t gen = uiGeneration_;
    env_->CreateCoreWebView2Controller(
        mainWindow_.hwnd(),
        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this, gen](HRESULT hr, ICoreWebView2Controller* controller) -> HRESULT {
                if (gen != uiGeneration_ || state_ == UiHostState::Disposing ||
                    state_ == UiHostState::Absent) {
                    if (controller) {
                        controller->Close();
                    }
                    return S_OK;
                }
                OnControllerCreated(hr, controller);
                return S_OK;
            })
            .Get());
}

void WebViewHost::OnControllerCreated(HRESULT result, ICoreWebView2Controller* controller) {
    if (FAILED(result) || !controller || !mainWindow_.hwnd()) {
        st::domain::log_error("webview", "controller_create_failed",
                              "WebView2 controller creation failed", "ui_start_failed");
        if (callbacks_.onDiagnosticEvent) {
            callbacks_.onDiagnosticEvent("ui_start_failed", "WebView2 controller creation failed");
        }
        mainWindow_.ShowFallbackError(
            L"翻译窗口未能启动",
            L"后台、取词与截图仍在运行。您可以重试或从托盘继续使用其他功能。",
            false, true);
        return;
    }

    controller_ = controller;
    controller_->get_CoreWebView2(&webview_);
    if (!webview_) {
        controller_->Close();
        controller_.reset();
        return;
    }

    // Transparent background so Mica shows through (§9.3).
    wil::com_ptr<ICoreWebView2Controller2> controller2;
    if (SUCCEEDED(controller_->QueryInterface(IID_PPV_ARGS(&controller2)))) {
        COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
        controller2->put_DefaultBackgroundColor(transparent);
    }

    controller_->put_Bounds(mainWindow_.GetWebViewBoundsPx());
    controller_->put_IsVisible(TRUE);

    webview_->get_BrowserProcessId(&activeBrowserPid_);

    // Register BrowserProcessExited on environment (§9.9).
    wil::com_ptr<ICoreWebView2Environment5> env5;
    if (env_ && SUCCEEDED(env_->QueryInterface(IID_PPV_ARGS(&env5)))) {
        const std::uint64_t gen = uiGeneration_;
        if (SUCCEEDED(env5->add_BrowserProcessExited(
                Microsoft::WRL::Callback<ICoreWebView2BrowserProcessExitedEventHandler>(
                    [this, gen](ICoreWebView2Environment*,
                                ICoreWebView2BrowserProcessExitedEventArgs* args) -> HRESULT {
                        UINT32 pid = 0;
                        if (args) {
                            args->get_BrowserProcessId(&pid);
                        }
                        if (state_ == UiHostState::Disposing || gen == uiGeneration_) {
                            OnBrowserProcessExited(pid);
                        }
                        return S_OK;
                    })
                    .Get(),
                &browserExitedToken_))) {
            hasBrowserExitedToken_ = true;
        }
    }

    ConfigureWebViewSecurity();
    RegisterWebViewEvents();

    SetState(UiHostState::LoadingWeb);

    // Map virtual host to ui/web directory with DENY_CORS (§11.2).
    const auto webDir = ResolveWebContentDirectory();
    wil::com_ptr<ICoreWebView2_3> webview3;
    if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview3)))) {
        if (!webDir.empty()) {
            webview3->SetVirtualHostNameToFolderMapping(
                kVirtualHostName, webDir.c_str(),
                COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
        }
    }

#ifdef _DEBUG
    if (devUrl_.has_value()) {
        webview_->Navigate(devUrl_->c_str());
        return;
    }
#endif
    std::error_code assetEc;
    if (webDir.empty() || !std::filesystem::exists(webDir / L"index.html", assetEc)) {
        st::domain::log_error("webview", "assets_missing",
                              "WebView2 UI assets missing: ui/web/index.html",
                              "webview2_assets_missing");
        if (callbacks_.onDiagnosticEvent) {
            callbacks_.onDiagnosticEvent("webview2_assets_missing", "ui/web/index.html missing");
        }
        mainWindow_.ShowFallbackError(
            L"界面资源缺失",
            L"未找到主界面文件 ui/web/index.html。后台取词、截图翻译和托盘菜单仍可正常使用。",
            false, true);
        return;
    }
    webview_->Navigate(kVirtualEntryUrl);
}

std::filesystem::path WebViewHost::ResolveWebContentDirectory() const {
    std::error_code ec;

    // 1. Explicit environment variable override.
    wchar_t envBuf[MAX_PATH * 4]{};
    const DWORD envLen = ::GetEnvironmentVariableW(
        L"ST_WEB_CONTENT_DIR", envBuf, static_cast<DWORD>(std::size(envBuf)));
    if (envLen > 0 && envLen < std::size(envBuf)) {
        const std::filesystem::path envDir(envBuf);
        if (std::filesystem::exists(envDir / L"index.html", ec)) {
            return envDir;
        }
    }

    // 2. Bundled portable web UI next to executable.
    const auto exeDir = GetExecutableDirectory();
    const auto installed = exeDir / L"ui" / L"web";
    if (std::filesystem::exists(installed / L"index.html", ec)) {
        return installed;
    }

#if defined(_DEBUG) || (defined(ST_DEV_FALLBACK_PATHS) && ST_DEV_FALLBACK_PATHS)
    // 3. Development-only fallback when running directly from out/build/<preset>/.
    auto cur = exeDir;
    for (int i = 0; i < 6 && !cur.empty(); ++i) {
        const auto candidate = cur / L"ui" / L"web" / L"dist";
        if (std::filesystem::exists(candidate / L"index.html", ec)) {
            return candidate;
        }
        cur = cur.parent_path();
    }
#endif
    return installed;
}

void WebViewHost::ConfigureWebViewSecurity() {
    if (!webview_) {
        return;
    }
    wil::com_ptr<ICoreWebView2Settings> settings;
    if (FAILED(webview_->get_Settings(&settings)) || !settings) {
        return;
    }

    settings->put_IsScriptEnabled(TRUE);
    settings->put_IsWebMessageEnabled(TRUE);

#ifndef _DEBUG
    settings->put_AreDevToolsEnabled(FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_AreHostObjectsAllowed(FALSE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);

    wil::com_ptr<ICoreWebView2Settings3> settings3;
    if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(&settings3)))) {
        settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    }

    wil::com_ptr<ICoreWebView2Settings4> settings4;
    if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(&settings4)))) {
        settings4->put_IsPasswordAutosaveEnabled(FALSE);
        settings4->put_IsGeneralAutofillEnabled(FALSE);
    }

    wil::com_ptr<ICoreWebView2Settings5> settings5;
    if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(&settings5)))) {
        settings5->put_IsPinchZoomEnabled(FALSE);
    }

    wil::com_ptr<ICoreWebView2Settings6> settings6;
    if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(&settings6)))) {
        settings6->put_IsSwipeNavigationEnabled(FALSE);
    }

    wil::com_ptr<ICoreWebView2Settings8> settings8;
    if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(&settings8)))) {
        settings8->put_IsReputationCheckingRequired(FALSE);
    }
#endif
}

bool WebViewHost::IsAllowedSource(const wchar_t* sourceUrl) const {
    if (!sourceUrl) {
        return false;
    }
    const std::wstring lower = ToLowerW(sourceUrl);
    if (lower.rfind(kVirtualOrigin, 0) == 0) {
        return true;
    }
#ifdef _DEBUG
    if (devUrl_.has_value()) {
        const std::wstring devLower = ToLowerW(*devUrl_);
        if (lower.rfind(devLower, 0) == 0) {
            return true;
        }
    }
#endif
    return false;
}

void WebViewHost::RegisterWebViewEvents() {
    if (!webview_) {
        return;
    }
    const std::uint64_t gen = uiGeneration_;

    webview_->add_NavigationStarting(
        Microsoft::WRL::Callback<ICoreWebView2NavigationStartingEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                wil::unique_cotaskmem_string uri;
                if (args && SUCCEEDED(args->get_Uri(&uri)) && uri) {
                    if (!IsAllowedSource(uri.get())) {
                        args->put_Cancel(TRUE);
                    }
                }
                return S_OK;
            })
            .Get(),
        &navStartingToken_);

    webview_->add_NavigationCompleted(
        Microsoft::WRL::Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                BOOL isSuccess = FALSE;
                COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
                if (args) {
                    args->get_IsSuccess(&isSuccess);
                    args->get_WebErrorStatus(&status);
                }
                if (!isSuccess && status != COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) {
                    st::domain::log_error(
                        "webview", "navigation_failed",
                        "WebView2 NavigationCompleted failed status=" +
                            std::to_string(static_cast<int>(status)),
                        "webview2_navigation_failed");
                    if (callbacks_.onDiagnosticEvent) {
                        callbacks_.onDiagnosticEvent("webview2_navigation_failed",
                                                     std::to_string(static_cast<int>(status)));
                    }
                    mainWindow_.ShowFallbackError(
                        L"界面加载失败",
                        L"无法加载主界面页面。后台取词、截图翻译和托盘菜单仍在运行，可点击重试恢复。",
                        false, true);
                }
                return S_OK;
            })
            .Get(),
        &navCompletedToken_);

    webview_->add_NewWindowRequested(
        Microsoft::WRL::Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                if (args) {
                    args->put_Handled(TRUE);
                }
                return S_OK;
            })
            .Get(),
        &newWindowToken_);

    webview_->add_PermissionRequested(
        Microsoft::WRL::Callback<ICoreWebView2PermissionRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                if (args) {
                    args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
                }
                return S_OK;
            })
            .Get(),
        &permissionToken_);

    wil::com_ptr<ICoreWebView2_4> webview4;
    if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview4)))) {
        webview4->add_DownloadStarting(
            Microsoft::WRL::Callback<ICoreWebView2DownloadStartingEventHandler>(
                [](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
                    if (args) {
                        args->put_Cancel(TRUE);
                    }
                    return S_OK;
                })
                .Get(),
            &downloadToken_);
    }

    webview_->add_WebMessageReceived(
        Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this, gen](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                if (gen != uiGeneration_ || !args) {
                    return S_OK;
                }
                wil::unique_cotaskmem_string source;
                if (FAILED(args->get_Source(&source)) || !IsAllowedSource(source.get())) {
                    return S_OK;
                }
                wil::unique_cotaskmem_string jsonWide;
                if (SUCCEEDED(args->get_WebMessageAsJson(&jsonWide)) && jsonWide) {
                    if (callbacks_.onWebMessage) {
                        callbacks_.onWebMessage(gen, WideToUtf8(jsonWide.get()));
                    }
                }
                return S_OK;
            })
            .Get(),
        &webMessageToken_);

    webview_->add_ProcessFailed(
        Microsoft::WRL::Callback<ICoreWebView2ProcessFailedEventHandler>(
            [this, gen](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                if (gen != uiGeneration_ || !args) {
                    return S_OK;
                }
                COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                args->get_ProcessFailedKind(&kind);
                HandleProcessFailed(kind);
                return S_OK;
            })
            .Get(),
        &processFailedToken_);
    hasWebViewEvents_ = true;
}

void WebViewHost::HandleProcessFailed(COREWEBVIEW2_PROCESS_FAILED_KIND kind) {
    st::domain::log_error("webview", "process_failed",
                          "WebView2 ProcessFailed kind=" + std::to_string(static_cast<int>(kind)),
                          "webview2_process_failed");
    if (callbacks_.onDiagnosticEvent) {
        callbacks_.onDiagnosticEvent("webview2_process_failed",
                                     std::to_string(static_cast<int>(kind)));
    }

    if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
        ++consecutiveBrowserFailures_;
        controller_.reset();
        webview_.reset();
        env_.reset();
        activeBrowserPid_ = 0;

        if (consecutiveBrowserFailures_ <= 1) {
            StartWebViewCreation();
        } else {
            mainWindow_.ShowFallbackError(
                L"翻译窗口未能启动",
                L"后台、取词与截图仍在运行。您可以重试或从托盘继续使用。",
                false, true);
        }
        return;
    }

    // Renderer crash: bounded reload, then native fallback (§9.9, B08).
    ++consecutiveBrowserFailures_;
    if (webview_ && consecutiveBrowserFailures_ <= 2) {
        webview_->Reload();
    } else {
        mainWindow_.ShowFallbackError(
            L"界面渲染进程异常",
            L"翻译窗口多次崩溃已停止自动重载。后台取词、截图与托盘功能仍在运行。",
            false, true);
    }
}

void WebViewHost::NotifyUiReady(std::uint64_t uiGeneration) {
    if (uiGeneration != uiGeneration_) {
        return;
    }
    consecutiveBrowserFailures_ = 0;
    mainWindow_.BeginSkeletonFadeOut();
    SetState(UiHostState::Visible);
}

bool WebViewHost::PostWebMessageJson(const std::string& jsonUtf8) {
    if (!webview_ || (state_ != UiHostState::LoadingWeb && state_ != UiHostState::Visible)) {
        return false;
    }
    const std::wstring wide = Utf8ToWide(jsonUtf8);
    return SUCCEEDED(webview_->PostWebMessageAsJson(wide.c_str()));
}

void WebViewHost::UpdateAppearance(const MainWindowAppearance& appearance) {
    appearance_ = appearance;
    mainWindow_.SetAppearance(appearance);
}

void WebViewHost::HideToTray() {
    if (state_ == UiHostState::Absent || state_ == UiHostState::Disposing) {
        return;
    }
    if (!hasNotifiedFirstTrayMinimize_) {
        hasNotifiedFirstTrayMinimize_ = true;
        if (callbacks_.onFirstMinimizeToTray) {
            callbacks_.onFirstMinimizeToTray();
        }
    }
    BeginDisposeWebView(false);
}

void WebViewHost::RequestExit() {
    if (state_ == UiHostState::Absent) {
        if (callbacks_.onCloseToExitRequested) {
            callbacks_.onCloseToExitRequested();
        }
        return;
    }
    BeginDisposeWebView(true);
}

void WebViewHost::BeginDisposeWebView(bool exitAfterDispose) {
    if (state_ == UiHostState::Absent) {
        if (exitAfterDispose && callbacks_.onCloseToExitRequested) {
            callbacks_.onCloseToExitRequested();
        }
        return;
    }
    if (state_ == UiHostState::Disposing) {
        exitAfterDispose_ = exitAfterDispose_ || exitAfterDispose;
        return;
    }

    const bool canFlush =
        webview_ && (state_ == UiHostState::LoadingWeb || state_ == UiHostState::Visible);
    if (canFlush) {
        // Send ui.disposing BEFORE transitioning state_ to Disposing (§4.4, §9.9).
        const std::string flushMsg =
            "{\"protocolVersion\":1,\"uiGeneration\":" + std::to_string(uiGeneration_) +
            ",\"requestId\":\"host-dispose\",\"type\":\"ui.disposing\",\"payload\":{}}";
        PostWebMessageJson(flushMsg);
    }

    exitAfterDispose_ = exitAfterDispose;
    reopenRequestedDuringDispose_ = false;
    SetState(UiHostState::Disposing);
    disposeStartTime_ = std::chrono::steady_clock::now();

    if (canFlush && messageHwnd_) {
        ::SetTimer(messageHwnd_, kFlushTimerId, 250, &WebViewHost::FlushTimerProc);
        return;
    }

    FinalizeDisposeAfterFlush();
}

void WebViewHost::NotifySessionFlushed(std::uint64_t uiGeneration) {
    if (uiGeneration != uiGeneration_ || state_ != UiHostState::Disposing) {
        return;
    }
    if (messageHwnd_) {
        ::KillTimer(messageHwnd_, kFlushTimerId);
    }
    FinalizeDisposeAfterFlush();
}

void WebViewHost::OnFlushTimeout() {
    if (messageHwnd_) {
        ::KillTimer(messageHwnd_, kFlushTimerId);
    }
    if (state_ == UiHostState::Disposing) {
        FinalizeDisposeAfterFlush();
    }
}

void WebViewHost::FinalizeDisposeAfterFlush() {
    mainWindow_.Hide();

    if (webview_ && hasWebViewEvents_) {
        webview_->remove_NavigationStarting(navStartingToken_);
        webview_->remove_NavigationCompleted(navCompletedToken_);
        webview_->remove_NewWindowRequested(newWindowToken_);
        webview_->remove_PermissionRequested(permissionToken_);
        webview_->remove_WebMessageReceived(webMessageToken_);
        webview_->remove_ProcessFailed(processFailedToken_);
        wil::com_ptr<ICoreWebView2_4> webview4;
        if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&webview4)))) {
            webview4->remove_DownloadStarting(downloadToken_);
        }
        hasWebViewEvents_ = false;
    }

    webview_.reset();
    if (controller_) {
        controller_->Close();
        controller_.reset();
    }

    mainWindow_.Destroy();

    if (activeBrowserPid_ != 0 && env_) {
        // Wait for BrowserProcessExited (3s warn / 5s PID-scoped fallback).
        if (messageHwnd_) {
            ::SetTimer(messageHwnd_, kWarnTimerId, 3000, &WebViewHost::WarnTimerProc);
            ::SetTimer(messageHwnd_, kKillTimerId, 5000, &WebViewHost::KillTimerProc);
        }
        return;
    }

    OnBrowserProcessExited(0);
}

void WebViewHost::OnBrowserProcessExited(UINT32 browserProcessId) {
    if (activeBrowserPid_ != 0 && browserProcessId != 0 &&
        browserProcessId != activeBrowserPid_) {
        return;
    }

    if (messageHwnd_) {
        ::KillTimer(messageHwnd_, kWarnTimerId);
        ::KillTimer(messageHwnd_, kKillTimerId);
    }

    if (hasBrowserExitedToken_ && env_) {
        wil::com_ptr<ICoreWebView2Environment5> env5;
        if (SUCCEEDED(env_->QueryInterface(IID_PPV_ARGS(&env5)))) {
            env5->remove_BrowserProcessExited(browserExitedToken_);
        }
        hasBrowserExitedToken_ = false;
    }
    env_.reset();
    activeBrowserPid_ = 0;

    if (callbacks_.onDiagnosticEvent && disposeStartTime_.time_since_epoch().count() != 0) {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - disposeStartTime_)
                                   .count();
        callbacks_.onDiagnosticEvent("webview2_browser_exited_ms", std::to_string(elapsedMs));
    }

    SetState(UiHostState::Absent);

    if (exitAfterDispose_) {
        exitAfterDispose_ = false;
        if (callbacks_.onCloseToExitRequested) {
            callbacks_.onCloseToExitRequested();
        }
        return;
    }

    if (reopenRequestedDuringDispose_) {
        reopenRequestedDuringDispose_ = false;
        ShowMainWindow(appearance_, pendingPage_);
    }
}

void WebViewHost::OnExitWarnTimeout() {
    if (messageHwnd_) {
        ::KillTimer(messageHwnd_, kWarnTimerId);
    }
    if (state_ == UiHostState::Disposing && callbacks_.onDiagnosticEvent) {
        st::domain::log_warn("webview", "exit_slow",
                             "BrowserProcessExited not received within 3000ms");
        callbacks_.onDiagnosticEvent("webview2_exit_slow",
                                     "BrowserProcessExited not received within 3000ms");
    }
}

void WebViewHost::OnExitKillTimeout() {
    if (messageHwnd_) {
        ::KillTimer(messageHwnd_, kKillTimerId);
    }
    if (state_ != UiHostState::Disposing) {
        return;
    }

    if (activeBrowserPid_ != 0) {
        st::domain::log_audit("webview", "exit_timeout_kill",
                              "Terminating owned WebView2 browser PID " +
                                  std::to_string(activeBrowserPid_) + " after 5000ms");
        if (callbacks_.onDiagnosticEvent) {
            callbacks_.onDiagnosticEvent(
                "webview2_exit_timeout_kill",
                "Terminating owned browser PID " + std::to_string(activeBrowserPid_) + " after 5000ms");
        }
        // Strictly PID-scoped termination, never by msedgewebview2.exe process name (§9.9).
        wil::unique_handle proc(::OpenProcess(PROCESS_TERMINATE, FALSE, activeBrowserPid_));
        if (proc) {
            ::TerminateProcess(proc.get(), 1);
        }
    }
    OnBrowserProcessExited(activeBrowserPid_);
}

void WebViewHost::Shutdown() {
    if (messageHwnd_) {
        ::KillTimer(messageHwnd_, kFlushTimerId);
        ::KillTimer(messageHwnd_, kWarnTimerId);
        ::KillTimer(messageHwnd_, kKillTimerId);
        ::KillTimer(messageHwnd_, kDeferredStartTimerId);
    }
    if (controller_) {
        controller_->Close();
        controller_.reset();
    }
    webview_.reset();
    if (hasBrowserExitedToken_ && env_) {
        wil::com_ptr<ICoreWebView2Environment5> env5;
        if (SUCCEEDED(env_->QueryInterface(IID_PPV_ARGS(&env5)))) {
            env5->remove_BrowserProcessExited(browserExitedToken_);
        }
        hasBrowserExitedToken_ = false;
    }
    env_.reset();
    activeBrowserPid_ = 0;
    mainWindow_.Destroy();
    SetState(UiHostState::Absent);
}

void CALLBACK WebViewHost::FlushTimerProc(HWND hwnd, UINT, UINT_PTR, DWORD) {
    if (auto it = TimerRegistry().find(hwnd); it != TimerRegistry().end()) {
        it->second->OnFlushTimeout();
    }
}

void CALLBACK WebViewHost::WarnTimerProc(HWND hwnd, UINT, UINT_PTR, DWORD) {
    if (auto it = TimerRegistry().find(hwnd); it != TimerRegistry().end()) {
        it->second->OnExitWarnTimeout();
    }
}

void CALLBACK WebViewHost::KillTimerProc(HWND hwnd, UINT, UINT_PTR, DWORD) {
    if (auto it = TimerRegistry().find(hwnd); it != TimerRegistry().end()) {
        it->second->OnExitKillTimeout();
    }
}

void CALLBACK WebViewHost::DeferredStartTimerProc(HWND hwnd, UINT, UINT_PTR, DWORD) {
    ::KillTimer(hwnd, kDeferredStartTimerId);
    if (auto it = TimerRegistry().find(hwnd); it != TimerRegistry().end()) {
        auto* self = it->second;
        if (self->state_ == UiHostState::CreatingShell) {
            self->StartWebViewCreation();
        }
    }
}

}  // namespace st::platform::windows::ui
