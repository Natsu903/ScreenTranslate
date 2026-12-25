#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <shellapi.h>

#pragma comment(lib, "bcrypt.lib")

#include "resource.h"
#include "adapters/http/LocalApiServer.hpp"
#include "adapters/llama/LlamaServerBackend.hpp"
#include "adapters/logging/BufferedFileLogger.hpp"
#include "adapters/settings/dpapi_secret_store.hpp"
#include "adapters/settings/json_settings_store.hpp"
#include "adapters/ui_bridge/UiBridge.hpp"
#include "application/model_manager.hpp"
#include "application/ocr_manager.hpp"
#include "application/translation_coordinator.hpp"
#include "domain/clock.hpp"
#include "domain/diagnostics.hpp"
#include "domain/logger.hpp"
#include "domain/settings.hpp"
#include "platform/windows/CaptureService.hpp"
#include "platform/windows/HotkeyManager.hpp"
#include "platform/windows/MessageWindow.hpp"
#include "platform/windows/ModelCatalog.hpp"
#include "platform/windows/OcrClient.hpp"
#include "platform/windows/PathUtils.hpp"
#include "platform/windows/SelectionMonitor.hpp"
#include "platform/windows/SingleInstance.hpp"
#include "platform/windows/StartupRegistration.hpp"
#include "platform/windows/SystemVisualState.hpp"
#include "platform/windows/TrayIcon.hpp"
#include "platform/windows/UiaTextSource.hpp"
#include "platform/windows/ui/CaptureOverlay.hpp"
#include "platform/windows/ui/MainWindow.hpp"
#include "platform/windows/ui/SurfaceManager.hpp"
#include "platform/windows/ui/WebViewHost.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using namespace st::platform::windows;
using namespace st::platform::windows::ui;
using namespace st::adapters::http;
using namespace st::adapters::llama;
using namespace st::adapters::settings;
using namespace st::adapters::ui_bridge;

ui::MainWindowAppearance ToWindowAppearance(const st::domain::WindowSettings& ws) {
    ui::MainWindowAppearance app;
    switch (ws.theme) {
        case st::domain::ThemeMode::System: app.theme = ui::ThemeMode::System; break;
        case st::domain::ThemeMode::Light: app.theme = ui::ThemeMode::Light; break;
        case st::domain::ThemeMode::Dark: app.theme = ui::ThemeMode::Dark; break;
    }
    switch (ws.material) {
        case st::domain::MaterialMode::Auto: app.material = ui::MaterialMode::Auto; break;
        case st::domain::MaterialMode::Solid: app.material = ui::MaterialMode::Solid; break;
    }
    app.reduceMotion = ws.reduceMotion;
    return app;
}

std::string CurrentIsoUtc() {
    SYSTEMTIME st{};
    ::GetSystemTime(&st);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                  st.wYear, st.wMonth, st.wDay,
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

std::string ComputeSha256Prefix12(const std::filesystem::path& filePath) {
    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs.is_open()) {
        return "missing";
    }
    std::string data((std::istreambuf_iterator<char>(ifs)),
                     std::istreambuf_iterator<char>());
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return "unknown";
    }
    DWORD hashObjLen = 0, cbData = 0, hashLen = 0;
    ::BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjLen),
                        sizeof(hashObjLen), &cbData, 0);
    ::BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen),
                        sizeof(hashLen), &cbData, 0);
    std::vector<UCHAR> hashObj(hashObjLen);
    std::vector<UCHAR> hashVal(hashLen);
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string result = "unknown";
    if (BCRYPT_SUCCESS(::BCryptCreateHash(alg, &hash, hashObj.data(), hashObjLen, nullptr, 0, 0))) {
        if (BCRYPT_SUCCESS(::BCryptHashData(hash, reinterpret_cast<PUCHAR>(data.data()),
                                            static_cast<ULONG>(data.size()), 0)) &&
            BCRYPT_SUCCESS(::BCryptFinishHash(hash, hashVal.data(), hashLen, 0))) {
            static constexpr char kHex[] = "0123456789abcdef";
            result.clear();
            result.reserve(12);
            for (std::size_t i = 0; i < 6 && i < hashVal.size(); ++i) {
                result.push_back(kHex[(hashVal[i] >> 4) & 0x0F]);
                result.push_back(kHex[hashVal[i] & 0x0F]);
            }
        }
        ::BCryptDestroyHash(hash);
    }
    ::BCryptCloseAlgorithmProvider(alg, 0);
    return result;
}

std::string ComputeWebBuildId() {
    std::error_code ec;
    wchar_t envBuf[MAX_PATH * 4]{};
    const DWORD envLen = ::GetEnvironmentVariableW(
        L"ST_WEB_CONTENT_DIR", envBuf, static_cast<DWORD>(std::size(envBuf)));
    if (envLen > 0 && envLen < std::size(envBuf)) {
        const auto envManifest = std::filesystem::path(envBuf) / L".vite" / L"manifest.json";
        if (std::filesystem::exists(envManifest, ec)) {
            return ComputeSha256Prefix12(envManifest);
        }
    }
    const auto exeDir = GetExecutableDirectory();
    const auto installedManifest = exeDir / L"ui" / L"web" / L".vite" / L"manifest.json";
    if (std::filesystem::exists(installedManifest, ec)) {
        return ComputeSha256Prefix12(installedManifest);
    }
#if defined(_DEBUG) || (defined(ST_DEV_FALLBACK_PATHS) && ST_DEV_FALLBACK_PATHS)
    auto cur = exeDir;
    for (int i = 0; i < 6 && !cur.empty(); ++i) {
        const auto devManifest = cur / L"ui" / L"web" / L"dist" / L".vite" / L"manifest.json";
        if (std::filesystem::exists(devManifest, ec)) {
            return ComputeSha256Prefix12(devManifest);
        }
        cur = cur.parent_path();
    }
#endif
    return "missing";
}

st::domain::CapturedRegion SynthesizeOcrSelfTestImage() {
    constexpr int kWidth = 480;
    constexpr int kHeight = 80;
    st::domain::CapturedRegion region;
    region.width = kWidth;
    region.height = kHeight;
    region.strideBytes = kWidth * 4;
    region.bgra.assign(static_cast<std::size_t>(region.strideBytes) * kHeight, 0xFF);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kWidth;
    bmi.bmiHeader.biHeight = -kHeight;  // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = ::GetDC(nullptr);
    HDC memDc = ::CreateCompatibleDC(screenDc);
    HBITMAP bmp = ::CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits) {
        HGDIOBJ oldBmp = ::SelectObject(memDc, bmp);
        RECT rc{0, 0, kWidth, kHeight};
        HBRUSH whiteBrush = static_cast<HBRUSH>(::GetStockObject(WHITE_BRUSH));
        ::FillRect(memDc, &rc, whiteBrush);

        HFONT font = ::CreateFontW(
            -32, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ oldFont = font ? ::SelectObject(memDc, font) : nullptr;
        ::SetBkMode(memDc, TRANSPARENT);
        ::SetTextColor(memDc, RGB(0, 0, 0));
        ::DrawTextW(memDc, L"ScreenTranslate OCR OK", -1, &rc,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        ::GdiFlush();
        std::memcpy(region.bgra.data(), bits, region.bgra.size());

        if (oldFont) ::SelectObject(memDc, oldFont);
        if (font) ::DeleteObject(font);
        ::SelectObject(memDc, oldBmp);
    }
    if (bmp) ::DeleteObject(bmp);
    if (memDc) ::DeleteDC(memDc);
    if (screenDc) ::ReleaseDC(nullptr, screenDc);
    return region;
}

void TrimHostWorkingSet() noexcept {
    (void)::SetProcessWorkingSetSizeEx(
        ::GetCurrentProcess(),
        static_cast<SIZE_T>(-1),
        static_cast<SIZE_T>(-1),
        0);
}

std::string MapModelStateToUiString(st::domain::ModelState s, bool pauseAutoLoad) {
    if (pauseAutoLoad && s == st::domain::ModelState::Unloaded) {
        return "paused";
    }
    switch (s) {
        case st::domain::ModelState::Unloaded:
            return "unloaded";
        case st::domain::ModelState::Stopping:
            return "stopping";
        case st::domain::ModelState::Pending:
        case st::domain::ModelState::Loading:
            return "loading";
        case st::domain::ModelState::Ready:
            return "ready";
        case st::domain::ModelState::Busy:
        case st::domain::ModelState::Draining:
            return "translating";
        case st::domain::ModelState::Failed:
            return "error";
    }
    return "unloaded";
}

std::wstring MapModelStateToTrayLabel(st::domain::ModelState s, bool pauseAutoLoad) {
    if (pauseAutoLoad && s == st::domain::ModelState::Unloaded) {
        return L"已暂停";
    }
    switch (s) {
        case st::domain::ModelState::Unloaded: return L"未加载";
        case st::domain::ModelState::Pending: return L"准备加载";
        case st::domain::ModelState::Loading: return L"加载中";
        case st::domain::ModelState::Ready: return L"就绪";
        case st::domain::ModelState::Busy: return L"翻译中";
        case st::domain::ModelState::Draining: return L"等待释放";
        case st::domain::ModelState::Stopping: return L"正在释放";
        case st::domain::ModelState::Failed: return L"故障";
    }
    return L"未加载";
}

ModelUiView BuildModelUiViewFromScan(const ModelCatalogScanResult& scan,
                                      const st::domain::ModelSettings& modelSettings,
                                      const st::application::ModelManagerStatus& mgrStatus,
                                      bool cpuFallbackActive = false) {
    ModelUiView view;
    view.state = MapModelStateToUiString(mgrStatus.state, mgrStatus.pauseAutoLoad);
    view.idleRemainingSeconds = mgrStatus.idleRemainingSeconds;
    view.loadElapsedMs = mgrStatus.loadElapsedMs;
    view.keepLoaded = mgrStatus.holdLoaded;
    view.pauseAutoLoad = mgrStatus.pauseAutoLoad;
    view.unloadAfterCurrent = (mgrStatus.state == st::domain::ModelState::Draining);
    view.hasPreviousValidModel = mgrStatus.canRestorePreviousModel;
    view.queuedCount = mgrStatus.queuedCount;
    view.activeCount = mgrStatus.activeCount;
    view.hasPendingSwitch = mgrStatus.hasPendingSwitch;
    view.cpuFallbackActive = cpuFallbackActive;
    if (mgrStatus.pendingSwitchSnapshot.has_value()) {
        view.pendingSwitchFileName = mgrStatus.pendingSwitchSnapshot->fileName;
    }
    view.snapshotTimeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    view.resolvedDirectory = WideToUtf8(scan.resolvedDirectory.wstring());
    view.errorCode = scan.errorCode;
    view.errorMessage = scan.errorMessage;
    if (mgrStatus.lastError.is_error()) {
        view.errorCode = std::string(st::domain::to_string(mgrStatus.lastError.code));
        view.errorMessage = mgrStatus.lastError.safeMessage;
    }

    for (const auto& c : scan.candidates) {
        st::domain::ModelFileInfo info;
        info.fileName = WideToUtf8(c.fileName);
        info.sizeBytes = c.sizeBytes;
        info.readable = c.readable;
        info.headerValid = c.ggufHeaderValid;
        info.isVerifiedBaseline = c.compatibilityVerified;
        info.modelId = c.modelId;
        info.compatibilityLabel = c.compatibilityVerified ? "verified" : "unverified";
        info.verificationLevel = c.verificationLevel;
        view.catalog.push_back(std::move(info));
    }

    if (scan.selectedCandidate.has_value()) {
        view.activeModelId = scan.selectedCandidate->modelId;
        view.fileName = WideToUtf8(scan.selectedCandidate->fileName);
        if (!scan.resolvedDirectory.empty()) {
            view.resolvedPath =
                WideToUtf8((scan.resolvedDirectory / scan.selectedCandidate->fileName).wstring());
        }
    } else {
        view.fileName = modelSettings.fileName;
    }
    return view;
}

st::domain::ModelSnapshot BuildSnapshotFromCachedScan(
    const ModelCatalogScanResult& scan,
    const st::domain::ModelSettings& modelSettings,
    std::uint64_t configGen) {
    st::domain::ModelSnapshot snap;
    snap.locationMode = modelSettings.locationMode;
    snap.resolvedDirectory = WideToUtf8(scan.resolvedDirectory.wstring());
    snap.configGeneration = configGen;
    if (scan.selectedCandidate.has_value()) {
        snap.fileName = WideToUtf8(scan.selectedCandidate->fileName);
        snap.verified = scan.selectedCandidate->compatibilityVerified;
        snap.modelId = scan.selectedCandidate->modelId;
    } else {
        snap.fileName = modelSettings.fileName;
    }
    return snap;
}

ModelUiView BuildModelUiView(const ModelCatalog& catalog,
                             const st::domain::ModelSettings& modelSettings,
                             const st::application::ModelManagerStatus& mgrStatus,
                             bool cpuFallbackActive = false) {
    const auto mode = (modelSettings.locationMode == st::domain::LocationMode::CustomDirectory)
                          ? ModelLocationMode::CustomDirectory
                          : ModelLocationMode::ApplicationDirectory;
    const auto scan = catalog.Scan(mode, Utf8ToWide(modelSettings.customDirectory),
                                   Utf8ToWide(modelSettings.fileName));
    return BuildModelUiViewFromScan(scan, modelSettings, mgrStatus, cpuFallbackActive);
}

st::domain::ModelSnapshot BuildSnapshotFromScan(const ModelCatalog& catalog,
                                                const st::domain::ModelSettings& modelSettings,
                                                std::uint64_t configGen) {
    const auto mode = (modelSettings.locationMode == st::domain::LocationMode::CustomDirectory)
                          ? ModelLocationMode::CustomDirectory
                          : ModelLocationMode::ApplicationDirectory;
    const auto scan = catalog.Scan(mode, Utf8ToWide(modelSettings.customDirectory),
                                   Utf8ToWide(modelSettings.fileName));
    return BuildSnapshotFromCachedScan(scan, modelSettings, configGen);
}

std::wstring FormatHotkeyLabel(const std::vector<std::string>& modifiers,
                               const std::string& virtualKey) {
    std::wstring label;
    auto appendPart = [&label](std::wstring_view part) {
        if (part.empty()) {
            return;
        }
        if (!label.empty()) {
            label.push_back(L'+');
        }
        label.append(part);
    };
    for (const auto& mod : modifiers) {
        std::string lower = mod;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == "control" || lower == "ctrl") {
            appendPart(L"Ctrl");
        } else if (lower == "alt") {
            appendPart(L"Alt");
        } else if (lower == "shift") {
            appendPart(L"Shift");
        } else if (lower == "win" || lower == "windows" || lower == "super") {
            appendPart(L"Win");
        }
    }
    if (!virtualKey.empty()) {
        std::wstring vk = Utf8ToWide(virtualKey);
        for (auto& ch : vk) {
            ch = static_cast<wchar_t>(::towupper(ch));
        }
        appendPart(vk);
    }
    return label;
}

std::wstring ResolveTrayHotkeyLabel(const st::domain::Settings& settings,
                                    const HotkeyManager& hk) {
    if (hk.is_registered()) {
        return hk.FormatActiveHotkey();
    }
    if (settings.screenshot.hotkeyVirtualKey.empty() ||
        settings.screenshot.hotkeyModifiers.empty()) {
        return {};
    }
    const std::wstring desired =
        FormatHotkeyLabel(settings.screenshot.hotkeyModifiers, settings.screenshot.hotkeyVirtualKey);
    return desired.empty() ? std::wstring{} : (desired + L" (冲突)");
}

void SyncTrayTooltip(TrayIcon& tray, const st::domain::Settings& settings,
                     const HotkeyManager& hk) {
    const std::wstring label = ResolveTrayHotkeyLabel(settings, hk);
    if (label.empty()) {
        tray.UpdateTooltip(L"截屏翻译");
    } else {
        tray.UpdateTooltip(L"截屏翻译 (" + label + L")");
    }
}

bool ResolveEffectiveDarkMode(st::domain::ThemeMode mode) {
    if (mode == st::domain::ThemeMode::Dark) {
        return true;
    }
    if (mode == st::domain::ThemeMode::Light) {
        return false;
    }
    return MainWindow::IsSystemDarkMode();
}

TrayMenuState BuildTrayMenuState(const st::domain::Settings& settings,
                                 const ModelUiView& modelView,
                                 const st::application::ModelManagerStatus& mgrStatus,
                                 const HotkeyManager& hk) {
    TrayMenuState state;
    state.dragTranslateEnabled = settings.selection.dragToTranslate;
    state.hoverTranslateEnabled = settings.selection.hoverToTranslate;
    state.targetLanguageLabel = Utf8ToWide(settings.selection.targetLanguage);
    state.hotkeyLabel = ResolveTrayHotkeyLabel(settings, hk);
    state.localApiEnabled = settings.localApi.enabled;

    const std::wstring modelName =
        modelView.fileName.empty() ? L"未选择模型" : Utf8ToWide(modelView.fileName);
    state.modelSummaryLabel =
        modelName + L" · " + MapModelStateToTrayLabel(mgrStatus.state, mgrStatus.pauseAutoLoad);

    state.canLoadModel =
        !modelView.fileName.empty() && modelView.errorCode.empty() &&
        (mgrStatus.state == st::domain::ModelState::Unloaded ||
         mgrStatus.state == st::domain::ModelState::Failed);
    state.canUnloadModel =
        (mgrStatus.state == st::domain::ModelState::Ready ||
         mgrStatus.state == st::domain::ModelState::Busy ||
         mgrStatus.state == st::domain::ModelState::Loading ||
         mgrStatus.state == st::domain::ModelState::Pending ||
         mgrStatus.state == st::domain::ModelState::Failed);
    state.unloadWhenDone =
        (mgrStatus.state == st::domain::ModelState::Busy ||
         mgrStatus.state == st::domain::ModelState::Draining);
    state.keepLoaded = mgrStatus.holdLoaded;
    state.pauseAutoLoad = mgrStatus.pauseAutoLoad;
    return state;
}

st::domain::Outcome<void> CopyUtf8ToClipboard(HWND ownerHwnd, const std::string& utf8) {
    const std::wstring wide = Utf8ToWide(utf8);
    const SIZE_T bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) {
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Conflict, "clipboard.alloc", true,
            "剪贴板暂时不可用，原文已保留。"});
    }
    void* ptr = ::GlobalLock(mem);
    if (!ptr) {
        ::GlobalFree(mem);
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Conflict, "clipboard.lock", true,
            "剪贴板暂时不可用，原文已保留。"});
    }
    std::memcpy(ptr, wide.c_str(), bytes);
    ::GlobalUnlock(mem);

    bool opened = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (::OpenClipboard(ownerHwnd)) {
            opened = true;
            break;
        }
        ::Sleep(10);
    }
    if (!opened) {
        ::GlobalFree(mem);
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Conflict, "clipboard.open", true,
            "剪贴板暂时不可用，原文已保留。"});
    }

    ::EmptyClipboard();
    if (!::SetClipboardData(CF_UNICODETEXT, mem)) {
        ::GlobalFree(mem);
        ::CloseClipboard();
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Conflict, "clipboard.write", true,
            "剪贴板暂时不可用，原文已保留。"});
    }
    ::CloseClipboard();
    return st::domain::Outcome<void>::ok();
}

LONG WINAPI HostUnhandledExceptionFilter(EXCEPTION_POINTERS* ep) {
    if (auto logger = st::domain::get_global_logger()) {
        const DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
        void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
        HMODULE mod = nullptr;
        std::string modName = "unknown";
        uintptr_t rva = 0;
        if (addr && ::GetModuleHandleExW(
                        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                        static_cast<LPCWSTR>(addr), &mod) &&
            mod) {
            wchar_t path[MAX_PATH]{};
            if (::GetModuleFileNameW(mod, path, MAX_PATH) > 0) {
                modName = WideToUtf8(std::filesystem::path(path).filename().wstring());
            }
            rva = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod);
        }
        char msg[256]{};
        std::snprintf(msg, sizeof(msg),
                      "Unhandled SEH exception code=0x%08lX module=%s offset=0x%llX tid=%lu",
                      static_cast<unsigned long>(code), modName.c_str(),
                      static_cast<unsigned long long>(rva),
                      static_cast<unsigned long>(::GetCurrentThreadId()));
        logger->log(st::domain::LogLevel::Fatal, "crash", "seh_unhandled", msg, "unhandled_seh");
        logger->flush();
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void HostTerminateHandler() {
    if (auto logger = st::domain::get_global_logger()) {
        std::string detail = "std::terminate called";
        if (const auto eptr = std::current_exception()) {
            try {
                std::rethrow_exception(eptr);
            } catch (const std::exception& ex) {
                detail = std::string("std::terminate: ") + ex.what();
            } catch (...) {
                detail = "std::terminate: unknown C++ exception";
            }
        }
        logger->log(st::domain::LogLevel::Fatal, "crash", "std_terminate", detail, "std_terminate");
        logger->flush();
    }
    std::abort();
}

class UiResultSink final : public st::domain::IResultSink {
public:
    UiResultSink(MessageWindow& msgWindow, std::unique_ptr<UiBridge>& uiBridge,
                 std::atomic<bool>& exiting, std::string sourceText,
                 std::uint64_t contentGeneration)
        : msgWindow_(msgWindow),
          uiBridge_(uiBridge),
          exiting_(exiting),
          sourceText_(std::move(sourceText)),
          contentGeneration_(contentGeneration) {}

    void on_queued(std::string_view requestId, uint64_t) override {
        const std::string rid(requestId);
        const std::string src = sourceText_;
        const std::uint64_t cgen = contentGeneration_;
        auto* bridgePtr = &uiBridge_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([bridgePtr, exiting, rid, cgen, src]() {
            if (!exiting->load() && *bridgePtr) {
                (*bridgePtr)->OnTranslationQueued(rid, cgen, src);
            }
        });
    }

    void on_loading(std::string_view, uint64_t) override {}

    void on_delta(std::string_view requestId, uint64_t, std::string_view delta) override {
        const std::string rid(requestId);
        const std::string chunk(delta);
        const std::uint64_t cgen = contentGeneration_;
        auto* bridgePtr = &uiBridge_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([bridgePtr, exiting, rid, cgen, chunk]() {
            if (!exiting->load() && *bridgePtr) {
                (*bridgePtr)->OnTranslationDelta(rid, cgen, chunk);
            }
        });
    }

    void on_done(std::string_view requestId, uint64_t,
                 const st::domain::TranslationResult& result) override {
        const std::string rid(requestId);
        const std::string text = result.text;
        const std::string finish = result.finishReason;
        const double ms = result.timings.totalMs;
        const bool fromCache = result.fromCache || (finish == "cache_hit");
        const auto chunks = result.chunks;
        const std::uint64_t cgen = contentGeneration_;
        auto* bridgePtr = &uiBridge_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([bridgePtr, exiting, rid, cgen, text, finish, ms, fromCache, chunks]() {
            if (!exiting->load() && *bridgePtr) {
                (*bridgePtr)->OnTranslationDone(rid, cgen, text, finish, ms, fromCache, chunks);
            }
        });
    }

    void on_failed(std::string_view requestId, uint64_t,
                   const st::domain::DomainError& error) override {
        const std::string rid(requestId);
        const std::string code(st::domain::to_string(error.code));
        const std::string msg = error.safeMessage;
        const bool retryable = error.retryable;
        const std::uint64_t cgen = contentGeneration_;
        auto* bridgePtr = &uiBridge_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([bridgePtr, exiting, rid, cgen, code, msg, retryable]() {
            if (!exiting->load() && *bridgePtr) {
                (*bridgePtr)->OnTranslationFailed(rid, cgen, code, msg, retryable);
            }
        });
    }

private:
    MessageWindow& msgWindow_;
    std::unique_ptr<UiBridge>& uiBridge_;
    std::atomic<bool>& exiting_;
    std::string sourceText_;
    std::uint64_t contentGeneration_{1};
};

class CardResultSink final : public st::domain::IResultSink {
public:
    CardResultSink(MessageWindow& msgWindow, SurfaceManager& surfaceManager,
                   std::atomic<bool>& exiting)
        : msgWindow_(msgWindow), surfaceManager_(surfaceManager), exiting_(exiting) {}

    void on_queued(std::string_view requestId, uint64_t generation) override {
        const std::string rid(requestId);
        auto* sm = &surfaceManager_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([sm, exiting, rid, generation]() {
            if (!exiting->load()) {
                sm->UpdateCardStage(rid, generation, L"排队中…");
            }
        });
    }

    void on_loading(std::string_view requestId, uint64_t generation) override {
        const std::string rid(requestId);
        auto* sm = &surfaceManager_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([sm, exiting, rid, generation]() {
            if (!exiting->load()) {
                sm->UpdateCardStage(rid, generation, L"正在加载模型…");
            }
        });
    }

    void on_delta(std::string_view requestId, uint64_t generation,
                  std::string_view delta) override {
        const std::string rid(requestId);
        const std::string chunk(delta);
        auto* sm = &surfaceManager_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([sm, exiting, rid, generation, chunk]() {
            if (!exiting->load()) {
                sm->AppendCardDelta(rid, generation, chunk);
            }
        });
    }

    void on_done(std::string_view requestId, uint64_t generation,
                 const st::domain::TranslationResult& result) override {
        const std::string rid(requestId);
        const std::string text = result.text;
        const bool truncated = (result.finishReason == "length");
        const bool interrupted = (result.finishReason == "interrupted");
        auto* sm = &surfaceManager_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([sm, exiting, rid, generation, text, truncated, interrupted]() {
            if (!exiting->load()) {
                sm->CompleteCard(rid, generation, text, truncated, interrupted);
            }
        });
    }

    void on_failed(std::string_view requestId, uint64_t generation,
                   const st::domain::DomainError& error) override {
        const std::string rid(requestId);
        const std::wstring msg = Utf8ToWide(error.safeMessage);
        auto* sm = &surfaceManager_;
        auto* exiting = &exiting_;
        msgWindow_.PostInvoke([sm, exiting, rid, generation, msg]() {
            if (!exiting->load()) {
                sm->FailCard(rid, generation, msg);
            }
        });
    }

private:
    MessageWindow& msgWindow_;
    SurfaceManager& surfaceManager_;
    std::atomic<bool>& exiting_;
};

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    const HRESULT comHr =
        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(comHr)) {
        return 1;
    }

    const LaunchOptions opts = ParseLaunchOptions();
    SingleInstanceGuard singleInstance;
    if (!singleInstance.TryAcquire()) {
        if (!opts.background && !opts.autostart) {
            SingleInstanceGuard::ForwardShowIntentToExisting();
        }
        ::CoUninitialize();
        return 0;
    }

    st::domain::DiagnosticsRingBuffer diagnostics;
    const auto logDir = GetAppLocalDataDirectory() / L"logs";
    auto fileLogger = std::make_shared<st::adapters::logging::BufferedFileLogger>(
        logDir, "app", st::domain::LogRetentionPolicy{},
        static_cast<std::uint32_t>(::GetCurrentProcessId()));
    st::domain::set_global_logger(fileLogger);
    ::SetUnhandledExceptionFilter(&HostUnhandledExceptionFilter);
    std::set_terminate(&HostTerminateHandler);

    {
        const auto initStats = fileLogger->stats();
        st::domain::log_info(
            "app", "startup",
            "ScreenTranslate starting background=" + std::to_string(opts.background ? 1 : 0) +
                " autostart=" + std::to_string(opts.autostart ? 1 : 0) +
                " cleanedExpired=" + std::to_string(initStats.lastCleanedFiles));
    }

    JsonSettingsStore settingsStore(JsonSettingsStore::default_settings_path());
    auto loadOutcome = settingsStore.load();
    st::domain::Settings currentSettings;
    std::optional<SettingsWarningUiView> initialSettingsWarning;
    if (loadOutcome.has_value()) {
        const auto& lr = loadOutcome.value();
        currentSettings = lr.settings;
        if (lr.fellBackToDefaults) {
            SettingsWarningUiView w;
            w.fallbackReason = lr.fallbackReason;
            w.backupPath = lr.backupPath;
            if (lr.fallbackReason == "unsupported_future_version") {
                w.message = "检测到更新版本的配置文件，已保留原文件；请先确认重置或升级软件。";
            } else if (lr.fallbackReason == "corrupt_json") {
                w.message = "配置文件已损坏，已备份原文件并恢复默认设置。";
            } else {
                w.message = "配置文件无法读取，已暂时使用默认设置。";
            }
            initialSettingsWarning = std::move(w);
        }
    } else {
        diagnostics.push(st::domain::DiagnosticEntry{
            0, st::domain::DiagnosticLevel::Warning, "settings",
            loadOutcome.error().code, "Failed to load settings.json; using defaults"});
        st::domain::log_warn("settings", "load_fallback",
                             "Failed to load settings.json; using defaults",
                             std::string(st::domain::to_string(loadOutcome.error().code)));
    }

    ModelCatalog modelCatalog;
    StartupRegistration startupReg;
    MessageWindow messageWindow;
    TrayIcon trayIcon;
    WebViewHost webViewHost;
    SurfaceManager surfaceManager;
    CaptureOverlay captureOverlay(surfaceManager);
    HotkeyManager hotkeyManager;
    SelectionMonitor selectionMonitor;
    UiaTextSource uiaTextSource;
    std::unique_ptr<UiBridge> uiBridge;
    std::atomic<bool> exiting{false};
    std::uint64_t configGen = 1;
    std::uint64_t desktopReqGen = 0;
    std::uint64_t cardReqCounter = 0;
    st::domain::ModelSettings lastAppliedModelSettings = currentSettings.model;
    auto modelConfigChanged = [](const st::domain::ModelSettings& a,
                                 const st::domain::ModelSettings& b) noexcept {
        return a.locationMode != b.locationMode ||
               a.customDirectory != b.customDirectory ||
               a.fileName != b.fileName ||
               a.deviceMode != b.deviceMode;
    };
    struct TrackedOcrWorker {
        std::jthread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex ocrWorkersMutex;
    std::vector<TrackedOcrWorker> ocrWorkers;
    std::unordered_map<std::string, std::stop_source> ocrStopSourcesByReq;
    auto reapFinishedOcrWorkers = [&]() {
        std::vector<std::jthread> toJoin;
        {
            std::lock_guard lock(ocrWorkersMutex);
            for (auto it = ocrWorkers.begin(); it != ocrWorkers.end();) {
                if (it->done && it->done->load()) {
                    toJoin.push_back(std::move(it->thread));
                    it = ocrWorkers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        // Joining already-finished threads is non-blocking.
        for (auto& t : toJoin) {
            if (t.joinable()) {
                t.join();
            }
        }
    };
    auto cancelOcrRequest = [&](const std::string& reqId) {
        std::lock_guard lock(ocrWorkersMutex);
        if (auto it = ocrStopSourcesByReq.find(reqId); it != ocrStopSourcesByReq.end()) {
            it->second.request_stop();
            ocrStopSourcesByReq.erase(it);
        }
    };
    auto cancelAllOcrRequests = [&]() {
        std::lock_guard lock(ocrWorkersMutex);
        for (auto& [rid, ss] : ocrStopSourcesByReq) {
            (void)rid;
            ss.request_stop();
        }
        ocrStopSourcesByReq.clear();
    };

    auto clock = std::make_shared<st::domain::SystemClock>();
    auto llamaBackend = std::make_shared<LlamaServerBackend>();
    auto ocrClient = std::make_shared<OcrClient>();
    const auto initialMode =
        (currentSettings.model.locationMode == st::domain::LocationMode::CustomDirectory)
            ? ModelLocationMode::CustomDirectory
            : ModelLocationMode::ApplicationDirectory;
    ModelCatalogScanResult cachedCatalogScan =
        modelCatalog.Scan(initialMode, Utf8ToWide(currentSettings.model.customDirectory),
                          Utf8ToWide(currentSettings.model.fileName));
    std::mutex cachedCatalogMutex;
    std::atomic<std::uint64_t> catalogScanGen{0};
    auto getCachedScan = [&]() -> ModelCatalogScanResult {
        std::lock_guard lock(cachedCatalogMutex);
        return cachedCatalogScan;
    };
    auto setCachedScan = [&](ModelCatalogScanResult scan) {
        std::lock_guard lock(cachedCatalogMutex);
        cachedCatalogScan = std::move(scan);
    };
    const auto initialSnapshot =
        BuildSnapshotFromCachedScan(cachedCatalogScan, currentSettings.model, configGen);
    auto modelManager = std::make_shared<st::application::ModelManager>(
        llamaBackend, clock, currentSettings, initialSnapshot, llamaBackend);
    auto ocrManager = std::make_shared<st::application::OcrManager>(
        ocrClient, modelManager, clock, currentSettings);
    auto coordinator = std::make_shared<st::application::TranslationCoordinator>(
        modelManager, clock, llamaBackend);
    LocalApiServer localApiServer(coordinator, diagnostics);
    std::string localApiKey;

    auto triggerBackgroundCatalogScan = [&](const st::domain::ModelSettings& ms,
                                            const std::string& requestId) {
        const auto gen = ++catalogScanGen;
        const auto mode = (ms.locationMode == st::domain::LocationMode::CustomDirectory)
                              ? ModelLocationMode::CustomDirectory
                              : ModelLocationMode::ApplicationDirectory;
        const std::wstring customDir = Utf8ToWide(ms.customDirectory);
        const std::wstring fileName = Utf8ToWide(ms.fileName);
        std::thread([&, gen, mode, customDir, fileName, ms, requestId]() {
            auto scan = modelCatalog.Scan(mode, customDir, fileName);
            if (exiting.load() || gen != catalogScanGen.load()) {
                return;
            }
            messageWindow.PostInvoke([&, gen, scan = std::move(scan), ms, requestId]() mutable {
                if (exiting.load() || gen != catalogScanGen.load()) {
                    return;
                }
                setCachedScan(std::move(scan));
                if (uiBridge) {
                    uiBridge->SetModelView(BuildModelUiViewFromScan(
                        getCachedScan(), ms, modelManager->status(),
                        llamaBackend->is_cpu_fallback_active()));
                    if (webViewHost.state() == UiHostState::Visible ||
                        webViewHost.state() == UiHostState::LoadingWeb) {
                        uiBridge->SendModelDelta(requestId);
                    }
                }
            });
        }).detach();
    };

    auto ensureApiKeyLoaded = [&]() {
        if (!localApiKey.empty()) {
            return;
        }
        const auto keyPath = DpapiSecretStore::default_api_key_path();
        const bool existed = std::filesystem::exists(keyPath);
        const auto keyRes = DpapiSecretStore::load_or_create_api_key(keyPath);
        if (keyRes.has_value()) {
            localApiKey = keyRes.value();
            if (!existed) {
                st::domain::log_audit("security", "api_key_created",
                                      "Generated new DPAPI-protected local API key");
            }
        } else {
            st::domain::log_error("security", "api_key_load_failed", keyRes.error().safeMessage,
                                  std::string(st::domain::to_string(keyRes.error().code)));
        }
    };

    auto syncLocalApiServer = [&](const st::domain::Settings& s, bool restartListener) {
        if (s.localApi.enabled) {
            ensureApiKeyLoaded();
        }
        const auto mgrStatus = modelManager->status();
        const auto snap = BuildSnapshotFromCachedScan(getCachedScan(), s.model, configGen);
        LocalApiRuntimeConfig cfg;
        cfg.enabled = s.localApi.enabled;
        cfg.bindAddress = "127.0.0.1";
        cfg.port = s.localApi.port;
        cfg.allowedOrigins = s.localApi.allowedOrigins;
        cfg.requestsPerSecond = s.localApi.requestsPerSecond;
        cfg.burstRequests = s.localApi.burstRequests;
        cfg.apiKey = localApiKey;
        cfg.activeModelId = snap.modelId;
        cfg.hasValidModel = !snap.fileName.empty() && !snap.modelId.empty();
        cfg.modelStateString =
            MapModelStateToUiString(mgrStatus.state, mgrStatus.pauseAutoLoad);
        cfg.pauseAutoLoad = mgrStatus.pauseAutoLoad;

        if (restartListener) {
            if (!cfg.enabled) {
                localApiServer.Stop();
            } else {
                (void)localApiServer.Start(cfg);
            }
        } else {
            localApiServer.UpdateConfig(cfg);
        }

        if (uiBridge) {
            LocalApiUiView apiView;
            apiView.listening = localApiServer.is_listening();
            if (!s.localApi.enabled) {
                apiView.apiState = "disabled";
            } else if (localApiServer.is_listening()) {
                apiView.apiState = "listening";
            } else {
                apiView.apiState = "failed";
            }
            apiView.port = localApiServer.is_listening() ? localApiServer.port() : s.localApi.port;
            apiView.maskedApiKey =
                localApiKey.empty() ? "" : DpapiSecretStore::mask_api_key(localApiKey);
            apiView.apiError = localApiServer.last_error_code();
            uiBridge->SetLocalApiView(std::move(apiView));
        }
    };

    auto beginGlobalExit = [&]() {
        if (exiting.exchange(true)) {
            return;
        }
        st::domain::log_audit("app", "exit_begin", "Shutting down ScreenTranslate");
        hotkeyManager.Unregister();
        captureOverlay.Cancel();
        cancelAllOcrRequests();
        {
            std::vector<std::jthread> toJoin;
            {
                std::lock_guard lock(ocrWorkersMutex);
                for (auto& w : ocrWorkers) {
                    toJoin.push_back(std::move(w.thread));
                }
                ocrWorkers.clear();
            }
            for (auto& t : toJoin) {
                if (t.joinable()) {
                    t.request_stop();
                    t.join();
                }
            }
        }
        ocrManager->shutdown();
        selectionMonitor.Stop();
        uiaTextSource.Stop();
        surfaceManager.Shutdown();
        if (uiBridge) {
            uiBridge->ClearDraft();
        }
        localApiServer.Stop();
        coordinator->clear_cache();
        modelManager->shutdown();
        webViewHost.Shutdown();
        trayIcon.Unregister();
        messageWindow.Destroy();
        fileLogger->flush();
        ::PostQuitMessage(0);
    };

    auto showCaptureFailureFeedback = [&](const std::string& messageUtf8) {
        if (uiBridge && (webViewHost.state() == UiHostState::Visible ||
                         webViewHost.state() == UiHostState::LoadingWeb)) {
            uiBridge->SendOperationFailed("screenshot", "capture_failed", messageUtf8);
            return;
        }
        // Hidden in tray: show transient native error card near cursor (B11).
        POINT curPt{};
        ::GetCursorPos(&curPt);
        const auto curSettings = uiBridge ? uiBridge->settings() : currentSettings;
        CardRequest errReq;
        errReq.requestId = "cap-err-" + std::to_string(++cardReqCounter);
        errReq.generation = ++desktopReqGen;
        errReq.isHoverCard = true;
        errReq.sourceLangLabel = L"截图";
        errReq.targetLangLabel = L"提示";
        errReq.sourcePreview = L"捕获失败";
        errReq.anchorRectPx = RECT{curPt.x, curPt.y, curPt.x + 1, curPt.y + 1};
        errReq.darkMode = ResolveEffectiveDarkMode(curSettings.window.theme);
        errReq.reduceMotion = curSettings.window.reduceMotion;
        surfaceManager.ShowCard(errReq);
        surfaceManager.FailCard(errReq.requestId, errReq.generation, Utf8ToWide(messageUtf8));
    };

    auto startScreenshotCapture = [&]() {
        if (exiting.load() || captureOverlay.is_active()) {
            return;
        }
        st::domain::log_info("capture", "screenshot_triggered",
                             "Starting screenshot capture sequence");
        try {
            // Pause selection & hide unpinned cards before capturing desktop (§8.1 #2)
            const auto gen = selectionMonitor.InvalidateGeneration();
            uiaTextSource.InvalidateGeneration(gen);
            surfaceManager.CloseUnpinnedCards();

            if (!surfaceManager.EnsureDevices() || !surfaceManager.d3dDevice()) {
                st::domain::log_error("capture", "devices_unavailable",
                                      "Graphics devices unavailable for screenshot capture",
                                      "capture_failed");
                showCaptureFailureFeedback("未能获取屏幕画面，请重试。");
                return;
            }
            std::size_t unavailableMonitors = 0;
            auto frames = CaptureService::CaptureAllMonitors(
                surfaceManager.d3dDevice(), &unavailableMonitors);
            if (frames.empty()) {
                st::domain::log_error("capture", "no_frames",
                                      "CaptureAllMonitors returned zero monitor frames",
                                      "capture_failed");
                showCaptureFailureFeedback("未能获取屏幕画面，请重试。");
                return;
            }
            const auto curSettings = uiBridge->settings();
            const bool dark = ResolveEffectiveDarkMode(curSettings.window.theme);
            CaptureOverlay::Callbacks ovCb;
            ovCb.onConfirmed = [&, dark, curSettings](RECT selRectVirtualPx,
                                                      std::vector<CapturedMonitorFrame> capturedFrames) {
                try {
                    st::domain::CapturedRegion region;
                    const bool cropped = CaptureService::CropToBgra8(
                        surfaceManager.d3dDevice(), capturedFrames, selRectVirtualPx,
                        region.width, region.height, region.strideBytes, region.bgra);
                    // Release all full-screen GPU textures immediately (§8.1 #6)
                    capturedFrames.clear();

                    if (!cropped || region.width < 4 || region.height < 4) {
                        st::domain::log_warn("capture", "crop_skipped",
                                             "Selected region invalid or too small");
                        showCaptureFailureFeedback("未能获取屏幕画面，请重试。");
                        return;
                    }

                    const std::uint64_t ocrGen = ocrManager->next_generation();
                    const std::string reqId = "ocr-" + std::to_string(++cardReqCounter);

                    CardRequest creq;
                    creq.requestId = reqId;
                    creq.generation = ocrGen;
                    creq.isScreenshotCard = true;
                    creq.sourceLangLabel = L"截图";
                    creq.targetLangLabel = Utf8ToWide(curSettings.selection.targetLanguage);
                    creq.sourceLangUtf8 = "自动检测";
                    creq.targetLangUtf8 = curSettings.selection.targetLanguage;
                    creq.sourcePreview = L"正在识别…";
                    creq.anchorRectPx = selRectVirtualPx;
                    creq.darkMode = dark;
                    creq.reduceMotion = curSettings.window.reduceMotion;
                    surfaceManager.ShowCard(creq);

                    // C09: non-blocking OCR worker dispatch (never join in-flight thread on UI thread).
                    reapFinishedOcrWorkers();
                    cancelAllOcrRequests();
                    std::stop_source reqStopSource;
                    const auto stopToken = reqStopSource.get_token();
                    auto doneFlag = std::make_shared<std::atomic<bool>>(false);
                    {
                        std::lock_guard lock(ocrWorkersMutex);
                        ocrStopSourcesByReq[reqId] = reqStopSource;
                    }

                    std::jthread worker([&, ocrGen, reqId, region = std::move(region),
                                         selRectVirtualPx, curSettings, stopToken, doneFlag]() mutable {
                        struct DoneGuard {
                            std::shared_ptr<std::atomic<bool>> flag;
                            std::mutex& mtx;
                            std::unordered_map<std::string, std::stop_source>& map;
                            std::string rid;
                            ~DoneGuard() {
                                {
                                    std::lock_guard lock(mtx);
                                    map.erase(rid);
                                }
                                if (flag) flag->store(true);
                            }
                        } guard{doneFlag, ocrWorkersMutex, ocrStopSourcesByReq, reqId};

                        const auto ocrRes = ocrManager->recognize(ocrGen, region, stopToken);
                        if (!ocrRes.has_value()) {
                            const auto errCode = ocrRes.error().code;
                            const std::string errUtf8 = ocrRes.error().safeMessage;
                            st::domain::log_error("ocr", "recognize_failed",
                                                  errUtf8,
                                                  std::string(st::domain::to_string(errCode)));
                            const std::wstring errMsg = Utf8ToWide(errUtf8);
                            messageWindow.PostInvoke([&, reqId, ocrGen, errMsg, errCode, errUtf8]() {
                                if (exiting.load()) {
                                    return;
                                }
                                if (uiBridge && errCode != st::domain::ErrorCode::Cancelled) {
                                    auto health = uiBridge->ocrHealth();
                                    health.ocrStatus = "start_failed";
                                    health.ocrLastError = errUtf8;
                                    health.ocrLastErrorAtIso = CurrentIsoUtc();
                                    uiBridge->SetOcrHealth(std::move(health));
                                    if (webViewHost.state() == UiHostState::Visible ||
                                        webViewHost.state() == UiHostState::LoadingWeb) {
                                        uiBridge->SendDiagnosticsDelta("ocr-status");
                                    }
                                }
                                surfaceManager.FailCard(reqId, ocrGen, errMsg);
                            });
                            return;
                        }
                        const auto& outcome = ocrRes.value();
                        if (outcome.stale) {
                            ocrManager->release_preload(outcome.preloadToken, false);
                            return;
                        }
                        const std::string joined = outcome.result.joined_text();
                        const std::string okIso = CurrentIsoUtc();
                        messageWindow.PostInvoke([&, okIso]() {
                            if (exiting.load() || !uiBridge) {
                                return;
                            }
                            auto health = uiBridge->ocrHealth();
                            health.ocrStatus = "last_ok";
                            health.ocrLastError.clear();
                            health.ocrLastSuccessAtIso = okIso;
                            uiBridge->SetOcrHealth(std::move(health));
                            if (webViewHost.state() == UiHostState::Visible ||
                                webViewHost.state() == UiHostState::LoadingWeb) {
                                uiBridge->SendDiagnosticsDelta("ocr-status");
                            }
                        });
                        if (joined.empty()) {
                            st::domain::log_info("ocr", "no_text_detected",
                                                 "OCR completed with empty text");
                            ocrManager->release_preload(outcome.preloadToken, false);
                            messageWindow.PostInvoke([&, reqId, ocrGen]() {
                                if (exiting.load()) {
                                    return;
                                }
                                surfaceManager.FailCard(reqId, ocrGen, L"未识别到有效文字，可重试框选。");
                            });
                            return;
                        }

                        bool anyLowConf = false;
                        for (const auto& l : outcome.result.lines) {
                            if (l.lowConfidence) {
                                anyLowConf = true;
                                break;
                            }
                        }
                        const std::uint64_t preloadToken = outcome.preloadToken;

                        messageWindow.PostInvoke([&, reqId, ocrGen, joined, anyLowConf,
                                                  curSettings, preloadToken]() {
                            if (exiting.load()) {
                                ocrManager->release_preload(preloadToken, false);
                                return;
                            }
                            if (!surfaceManager.HasCard(reqId, ocrGen)) {
                                // User closed the card while OCR was running; do not wake LLM.
                                ocrManager->release_preload(preloadToken, false);
                                return;
                            }
                            std::wstring preview = Utf8ToWide(joined);
                            if (preview.size() > 64) {
                                preview.resize(64);
                                preview.append(L"…");
                            }
                            surfaceManager.UpdateCardSource(reqId, ocrGen, preview, joined,
                                                            anyLowConf);

                            auto sink = std::make_shared<CardResultSink>(
                                messageWindow, surfaceManager, exiting);
                            const auto trRes = coordinator->submit_desktop(
                                reqId, st::domain::RequestSource::ScreenshotOcr, ocrGen, joined,
                                curSettings.selection.targetLanguage, sink);
                            ocrManager->release_preload(preloadToken, trRes.has_value());
                            if (!trRes.has_value()) {
                                surfaceManager.FailCard(reqId, ocrGen, Utf8ToWide(trRes.error().safeMessage));
                            }
                        });
                    });
                    {
                        std::lock_guard lock(ocrWorkersMutex);
                        ocrWorkers.push_back(TrackedOcrWorker{std::move(worker), std::move(doneFlag)});
                    }
                } catch (const std::exception& ex) {
                    st::domain::log_error("capture", "confirm_exception", ex.what(), "capture_failed");
                } catch (...) {
                    st::domain::log_error("capture", "confirm_unknown_exception",
                                          "Unknown exception in screenshot confirm handler",
                                          "capture_failed");
                }
            };
            if (!captureOverlay.Show(hInstance, std::move(frames), dark,
                                     curSettings.window.reduceMotion, std::move(ovCb),
                                     unavailableMonitors)) {
                st::domain::log_error("capture", "overlay_show_failed",
                                      "CaptureOverlay::Show returned false", "capture_failed");
                showCaptureFailureFeedback("未能获取屏幕画面，请重试。");
            }
        } catch (const std::exception& ex) {
            st::domain::log_error("capture", "capture_exception", ex.what(), "capture_failed");
            showCaptureFailureFeedback("未能获取屏幕画面，请重试。");
        } catch (...) {
            st::domain::log_error("capture", "capture_unknown_exception",
                                  "Unknown exception in startScreenshotCapture", "capture_failed");
            showCaptureFailureFeedback("未能获取屏幕画面，请重试。");
        }
    };

    bool unsupportedHintShown = false;
    HWND lastUnsupHwnd = nullptr;
    int unsupStreak = 0;
    std::chrono::steady_clock::time_point lastUnsupTime{};
    bool hasUnpinnedCards = false;
    auto syncSelectionPipeline = [&](const st::domain::Settings& s) {
        UiaTextSourceConfig uiaCfg;
        uiaCfg.excludedApplications = s.selection.excludedApplications;
        uiaCfg.targetLanguage = s.selection.targetLanguage;
        uiaCfg.modelConfigGeneration = configGen;
        uiaTextSource.UpdateConfig(uiaCfg);

        const bool anySelection = s.selection.dragToTranslate || s.selection.hoverToTranslate;
        if (!anySelection) {
            uiaTextSource.Stop();
        } else {
            uiaTextSource.Start(
            [&](const ExtractedTextResult& extracted) {
                messageWindow.PostInvoke([&, extracted]() {
                    if (exiting.load()) {
                        return;
                    }
                    const auto curSettings = uiBridge->settings();
                    const bool isHover = (extracted.kind == SelectionGestureKind::Hover);
                    // B10: re-verify generation, enabled flag, and target HWND before showing card.
                    if (extracted.generation < selectionMonitor.generation()) {
                        return;
                    }
                    if (isHover ? !curSettings.selection.hoverToTranslate
                                : !curSettings.selection.dragToTranslate) {
                        return;
                    }
                    if (extracted.sourceHwnd != nullptr && !::IsWindow(extracted.sourceHwnd)) {
                        return;
                    }
                    unsupStreak = 0;
                    lastUnsupHwnd = nullptr;
                    const std::string reqId =
                        "card-" + std::to_string(++cardReqCounter);

                    CardRequest creq;
                    creq.requestId = reqId;
                    creq.generation = extracted.generation;
                    creq.isHoverCard = isHover;
                    creq.tooLongForCard = extracted.truncatedAtLimit;
                    creq.sourceLangLabel = L"自动";
                    creq.targetLangLabel = Utf8ToWide(curSettings.selection.targetLanguage);
                    creq.sourceLangUtf8 = "自动检测";
                    creq.targetLangUtf8 = curSettings.selection.targetLanguage;
                    creq.sourcePreview = Utf8ToWide(extracted.textUtf8);
                    if (creq.sourcePreview.size() > 64) {
                        creq.sourcePreview.resize(64);
                        creq.sourcePreview.append(L"…");
                    }
                    creq.fullSourceUtf8 = extracted.textUtf8;
                    creq.anchorRectPx = extracted.anchorRectPx;
                    creq.darkMode = ResolveEffectiveDarkMode(curSettings.window.theme);
                    creq.reduceMotion = curSettings.window.reduceMotion;

                    surfaceManager.ShowCard(creq);

                    auto sink = std::make_shared<CardResultSink>(
                        messageWindow, surfaceManager, exiting);
                    const auto src = (extracted.kind == SelectionGestureKind::Hover)
                                         ? st::domain::RequestSource::HoverSelection
                                         : st::domain::RequestSource::DragSelection;
                    const auto res = coordinator->submit_desktop(
                        reqId, src, extracted.generation, extracted.textUtf8,
                        curSettings.selection.targetLanguage, sink);
                    if (!res.has_value()) {
                        surfaceManager.FailCard(reqId, extracted.generation,
                                                Utf8ToWide(res.error().safeMessage));
                    }
                });
            },
            [&](SelectionGestureKind, std::uint64_t, HWND sourceHwnd, bool wasIBeamCursor) {
                if (!wasIBeamCursor) {
                    return;
                }
                messageWindow.PostInvoke([&, sourceHwnd]() {
                    if (exiting.load() || unsupportedHintShown) {
                        return;
                    }
                    const auto now = std::chrono::steady_clock::now();
                    if (sourceHwnd && sourceHwnd == lastUnsupHwnd &&
                        (now - lastUnsupTime) <= std::chrono::seconds(15)) {
                        ++unsupStreak;
                    } else {
                        lastUnsupHwnd = sourceHwnd;
                        unsupStreak = 1;
                    }
                    lastUnsupTime = now;
                    if (unsupStreak < 2) {
                        return;
                    }
                    unsupportedHintShown = true;
                    const std::wstring hkLabel =
                        ResolveTrayHotkeyLabel(uiBridge->settings(), hotkeyManager);
                    const std::wstring detail =
                        hkLabel.empty()
                            ? L"可使用截图翻译功能框选文字翻译。"
                            : (L"可使用截图快捷键（" + hkLabel + L"）框选文字翻译。");
                    trayIcon.ShowInfoNotification(L"当前窗口暂不支持取词", detail);
                });
            });
        }

        SelectionMonitorConfig selCfg;
        selCfg.dragEnabled = s.selection.dragToTranslate;
        selCfg.hoverEnabled = s.selection.hoverToTranslate;
        selCfg.watchOutsideClick = hasUnpinnedCards;
        selCfg.selectionDebounceMs = s.selection.selectionDebounceMilliseconds;
        selCfg.hoverDelayMs = s.selection.hoverDelayMilliseconds;

        SelectionMonitorCallbacks selCb;
        selCb.onGestureTriggered = [&](const SelectionGestureEvent& ev) {
            uiaTextSource.SubmitGesture(ev);
        };
        selCb.onCursorMoved = [&](POINT pt) {
            uiaTextSource.NotifyCursorMoved(pt);
            messageWindow.PostInvoke([&, pt]() {
                if (!exiting.load()) {
                    surfaceManager.NotifyCursorMoved(pt);
                }
            });
        };
        selCb.onOutsideClick = [&](POINT pt) {
            messageWindow.PostInvoke([&, pt]() {
                if (exiting.load()) {
                    return;
                }
                if (surfaceManager.HandleOutsideClick(pt)) {
                    uiaTextSource.ClearDedupe();
                }
            });
        };
        selCb.onHoverCancelled = [&]() {
            const auto gen = selectionMonitor.generation();
            uiaTextSource.InvalidateGeneration(gen);
            messageWindow.PostInvoke([&]() {
                if (!exiting.load()) {
                    surfaceManager.CloseUnpinnedHoverCards();
                }
            });
        };

        selectionMonitor.Configure(selCfg, std::move(selCb));
    };

    UiBridgeCallbacks bridgeCb;
    bridgeCb.sendJsonToWeb = [&webViewHost](const std::string& jsonUtf8) {
        return webViewHost.PostWebMessageJson(jsonUtf8);
    };
    bridgeCb.onUiReady = [&webViewHost](std::uint64_t gen) {
        webViewHost.NotifyUiReady(gen);
    };
    bridgeCb.onSessionFlushed = [&webViewHost](std::uint64_t gen) {
        webViewHost.NotifySessionFlushed(gen);
    };
    bridgeCb.onSettingsApplied = [&](const st::domain::Settings& s) {
        webViewHost.UpdateAppearance(ToWindowAppearance(s.window));
        modelManager->update_settings(s);
        ocrManager->update_settings(s);
        if (s.screenshot.hotkeyVirtualKey.empty() || s.screenshot.hotkeyModifiers.empty()) {
            hotkeyManager.Unregister();
        } else {
            UINT hkMods = 0, hkVk = 0;
            if (HotkeyManager::Parse(s.screenshot.hotkeyModifiers, s.screenshot.hotkeyVirtualKey,
                                     hkMods, hkVk)) {
                if (!hotkeyManager.Apply(messageWindow.hwnd(), hkMods, hkVk)) {
                    diagnostics.push(st::domain::DiagnosticEntry{
                        0, st::domain::DiagnosticLevel::Warning, "hotkey",
                        st::domain::ErrorCode::HotkeyConflict,
                        "Global hotkey registration conflict."});
                    st::domain::log_warn("hotkey", "register_conflict",
                                         "Global hotkey registration conflict.",
                                         "hotkey_conflict");
                }
            }
        }
        SyncTrayTooltip(trayIcon, s, hotkeyManager);
        if (uiBridge) {
            HotkeyStatusUiView hks;
            hks.registered = hotkeyManager.is_registered();
            hks.effectiveHotkey = WideToUtf8(hotkeyManager.FormatActiveHotkey());
            hks.requestedHotkey =
                WideToUtf8(FormatHotkeyLabel(s.screenshot.hotkeyModifiers,
                                             s.screenshot.hotkeyVirtualKey));
            uiBridge->SetHotkeyStatus(std::move(hks));
        }
        if (modelConfigChanged(s.model, lastAppliedModelSettings)) {
            lastAppliedModelSettings = s.model;
            ++configGen;
            triggerBackgroundCatalogScan(s.model, "model-dir-changed");
            const auto nextSnap = BuildSnapshotFromCachedScan(getCachedScan(), s.model, configGen);
            (void)modelManager->begin_model_switch(nextSnap, false);
        }
        const bool needRestart = (s.localApi.enabled != localApiServer.is_listening()) ||
                                 (s.localApi.enabled && s.localApi.port != localApiServer.port());
        syncLocalApiServer(s, needRestart);
        syncSelectionPipeline(s);
    };
    bridgeCb.onSetStartupEnabled = [&startupReg](bool enabled)
        -> st::domain::Outcome<st::domain::StartupRegistrationState> {
        const auto res = startupReg.SetEnabled(enabled);
        if (!res.errorCode.empty()) {
            st::domain::log_error("startup", "registration_failed", res.errorMessage,
                                  "startup_registration_failed");
            return st::domain::Outcome<st::domain::StartupRegistrationState>::fail(
                st::domain::DomainError{
                    st::domain::ErrorCode::StartupRegistrationFailed,
                    "startup",
                    true,
                    res.errorMessage,
                });
        }
        st::domain::log_audit("startup", enabled ? "enabled" : "disabled",
                              std::string("Startup registration ") +
                                  (enabled ? "enabled" : "disabled"));
        st::domain::StartupRegistrationState state;
        state.enabled = res.registered && !res.stalePath;
        state.stalePath = res.stalePath;
        state.targetPath = WideToUtf8(res.targetPath.wstring());
        return st::domain::Outcome<st::domain::StartupRegistrationState>::ok(std::move(state));
    };
    bridgeCb.onApplyHotkey = [&](const std::vector<std::string>& modifiers,
                                 const std::string& virtualKey) -> st::domain::Outcome<std::string> {
        if (virtualKey.empty() || modifiers.empty()) {
            hotkeyManager.Unregister();
            SyncTrayTooltip(trayIcon, uiBridge->settings(), hotkeyManager);
            return st::domain::Outcome<std::string>::ok("");
        }
        UINT hkMods = 0, hkVk = 0;
        if (!HotkeyManager::Parse(modifiers, virtualKey, hkMods, hkVk)) {
            return st::domain::Outcome<std::string>::fail(st::domain::DomainError{
                st::domain::ErrorCode::InvalidArgument, "hotkey.parse", false,
                "不支持该按键，请使用修饰键 + 字母、数字或 F1–F12"});
        }
        if (!hotkeyManager.Apply(messageWindow.hwnd(), hkMods, hkVk)) {
            diagnostics.push(st::domain::DiagnosticEntry{
                0, st::domain::DiagnosticLevel::Warning, "hotkey",
                st::domain::ErrorCode::HotkeyConflict,
                "Global hotkey registration conflict."});
            st::domain::log_warn("hotkey", "register_conflict",
                                 "Global hotkey registration conflict.",
                                 "hotkey_conflict");
            return st::domain::Outcome<std::string>::fail(st::domain::DomainError{
                st::domain::ErrorCode::HotkeyConflict, "hotkey.register", true,
                "该组合已被其他程序占用，原快捷键仍可用。"});
        }
        return st::domain::Outcome<std::string>::ok(
            WideToUtf8(hotkeyManager.FormatActiveHotkey()));
    };
    bridgeCb.onRescanModels = [&](const st::domain::ModelSettings& ms) {
        auto view = BuildModelUiView(modelCatalog, ms, modelManager->status(),
                                     llamaBackend->is_cpu_fallback_active());
        const auto mode = (ms.locationMode == st::domain::LocationMode::CustomDirectory)
                              ? ModelLocationMode::CustomDirectory
                              : ModelLocationMode::ApplicationDirectory;
        setCachedScan(modelCatalog.Scan(mode, Utf8ToWide(ms.customDirectory), Utf8ToWide(ms.fileName)));
        return view;
    };
    bridgeCb.onPickFolderRequested = [&webViewHost, &uiBridge](const std::string&) {
        const auto picked =
            ModelCatalog::PickFolderDialog(webViewHost.mainHwnd(),
                                           Utf8ToWide(uiBridge->modelView().resolvedDirectory));
        if (picked.has_value() && uiBridge) {
            uiBridge->ApplyPickedModelFolder(WideToUtf8(picked->wstring()));
        }
    };
    bridgeCb.onClipboardWrite = [&messageWindow](const std::string& text)
        -> st::domain::Outcome<void> {
        return CopyUtf8ToClipboard(messageWindow.hwnd(), text);
    };
    bridgeCb.onOpenExternal = [](const std::string& url) {
        const std::wstring wideUrl = Utf8ToWide(url);
        ::ShellExecuteW(nullptr, L"open", wideUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };
    bridgeCb.onModelLoad = [&](const std::string& reqId, const std::string& fileName) {
        if (!fileName.empty() && uiBridge && fileName != uiBridge->settings().model.fileName) {
            if (!st::domain::is_safe_leaf_filename(fileName)) {
                uiBridge->SendOperationFailed(reqId, "model_invalid", "所选模型文件名无效。");
                return;
            }
            auto next = uiBridge->settings();
            next.model.fileName = fileName;
            const auto saveRes = settingsStore.save(next);
            if (!saveRes.has_value()) {
                uiBridge->SendOperationFailed(reqId, "settings_save_failed",
                                              "设置未保存，已保留原设置。");
                return;
            }
            uiBridge->SetSettings(next);
            lastAppliedModelSettings = next.model;
            ++configGen;
            const auto snap = BuildSnapshotFromScan(modelCatalog, next.model, configGen);
            const auto swRes = modelManager->begin_model_switch(snap, true);
            if (!swRes.has_value()) {
                uiBridge->SendOperationFailed(reqId,
                                              std::string(st::domain::to_string(swRes.error().code)),
                                              swRes.error().safeMessage);
            }
            uiBridge->SetModelView(BuildModelUiView(modelCatalog, next.model, modelManager->status(),
                                                 llamaBackend->is_cpu_fallback_active()));
            uiBridge->SendSnapshot(reqId);
            return;
        }
        const auto res = modelManager->load_now();
        if (!res.has_value() && uiBridge) {
            uiBridge->SendOperationFailed(
                reqId, std::string(st::domain::to_string(res.error().code)),
                res.error().safeMessage);
        }
    };
    bridgeCb.onModelUnload = [&modelManager, &uiBridge](const std::string& reqId, bool forceCancel) {
        const auto res = modelManager->unload_now(forceCancel);
        if (!res.has_value() && uiBridge) {
            uiBridge->SendOperationFailed(
                reqId, std::string(st::domain::to_string(res.error().code)),
                res.error().safeMessage);
        }
    };
    bridgeCb.onSetKeepLoaded = [&modelManager](bool keepLoaded) {
        modelManager->set_hold_loaded(keepLoaded);
    };
    bridgeCb.onSetPauseAutoLoad = [&modelManager](bool paused) {
        modelManager->set_pause_auto_load(paused);
    };
    bridgeCb.onSessionCleared = [&coordinator](const std::string&) {
        coordinator->clear_cache();
    };
    bridgeCb.onTranslationSubmit = [&](const std::string& hostTaskId, std::uint64_t contentGen,
                                       const std::string& sourceText,
                                       const std::string& sourceLanguage,
                                       const std::string& targetLanguage, bool splitRetranslate,
                                       std::vector<st::domain::TranslatedChunkRecord> priorChunks) {
        auto sink = std::make_shared<UiResultSink>(messageWindow, uiBridge, exiting, sourceText,
                                                   contentGen);
        const auto gen = ++desktopReqGen;
        const auto res = coordinator->submit_desktop(
            hostTaskId, st::domain::RequestSource::MainWindow, gen, sourceText, targetLanguage,
            sink, {}, splitRetranslate, sourceLanguage, std::move(priorChunks));
        if (!res.has_value() && uiBridge) {
            uiBridge->OnTranslationFailed(
                hostTaskId, contentGen, std::string(st::domain::to_string(res.error().code)),
                res.error().safeMessage, res.error().retryable);
        }
    };
    bridgeCb.onTranslationCancel = [&coordinator](const std::string& reqId) {
        coordinator->cancel(reqId);
    };
    bridgeCb.onCaptureScreenshot = [&messageWindow, &startScreenshotCapture]() {
        messageWindow.PostInvoke([&startScreenshotCapture]() { startScreenshotCapture(); });
    };
    bridgeCb.onModelOpenDirectory = [&uiBridge](const std::string&) {
        if (uiBridge && !uiBridge->modelView().resolvedDirectory.empty()) {
            (void)ModelCatalog::OpenDirectoryInExplorer(
                Utf8ToWide(uiBridge->modelView().resolvedDirectory));
        }
    };
    bridgeCb.onModelValidate = [&](const std::string& reqId, const std::string& fileName,
                                   const std::string& directory) {
        if (!uiBridge) return;
        const auto& ms = uiBridge->settings().model;
        const std::string targetFile = fileName.empty() ? ms.fileName : fileName;
        std::filesystem::path dir;
        if (!directory.empty()) {
            dir = Utf8ToWide(directory);
        } else {
            const auto mode = (ms.locationMode == st::domain::LocationMode::CustomDirectory)
                                  ? ModelLocationMode::CustomDirectory
                                  : ModelLocationMode::ApplicationDirectory;
            dir = ModelCatalog::ResolveDirectory(mode, Utf8ToWide(ms.customDirectory), false);
        }
        const auto cand = modelCatalog.ValidateCandidate(dir, Utf8ToWide(targetFile));
        if (!cand.readable || !cand.ggufHeaderValid) {
            uiBridge->SendModelValidateResult(reqId, targetFile, false, cand.verificationLevel,
                                              "model_invalid",
                                              "模型文件校验未通过（" + targetFile + "），请确认文件完整且可读。");
            uiBridge->SendOperationFailed(reqId, "model_invalid",
                                          "模型文件校验未通过（" + targetFile + "），请确认文件完整且可读。");
        } else {
            uiBridge->SendModelValidateResult(reqId, targetFile, true, cand.verificationLevel);
            uiBridge->SetModelView(BuildModelUiView(modelCatalog, ms, modelManager->status(),
                                                    llamaBackend->is_cpu_fallback_active()));
            uiBridge->SendSnapshot(reqId);
        }
    };
    bridgeCb.onModelRestoreDefault = [&](const std::string& reqId) {
        if (!uiBridge) return;
        st::domain::log_audit("model", "restore_default", "Restoring default 1.8B model configuration");
        auto next = uiBridge->settings();
        next.model.locationMode = st::domain::LocationMode::ApplicationDirectory;
        next.model.customDirectory.clear();
        next.model.fileName = "Hy-MT3-1.8B-Q8_0.gguf";
        (void)settingsStore.save(next);
        uiBridge->SetSettings(next);
        lastAppliedModelSettings = next.model;
        ++configGen;
        const auto snap = BuildSnapshotFromScan(modelCatalog, next.model, configGen);
        (void)modelManager->begin_model_switch(snap, false);
        uiBridge->SetModelView(BuildModelUiView(modelCatalog, next.model, modelManager->status(),
                                                 llamaBackend->is_cpu_fallback_active()));
        syncLocalApiServer(next, false);
        uiBridge->SendSnapshot(reqId);
    };
    bridgeCb.onModelRestorePrevious = [&](const std::string& reqId) {
        st::domain::log_audit("model", "restore_previous", "Restoring previous valid model snapshot");
        const auto res = modelManager->restore_last_successful_model(false);
        if (!res.has_value() && uiBridge) {
            uiBridge->SendOperationFailed(reqId, std::string(st::domain::to_string(res.error().code)),
                                          res.error().safeMessage);
            return;
        }
        if (uiBridge) {
            const auto st = modelManager->status();
            auto next = uiBridge->settings();
            next.model.locationMode = st.activeSnapshot.locationMode;
            if (next.model.locationMode == st::domain::LocationMode::CustomDirectory) {
                next.model.customDirectory = st.activeSnapshot.resolvedDirectory;
            } else {
                next.model.customDirectory.clear();
            }
            next.model.fileName = st.activeSnapshot.fileName;
            (void)settingsStore.save(next);
            uiBridge->SetSettings(next);
            lastAppliedModelSettings = next.model;
            uiBridge->SetModelView(BuildModelUiView(modelCatalog, next.model, st,
                                                    llamaBackend->is_cpu_fallback_active()));
            syncLocalApiServer(next, false);
            uiBridge->SendSnapshot(reqId);
        }
    };
    bridgeCb.onModelCancelSwitch = [&](const std::string& reqId) {
        modelManager->cancel_pending_switch();
        if (uiBridge) {
            const auto st = modelManager->status();
            auto next = uiBridge->settings();
            if (!st.activeSnapshot.fileName.empty()) {
                next.model.locationMode = st.activeSnapshot.locationMode;
                if (next.model.locationMode == st::domain::LocationMode::CustomDirectory) {
                    next.model.customDirectory = st.activeSnapshot.resolvedDirectory;
                } else {
                    next.model.customDirectory.clear();
                }
                next.model.fileName = st.activeSnapshot.fileName;
                if (settingsStore.save(next).has_value()) {
                    uiBridge->SetSettings(next);
                    lastAppliedModelSettings = next.model;
                }
            }
            uiBridge->SetModelView(BuildModelUiView(modelCatalog, next.model, st,
                                                    llamaBackend->is_cpu_fallback_active()));
            uiBridge->SendSnapshot(reqId);
        }
    };
    bridgeCb.onStartupRepair = [&startupReg]()
        -> st::domain::Outcome<st::domain::StartupRegistrationState> {
        const auto res = startupReg.SetEnabled(true);
        if (!res.errorCode.empty()) {
            st::domain::log_error("startup", "repair_failed", res.errorMessage,
                                  "startup_registration_failed");
            return st::domain::Outcome<st::domain::StartupRegistrationState>::fail(
                st::domain::DomainError{
                    st::domain::ErrorCode::StartupRegistrationFailed, "startup", true,
                    res.errorMessage});
        }
        st::domain::log_audit("startup", "repaired", "Repaired Windows startup shortcut");
        st::domain::StartupRegistrationState state;
        state.enabled = res.registered && !res.stalePath;
        state.stalePath = res.stalePath;
        state.targetPath = WideToUtf8(res.targetPath.wstring());
        return st::domain::Outcome<st::domain::StartupRegistrationState>::ok(std::move(state));
    };
    bridgeCb.onApiCopyKey = [&]() -> st::domain::Outcome<void> {
        ensureApiKeyLoaded();
        if (localApiKey.empty()) {
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::InvalidArgument, "api_key.empty", false,
                "本地 API 密钥尚未就绪。"});
        }
        const auto res = CopyUtf8ToClipboard(messageWindow.hwnd(), localApiKey);
        if (res.has_value()) {
            st::domain::log_audit("security", "api_key_copied", "Copied local API key to clipboard");
        }
        return res;
    };
    bridgeCb.onApiRotateKey = [&]() -> st::domain::Outcome<std::string> {
        const auto rot =
            DpapiSecretStore::rotate_api_key(DpapiSecretStore::default_api_key_path());
        if (rot.has_value()) {
            st::domain::log_audit("security", "api_key_rotated", "Rotated local API key");
            localApiKey = rot.value();
            syncLocalApiServer(uiBridge->settings(), false);
            return st::domain::Outcome<std::string>::ok(
                DpapiSecretStore::mask_api_key(localApiKey));
        }
        st::domain::log_error("security", "api_key_rotate_failed", rot.error().safeMessage,
                              std::string(st::domain::to_string(rot.error().code)));
        return st::domain::Outcome<std::string>::fail(rot.error());
    };
    bridgeCb.onOpenLogDirectory = [logDir]() {
        std::error_code ec;
        std::filesystem::create_directories(logDir, ec);
        ::ShellExecuteW(nullptr, L"open", logDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };
    bridgeCb.onCleanupLogs = [&fileLogger, &uiBridge, &webViewHost](const std::string& reqId) {
        const std::size_t removed = fileLogger->cleanup_expired_logs();
        st::domain::log_audit("logging", "manual_cleanup",
                              "Manual log cleanup removed " + std::to_string(removed) + " file(s)");
        if (uiBridge && (webViewHost.state() == UiHostState::Visible ||
                         webViewHost.state() == UiHostState::LoadingWeb)) {
            uiBridge->SendSnapshot(reqId);
        }
    };
    bridgeCb.onRunOcrSelfTest = [&ocrManager, &uiBridge, &webViewHost, &messageWindow, &exiting](
                                    const std::string& reqId) {
        if (!uiBridge || exiting.load()) {
            return;
        }
        auto health = uiBridge->ocrHealth();
        if (health.ocrSelfTestRunning) {
            return;
        }
        health.ocrSelfTestRunning = true;
        uiBridge->SetOcrHealth(std::move(health));
        uiBridge->SendDiagnosticsDelta(reqId);

        std::thread([ocrManager, &uiBridge, &webViewHost, &messageWindow, &exiting, reqId]() {
            const auto region = SynthesizeOcrSelfTestImage();
            std::stop_source stopSrc;
            const std::uint64_t gen = ocrManager->next_generation();
            const auto ocrRes = ocrManager->recognize(gen, region, stopSrc.get_token());

            bool ok = false;
            std::string errMsg;
            std::string detail;
            if (ocrRes.has_value()) {
                const auto& outcome = ocrRes.value();
                // Always release preload without waking/keeping the LLM loaded.
                ocrManager->release_preload(outcome.preloadToken, false);
                const std::string text = outcome.result.joined_text();
                if (!text.empty()) {
                    ok = true;
                    detail = "OCR self-test succeeded (lines=" +
                             std::to_string(outcome.result.lines.size()) +
                             ", elapsedMs=" + std::to_string(outcome.result.elapsedMs) + ")";
                } else {
                    errMsg = "OCR 自检未识别到测试文字";
                }
            } else {
                errMsg = ocrRes.error().safeMessage.empty()
                             ? "OCR 引擎启动或识别失败"
                             : ocrRes.error().safeMessage;
            }

            if (ok) {
                st::domain::log_info("ocr", "self_test_ok", detail);
            } else {
                st::domain::log_error("ocr", "self_test_failed", errMsg, "ocr_failed");
            }

            const std::string nowIso = CurrentIsoUtc();
            messageWindow.PostInvoke([&uiBridge, &webViewHost, &exiting, reqId, ok, errMsg, nowIso]() {
                if (exiting.load() || !uiBridge) {
                    return;
                }
                auto h = uiBridge->ocrHealth();
                h.ocrSelfTestRunning = false;
                if (ok) {
                    h.ocrStatus = "last_ok";
                    h.ocrLastError.clear();
                    h.ocrLastSuccessAtIso = nowIso;
                } else {
                    h.ocrStatus = "start_failed";
                    h.ocrLastError = errMsg;
                    h.ocrLastErrorAtIso = nowIso;
                }
                uiBridge->SetOcrHealth(std::move(h));
                if (webViewHost.state() == UiHostState::Visible ||
                    webViewHost.state() == UiHostState::LoadingWeb) {
                    uiBridge->SendDiagnosticsDelta(reqId, true);
                }
            });
        }).detach();
    };

    uiBridge = std::make_unique<UiBridge>(settingsStore, diagnostics, std::move(bridgeCb));
    uiBridge->SetSettings(currentSettings);
    if (initialSettingsWarning.has_value()) {
        uiBridge->SetSettingsWarning(std::move(initialSettingsWarning));
    }
    {
        const auto sysVis = QuerySystemVisualState();
        uiBridge->SetSystemFlags(sysVis.accentHex, sysVis.reduceMotion, sysVis.highContrast);
    }
    {
        BuildMetadataView meta;
#ifdef ST_BUILD_GIT_COMMIT
        meta.buildCommit = ST_BUILD_GIT_COMMIT;
#endif
#ifdef ST_BUILD_GIT_DIRTY
        meta.buildDirty = (ST_BUILD_GIT_DIRTY != 0);
#endif
#ifdef ST_BUILD_TIMESTAMP_UTC
        meta.buildTimestampUtc = ST_BUILD_TIMESTAMP_UTC;
#endif
        meta.webBuildId = ComputeWebBuildId();
        uiBridge->SetBuildMetadata(std::move(meta));
    }
    {
        const auto ocrDir = GetExecutableDirectory() / L"runtime" / L"ocr";
        std::error_code ocrEc;
        std::vector<std::string> missing;
        for (const wchar_t* name : {
                 L"OcrWorker.exe",
                 L"onnxruntime.dll",
                 L"PP-OCRv6_det_small.onnx",
                 L"PP-OCRv6_rec_small.onnx",
             }) {
            if (!std::filesystem::exists(ocrDir / name, ocrEc)) {
                missing.push_back(WideToUtf8(name));
            }
        }
        OcrHealthView health;
        health.ocrAvailable = missing.empty();
        if (missing.empty()) {
            health.ocrStatus = "assets_ready";
        } else {
            health.ocrStatus = "assets_missing";
            std::string joined;
            for (const auto& f : missing) {
                if (!joined.empty()) joined += ", ";
                joined += f;
            }
            health.ocrLastError = "缺少文件: " + joined;
            health.ocrLastErrorAtIso = CurrentIsoUtc();
            st::domain::log_warn("ocr", "assets_missing", health.ocrLastError, "ocr_missing");
        }
        uiBridge->SetOcrHealth(std::move(health));
    }
    {
        const auto sr = startupReg.QueryStatus();
        st::domain::StartupRegistrationState stState;
        stState.enabled = sr.registered;
        stState.stalePath = sr.stalePath;
        stState.targetPath = WideToUtf8(sr.targetPath.wstring());
        uiBridge->SetStartupStatus(stState);
    }
    uiBridge->SetModelView(
        BuildModelUiView(modelCatalog, currentSettings.model, modelManager->status(),
                         llamaBackend->is_cpu_fallback_active()));
    syncLocalApiServer(currentSettings, currentSettings.localApi.enabled);

    modelManager->set_state_listener([&](const st::application::ModelManagerStatus& mgrStatus) {
        if (exiting.load()) {
            return;
        }
        messageWindow.PostInvoke([&, mgrStatus]() {
            if (exiting.load() || !uiBridge) {
                return;
            }
            // C02: zero disk scans on steady-state model state transitions; push lightweight delta.
            uiBridge->SetModelView(
                BuildModelUiViewFromScan(getCachedScan(), uiBridge->settings().model, mgrStatus,
                                         llamaBackend->is_cpu_fallback_active()));
            syncLocalApiServer(uiBridge->settings(), false);
            if (webViewHost.state() == UiHostState::Visible ||
                webViewHost.state() == UiHostState::LoadingWeb) {
                uiBridge->SendModelDelta("model-state");
                uiBridge->SendLocalApiDelta("api-state");
            }
            if (mgrStatus.state == st::domain::ModelState::Unloaded &&
                webViewHost.state() == UiHostState::Absent) {
                TrimHostWorkingSet();
            }
        });
    });

    MessageWindow::Callbacks msgCb;
    msgCb.onTrayMessage = [&](WPARAM wParam, LPARAM lParam) {
        bool openMain = false;
        const auto menuState = BuildTrayMenuState(
            uiBridge->settings(), uiBridge->modelView(), modelManager->status(), hotkeyManager);
        if (trayIcon.HandleTrayMessage(wParam, lParam, menuState, openMain) && openMain) {
            uiBridge->SetRoute("translator");
            if (webViewHost.state() == UiHostState::Visible ||
                webViewHost.state() == UiHostState::LoadingWeb) {
                webViewHost.ShowMainWindow(ToWindowAppearance(uiBridge->settings().window),
                                           "translator");
                uiBridge->SendNavigate("translator");
            } else {
                webViewHost.ShowMainWindow(ToWindowAppearance(uiBridge->settings().window),
                                           "translator");
            }
        }
    };
    msgCb.onCommand = [&](UINT cmdId) {
        auto s = uiBridge->settings();
        bool settingsUpdated = false;
        switch (static_cast<TrayCommandId>(cmdId)) {
            case TrayCommandId::OpenMainWindow:
                uiBridge->SetRoute("translator");
                if (webViewHost.state() == UiHostState::Visible ||
                    webViewHost.state() == UiHostState::LoadingWeb) {
                    webViewHost.ShowMainWindow(ToWindowAppearance(s.window), "translator");
                    uiBridge->SendNavigate("translator");
                } else {
                    webViewHost.ShowMainWindow(ToWindowAppearance(s.window), "translator");
                }
                return;
            case TrayCommandId::CaptureScreenshot:
                messageWindow.PostInvokeDelayed(150, [&startScreenshotCapture]() {
                    startScreenshotCapture();
                });
                return;
            case TrayCommandId::OpenModelSettings:
                uiBridge->SetRoute("settings", "model");
                if (webViewHost.state() == UiHostState::Visible ||
                    webViewHost.state() == UiHostState::LoadingWeb) {
                    webViewHost.ShowMainWindow(ToWindowAppearance(s.window), "settings");
                    uiBridge->SendNavigate("settings", "model");
                } else {
                    webViewHost.ShowMainWindow(ToWindowAppearance(s.window), "settings");
                }
                return;
            case TrayCommandId::LoadModelNow:
                (void)modelManager->load_now();
                return;
            case TrayCommandId::UnloadModel:
                (void)modelManager->unload_now(false);
                return;
            case TrayCommandId::ToggleKeepLoaded: {
                const auto st = modelManager->status();
                modelManager->set_hold_loaded(!st.holdLoaded);
                return;
            }
            case TrayCommandId::TogglePauseAutoLoad: {
                const auto st = modelManager->status();
                modelManager->set_pause_auto_load(!st.pauseAutoLoad);
                return;
            }
            case TrayCommandId::ToggleDragTranslate:
                s.selection.dragToTranslate = !s.selection.dragToTranslate;
                settingsUpdated = true;
                break;
            case TrayCommandId::ToggleHoverTranslate:
                s.selection.hoverToTranslate = !s.selection.hoverToTranslate;
                settingsUpdated = true;
                break;
            case TrayCommandId::ToggleLocalApi:
                s.localApi.enabled = !s.localApi.enabled;
                settingsUpdated = true;
                break;
            case TrayCommandId::ExitApp:
                webViewHost.RequestExit();
                return;
            default:
                return;
        }
        if (settingsUpdated) {
            auto saveRes = settingsStore.save(s);
            if (!saveRes.has_value()) {
                diagnostics.push(st::domain::DiagnosticEntry{
                    0, st::domain::DiagnosticLevel::Error, "settings",
                    saveRes.error().code, saveRes.error().safeMessage});
                st::domain::log_error("settings", "tray_save_failed", saveRes.error().safeMessage,
                                      std::string(st::domain::to_string(saveRes.error().code)));
                if (webViewHost.state() == UiHostState::Visible ||
                    webViewHost.state() == UiHostState::LoadingWeb) {
                    uiBridge->SendOperationFailed("tray-sync", "settings_save_failed",
                                                  "设置未保存，已保留原设置。");
                    uiBridge->SendSnapshot("tray-sync");
                }
                return;
            }
            uiBridge->SetSettings(s);
            modelManager->update_settings(s);
            ocrManager->update_settings(s);
            const bool needRestart = (s.localApi.enabled != localApiServer.is_listening()) ||
                                     (s.localApi.enabled && s.localApi.port != localApiServer.port());
            syncLocalApiServer(s, needRestart);
            syncSelectionPipeline(s);
            if (webViewHost.state() == UiHostState::Visible ||
                webViewHost.state() == UiHostState::LoadingWeb) {
                uiBridge->SendSnapshot("tray-sync");
            }
        }
    };
    msgCb.onTaskbarCreated = [&trayIcon]() { trayIcon.ReRegister(); };
    msgCb.onShowIntent = [&]() {
        if (!exiting.load()) {
            webViewHost.ShowMainWindow(ToWindowAppearance(uiBridge->settings().window),
                                       "translator");
        }
    };
    msgCb.onEndSession = [&]() { beginGlobalExit(); };
    msgCb.onHotkey = [&](int hkId) {
        if (hotkeyManager.IsCaptureHotkey(hkId)) {
            startScreenshotCapture();
        }
    };
    auto refreshSystemVisualFlags = [&]() {
        if (!uiBridge) {
            return;
        }
        const auto sysVis = QuerySystemVisualState();
        uiBridge->SetSystemFlags(sysVis.accentHex, sysVis.reduceMotion, sysVis.highContrast);
        if (webViewHost.state() == UiHostState::Visible ||
            webViewHost.state() == UiHostState::LoadingWeb) {
            webViewHost.UpdateAppearance(ToWindowAppearance(uiBridge->settings().window));
            uiBridge->SendSnapshot("system-visual-sync");
        }
    };

    msgCb.onSettingChange = [&](const wchar_t*) { refreshSystemVisualFlags(); };
    msgCb.onAccentColorChanged = [&]() { refreshSystemVisualFlags(); };
    msgCb.onSessionLockChanged = [&](bool locked) {
        if (exiting.load()) {
            return;
        }
        if (locked) {
            // A05: pause selection, close ALL native cards (including pinned), cancel desktop
            // tasks (leaving LocalApi untouched), clear cache & bump content generation.
            st::domain::log_audit("security", "session_locked_clear",
                                  "Session locked: closed all cards, cleared translation cache and draft");
            selectionMonitor.Stop();
            uiaTextSource.InvalidateGeneration(selectionMonitor.InvalidateGeneration());
            surfaceManager.CloseAllCards();
            coordinator->cancel_by_source(st::domain::RequestSource::MainWindow);
            coordinator->cancel_by_source(st::domain::RequestSource::DragSelection);
            coordinator->cancel_by_source(st::domain::RequestSource::HoverSelection);
            coordinator->cancel_by_source(st::domain::RequestSource::ScreenshotOcr);
            coordinator->clear_cache();
            if (uiBridge) {
                uiBridge->ClearSession("session-lock", false);
                if (webViewHost.state() == UiHostState::Visible ||
                    webViewHost.state() == UiHostState::LoadingWeb) {
                    uiBridge->SendSnapshot("session-lock");
                }
            }
        } else if (uiBridge) {
            syncSelectionPipeline(uiBridge->settings());
        }
    };
    msgCb.onPowerStateChanged = [&](bool suspending) {
        if (exiting.load()) {
            return;
        }
        if (suspending) {
            // §5.2: stop idle model and OCR before sleep
            st::domain::log_info("power", "suspending",
                                 "System suspending: unloading idle model and flushing logs");
            if (modelManager->state() == st::domain::ModelState::Ready) {
                (void)modelManager->unload_now(false);
            }
            ocrManager->suspend();
            fileLogger->flush();
        } else if (uiBridge) {
            // Re-check state on resume without auto-loading model
            st::domain::log_info("power", "resumed", "System resumed from sleep");
            ocrManager->resume();
            syncSelectionPipeline(uiBridge->settings());
        }
    };

    if (!messageWindow.Create(hInstance, std::move(msgCb))) {
        modelManager->shutdown();
        ::CoUninitialize();
        return 1;
    }

    HICON trayHIcon = static_cast<HICON>(::LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_TRAY_ICON), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (!trayHIcon) {
        trayHIcon = static_cast<HICON>(::LoadImageW(
            hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    }
    trayIcon.Register(messageWindow.hwnd(), MessageWindow::kTrayCallbackMsg, trayHIcon);

    SurfaceManagerCallbacks surfCb;
    surfCb.onCopyText = [&messageWindow](const std::string& utf8) -> bool {
        return CopyUtf8ToClipboard(messageWindow.hwnd(), utf8).has_value();
    };
    surfCb.onOpenInMainWindow = [&](const st::platform::windows::ui::CardTransferPayload& p) {
        if (uiBridge) {
            st::adapters::ui_bridge::CardTransferPayload bridgePayload;
            bridgePayload.requestId = p.requestId;
            bridgePayload.sourceUtf8 = p.sourceUtf8;
            bridgePayload.translatedUtf8 = p.translatedUtf8;
            bridgePayload.sourceLang = p.sourceLang;
            bridgePayload.targetLang = p.targetLang;
            bridgePayload.status = p.status;
            bridgePayload.finishReason = p.finishReason;
            bridgePayload.lowConfidenceOcr = p.lowConfidenceOcr;
            bridgePayload.truncated = p.truncated;
            uiBridge->LoadCardTransfer(bridgePayload);
            uiBridge->SetRoute("translator");
            if (webViewHost.state() == UiHostState::Visible ||
                webViewHost.state() == UiHostState::LoadingWeb) {
                webViewHost.ShowMainWindow(ToWindowAppearance(uiBridge->settings().window),
                                           "translator");
                uiBridge->SendNavigate("translator");
                uiBridge->SendSnapshot("card-transfer");
            } else {
                webViewHost.ShowMainWindow(ToWindowAppearance(uiBridge->settings().window),
                                           "translator");
            }
        }
    };
    surfCb.onCancelRequest = [&coordinator, &cancelOcrRequest](const std::string& reqId) {
        coordinator->cancel(reqId);
        cancelOcrRequest(reqId);
    };
    surfCb.onCardUserDismissed = [&uiaTextSource]() {
        uiaTextSource.ClearDedupe();
    };
    surfCb.onUnpinnedCardStateChanged = [&](bool hasUnpinned) {
        if (exiting.load() || hasUnpinned == hasUnpinnedCards) {
            return;
        }
        hasUnpinnedCards = hasUnpinned;
        if (uiBridge) {
            const auto s = uiBridge->settings();
            if (!s.selection.dragToTranslate && !s.selection.hoverToTranslate) {
                syncSelectionPipeline(s);
            }
        }
    };
    surfaceManager.Initialize(hInstance, messageWindow.hwnd(), std::move(surfCb));
    syncSelectionPipeline(currentSettings);
    {
        UINT hkMods = 0, hkVk = 0;
        HotkeyStatusUiView hks;
        hks.requestedHotkey =
            WideToUtf8(FormatHotkeyLabel(currentSettings.screenshot.hotkeyModifiers,
                                         currentSettings.screenshot.hotkeyVirtualKey));
        if (HotkeyManager::Parse(currentSettings.screenshot.hotkeyModifiers,
                                 currentSettings.screenshot.hotkeyVirtualKey, hkMods, hkVk)) {
            if (!hotkeyManager.Apply(messageWindow.hwnd(), hkMods, hkVk)) {
                st::domain::log_warn("hotkey", "register_conflict",
                                     "Initial global hotkey registration conflict",
                                     "hotkey_conflict");
                hks.lastError = "该组合已被其他程序占用，原快捷键仍可用。";
            } else {
                hks.registered = true;
                hks.effectiveHotkey = WideToUtf8(hotkeyManager.FormatActiveHotkey());
            }
        }
        uiBridge->SetHotkeyStatus(std::move(hks));
        SyncTrayTooltip(trayIcon, currentSettings, hotkeyManager);
    }

    std::optional<std::wstring> devUrl;
#ifdef _DEBUG
    devUrl = opts.uiDevUrl;
#endif

    UiHostState prevHostState = UiHostState::Absent;
    WebViewHostCallbacks hostCb;
    hostCb.onWebMessage = [&uiBridge](std::uint64_t gen, const std::string& jsonUtf8) {
        uiBridge->HandleIncomingJson(gen, jsonUtf8);
    };
    hostCb.onCloseToExitRequested = [&beginGlobalExit]() { beginGlobalExit(); };
    hostCb.onFirstMinimizeToTray = [&trayIcon]() {
        trayIcon.ShowInfoNotification(L"截屏翻译仍在后台运行",
                                      L"点击系统托盘图标可重新打开主窗口。");
    };
    hostCb.onDiagnosticEvent = [&diagnostics](const std::string& code, const std::string& detail) {
        diagnostics.push(st::domain::DiagnosticEntry{
            0, st::domain::DiagnosticLevel::Info, code,
            st::domain::ErrorCode::None, detail});
        st::domain::log_info(code, "host_event", detail);
    };
    hostCb.onStateChanged = [&](UiHostState newState) {
        if (newState == UiHostState::LoadingWeb) {
            uiBridge->SetUiGeneration(webViewHost.uiGeneration());
        } else if (newState == UiHostState::Absent &&
                   prevHostState != UiHostState::Absent &&
                   !exiting.load()) {
            // Main window hidden to tray and WebView2 exited: release idle model (0 VRAM)
            // while respecting holdLoaded and never interrupting active/queued tasks.
            modelManager->unload_if_idle();
            TrimHostWorkingSet();
        }
        prevHostState = newState;
    };
    hostCb.shouldExitOnClose = [&uiBridge]() {
        return uiBridge->settings().window.closeAction == st::domain::CloseAction::Exit;
    };

    webViewHost.Initialize(hInstance, messageWindow.hwnd(), std::move(devUrl), std::move(hostCb));

    // Normal launch shows MainWindow; --background --autostart stays headless in tray (§9.10).
    if (!opts.background && !opts.autostart) {
        webViewHost.ShowMainWindow(ToWindowAppearance(uiBridge->settings().window), "translator");
    } else {
        TrimHostWorkingSet();
    }

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    modelManager->shutdown();
    if (trayHIcon) {
        ::DestroyIcon(trayHIcon);
    }
    ::CoUninitialize();
    return static_cast<int>(msg.wParam);
}
