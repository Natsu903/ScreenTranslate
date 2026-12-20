#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <wil/com.h>

#include <functional>
#include <string>

namespace st::platform::windows::ui {

enum class ThemeMode {
    System,
    Light,
    Dark,
};

enum class MaterialMode {
    Auto,
    Solid,
};

struct MainWindowAppearance {
    ThemeMode theme = ThemeMode::System;
    MaterialMode material = MaterialMode::Auto;
    bool reduceMotion = false;
};

struct MainWindowCallbacks {
    std::function<void(RECT webViewBoundsPx)> onBoundsChanged;
    std::function<void()> onMinimizeRequested;
    std::function<void()> onCloseRequested;
    std::function<void()> onInstallWebView2Clicked;
    std::function<void()> onRetryUiClicked;
    std::function<void()> onDestroyed;
};

/// Native Win32/DComp/DirectWrite main window shell:
/// - Per-Monitor V2 DPI aware (default 880x560 DIP, min 560x420 DIP)
/// - Windows 11 Mica (DWMSBT_MAINWINDOW) + dark mode + solid fallback
/// - WM_NCCALCSIZE + DwmExtendFrameIntoClientArea + native Snap Layouts
/// - 40 DIP DirectWrite titlebar
/// - DirectComposition static skeleton with 150ms fade-out on ui.ready
/// - Native fallback banner when WebView2 runtime is missing or failed
class MainWindow {
public:
    static constexpr int kDefaultWidthDip = 880;
    static constexpr int kDefaultHeightDip = 560;
    static constexpr int kMinWidthDip = 560;
    static constexpr int kMinHeightDip = 420;
    static constexpr int kTitleBarHeightDip = 40;
    static constexpr UINT kSkeletonFadeTimerId = 1001;

    MainWindow() = default;
    ~MainWindow();

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool Create(HINSTANCE hInstance, const MainWindowAppearance& appearance,
                MainWindowCallbacks callbacks);
    void Destroy();

    void ShowAndActivate();
    void Hide();

    void SetAppearance(const MainWindowAppearance& appearance);
    void BeginSkeletonFadeOut();
    void ShowFallbackError(const std::wstring& title, const std::wstring& message,
                           bool showInstallButton, bool showRetryButton);
    void ClearFallbackError();

    HWND hwnd() const noexcept { return hwnd_; }
    UINT dpi() const noexcept { return dpi_; }
    bool isMicaActive() const noexcept { return micaActive_; }
    bool isDarkMode() const noexcept { return effectiveDark_; }
    RECT GetWebViewBoundsPx() const;

    int DipToPx(int dip) const noexcept;
    float DipToPxF(float dip) const noexcept;

    static bool IsSystemDarkMode();
    static bool IsHighContrastActive();

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void UpdateThemeAndBackdrop();
    bool EnsureGraphicsDevices();
    void EnsureTitlebarIconBitmap();
    void ReleaseGraphicsDevices();
    void RenderSkeletonAndTitlebar();
    void UpdateDCompLayout();
    void LayoutFallbackButtons();

    HWND hwnd_ = nullptr;
    HINSTANCE hInstance_ = nullptr;
    UINT dpi_ = 96;
    MainWindowAppearance appearance_;
    MainWindowCallbacks callbacks_;

    bool effectiveDark_ = false;
    bool micaActive_ = false;
    bool highContrast_ = false;
    bool skeletonVisible_ = true;
    bool hasFallbackError_ = false;
    std::wstring fallbackTitle_;
    std::wstring fallbackMessage_;
    HWND installBtnHwnd_ = nullptr;
    HWND retryBtnHwnd_ = nullptr;

    wil::com_ptr<ID3D11Device> d3dDevice_;
    wil::com_ptr<ID2D1Device> d2dDevice_;
    wil::com_ptr<ID2D1DeviceContext> d2dContext_;
    wil::com_ptr<IDCompositionDevice> dcompDevice_;
    wil::com_ptr<IDCompositionTarget> dcompTarget_;
    wil::com_ptr<IDCompositionVisual> rootVisual_;
    wil::com_ptr<IDCompositionVisual> titlebarVisual_;
    wil::com_ptr<IDCompositionVisual> skeletonVisual_;
    wil::com_ptr<IDCompositionSurface> titlebarSurface_;
    wil::com_ptr<IDCompositionSurface> skeletonSurface_;
    wil::com_ptr<ID2D1Bitmap> titlebarIconBitmap_;
    wil::com_ptr<IDWriteFactory> dwriteFactory_;
};

}  // namespace st::platform::windows::ui
