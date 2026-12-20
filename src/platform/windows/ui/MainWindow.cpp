#include "MainWindow.hpp"

#include <dwmapi.h>
#include <dxgi1_2.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>

#include "DesignTokens.generated.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMSBT_NONE
#define DWMSBT_NONE 1
#endif
#ifndef DWMSBT_MAINWINDOW
#define DWMSBT_MAINWINDOW 2
#endif

namespace st::platform::windows::ui {

namespace {

constexpr const wchar_t* kMainWindowClass = L"ScreenTranslate_MainWindow_v1";
constexpr int kInstallBtnId = 5001;
constexpr int kRetryBtnId = 5002;

const screentranslate::tokens::ColorPalette& PaletteFor(bool dark) {
    return dark ? screentranslate::tokens::DarkColors : screentranslate::tokens::LightColors;
}

D2D1_COLOR_F ToD2D(const screentranslate::tokens::ColorRgba& c) {
    return D2D1::ColorF(c.r, c.g, c.b, c.a);
}

D2D1_COLOR_F ArgbToColorF(uint32_t argb) {
    const float a = static_cast<float>((argb >> 24) & 0xFF) / 255.0f;
    const float r = static_cast<float>((argb >> 16) & 0xFF) / 255.0f;
    const float g = static_cast<float>((argb >> 8) & 0xFF) / 255.0f;
    const float b = static_cast<float>(argb & 0xFF) / 255.0f;
    return D2D1::ColorF(r, g, b, a);
}

D2D1_COLOR_F FallbackBgColor(bool dark) {
    return ToD2D(PaletteFor(dark).bgFallback);
}

D2D1_COLOR_F CardSurfaceColor(bool dark) {
    return ToD2D(PaletteFor(dark).surfaceCard);
}

D2D1_COLOR_F SubtleStrokeColor(bool dark) {
    return ToD2D(PaletteFor(dark).strokeSubtle);
}

D2D1_COLOR_F PrimaryTextColor(bool dark) {
    return ToD2D(PaletteFor(dark).textPrimary);
}

D2D1_COLOR_F SecondaryTextColor(bool dark) {
    return ToD2D(PaletteFor(dark).textSecondary);
}

D2D1_COLOR_F SkeletonBlockColor(bool dark) {
    return ArgbToColorF(dark ? 0x14FFFFFFU : 0x0F0F172AU);
}

}  // namespace

MainWindow::~MainWindow() {
    Destroy();
}

int MainWindow::DipToPx(int dip) const noexcept {
    return ::MulDiv(dip, static_cast<int>(dpi_), 96);
}

float MainWindow::DipToPxF(float dip) const noexcept {
    return dip * static_cast<float>(dpi_) / 96.0f;
}

bool MainWindow::IsSystemDarkMode() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    const LSTATUS status = ::RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &size);
    if (status == ERROR_SUCCESS) {
        return value == 0;
    }
    return false;
}

bool MainWindow::IsHighContrastActive() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
        return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return false;
}

bool MainWindow::Create(HINSTANCE hInstance, const MainWindowAppearance& appearance,
                        MainWindowCallbacks callbacks) {
    if (hwnd_) {
        return true;
    }

    hInstance_ = hInstance ? hInstance : ::GetModuleHandleW(nullptr);
    appearance_ = appearance;
    callbacks_ = std::move(callbacks);
    skeletonVisible_ = true;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &MainWindow::WindowProc;
    wc.hInstance = hInstance_;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = static_cast<HICON>(::LoadImageW(
        hInstance_, MAKEINTRESOURCEW(101), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    if (!wc.hIcon) {
        wc.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
    }
    wc.hIconSm = static_cast<HICON>(::LoadImageW(
        hInstance_, MAKEINTRESOURCEW(101), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    wc.lpszClassName = kMainWindowClass;

    if (!::RegisterClassExW(&wc)) {
        if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
    }

    // Determine DPI on primary monitor for initial sizing.
    POINT pt{0, 0};
    HMONITOR mon = ::MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    UINT dpiX = 96;
    UINT dpiY = 96;
    if (HDC screenDc = ::GetDC(nullptr)) {
        dpiX = static_cast<UINT>(::GetDeviceCaps(screenDc, LOGPIXELSX));
        ::ReleaseDC(nullptr, screenDc);
    }
    (void)mon;
    (void)dpiY;
    dpi_ = dpiX ? dpiX : 96;

    const int widthPx = DipToPx(kDefaultWidthDip);
    const int heightPx = DipToPx(kDefaultHeightDip);

    RECT workArea{};
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int x = workArea.left + ((workArea.right - workArea.left) - widthPx) / 2;
    const int y = workArea.top + ((workArea.bottom - workArea.top) - heightPx) / 2;

    hwnd_ = ::CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP,
        kMainWindowClass,
        L"截屏翻译",
        WS_OVERLAPPEDWINDOW,
        x, y, widthPx, heightPx,
        nullptr,
        nullptr,
        hInstance_,
        this);

    if (!hwnd_) {
        return false;
    }

    dpi_ = ::GetDpiForWindow(hwnd_);
    UpdateThemeAndBackdrop();
    EnsureGraphicsDevices();
    UpdateDCompLayout();
    RenderSkeletonAndTitlebar();

    // Force WM_NCCALCSIZE recalculation after creation.
    ::SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                   SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    return true;
}

void MainWindow::Destroy() {
    if (installBtnHwnd_) {
        ::DestroyWindow(installBtnHwnd_);
        installBtnHwnd_ = nullptr;
    }
    if (retryBtnHwnd_) {
        ::DestroyWindow(retryBtnHwnd_);
        retryBtnHwnd_ = nullptr;
    }
    ReleaseGraphicsDevices();
    if (hwnd_) {
        ::DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void MainWindow::ShowAndActivate() {
    if (!hwnd_) {
        return;
    }
    if (::IsIconic(hwnd_)) {
        ::ShowWindow(hwnd_, SW_RESTORE);
    } else {
        ::ShowWindow(hwnd_, SW_SHOW);
    }
    ::SetForegroundWindow(hwnd_);
}

void MainWindow::Hide() {
    if (hwnd_) {
        ::ShowWindow(hwnd_, SW_HIDE);
    }
}

void MainWindow::SetAppearance(const MainWindowAppearance& appearance) {
    appearance_ = appearance;
    if (hwnd_) {
        UpdateThemeAndBackdrop();
        RenderSkeletonAndTitlebar();
    }
}

void MainWindow::UpdateThemeAndBackdrop() {
    if (!hwnd_) {
        return;
    }

    highContrast_ = IsHighContrastActive();
    if (appearance_.theme == ThemeMode::Dark) {
        effectiveDark_ = true;
    } else if (appearance_.theme == ThemeMode::Light) {
        effectiveDark_ = false;
    } else {
        effectiveDark_ = IsSystemDarkMode();
    }

    const BOOL darkAttr = effectiveDark_ ? TRUE : FALSE;
    ::DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkAttr, sizeof(darkAttr));

    micaActive_ = false;
    if (!highContrast_ && appearance_.material == MaterialMode::Auto) {
        const DWORD backdropType = DWMSBT_MAINWINDOW;
        if (SUCCEEDED(::DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdropType,
                                              sizeof(backdropType)))) {
            const MARGINS margins{-1, -1, -1, -1};
            if (SUCCEEDED(::DwmExtendFrameIntoClientArea(hwnd_, &margins))) {
                micaActive_ = true;
            }
        }
    }

    if (!micaActive_) {
        const DWORD backdropNone = DWMSBT_NONE;
        ::DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdropNone,
                                sizeof(backdropNone));
        const MARGINS margins{0, 0, DipToPx(kTitleBarHeightDip), 0};
        ::DwmExtendFrameIntoClientArea(hwnd_, &margins);
    }
}

RECT MainWindow::GetWebViewBoundsPx() const {
    RECT rc{};
    if (!hwnd_) {
        return rc;
    }
    ::GetClientRect(hwnd_, &rc);
    rc.top = std::min(rc.bottom, static_cast<LONG>(DipToPx(kTitleBarHeightDip)));
    return rc;
}

bool MainWindow::EnsureGraphicsDevices() {
    if (dcompDevice_ && d3dDevice_ && d2dContext_) {
        return true;
    }

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    if (FAILED(::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   featureLevels, ARRAYSIZE(featureLevels), D3D11_SDK_VERSION,
                                   &d3dDevice_, nullptr, nullptr))) {
        if (FAILED(::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                       featureLevels, ARRAYSIZE(featureLevels), D3D11_SDK_VERSION,
                                       &d3dDevice_, nullptr, nullptr))) {
            return false;
        }
    }

    wil::com_ptr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice_->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        return false;
    }

    wil::com_ptr<ID2D1Factory1> d2dFactory;
    if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2dFactory)))) {
        return false;
    }

    if (FAILED(d2dFactory->CreateDevice(dxgiDevice.get(), &d2dDevice_))) {
        return false;
    }

    if (FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dContext_))) {
        return false;
    }

    if (FAILED(::DCompositionCreateDevice(dxgiDevice.get(), IID_PPV_ARGS(&dcompDevice_)))) {
        return false;
    }

    // Non-topmost DComp target so child WebView2 HWND sits above the skeleton visual (§9.3).
    if (FAILED(dcompDevice_->CreateTargetForHwnd(hwnd_, FALSE, &dcompTarget_))) {
        return false;
    }

    if (FAILED(dcompDevice_->CreateVisual(&rootVisual_)) ||
        FAILED(dcompDevice_->CreateVisual(&titlebarVisual_)) ||
        FAILED(dcompDevice_->CreateVisual(&skeletonVisual_))) {
        return false;
    }

    rootVisual_->AddVisual(skeletonVisual_.get(), FALSE, nullptr);
    rootVisual_->AddVisual(titlebarVisual_.get(), TRUE, nullptr);
    dcompTarget_->SetRoot(rootVisual_.get());

    if (!dwriteFactory_) {
        ::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(dwriteFactory_.put()));
    }

    return true;
}

void MainWindow::EnsureTitlebarIconBitmap() {
    if (titlebarIconBitmap_ || !d2dContext_) {
        return;
    }
    constexpr int kIconPx = 32;
    HICON hIcon = static_cast<HICON>(::LoadImageW(
        hInstance_, MAKEINTRESOURCEW(101), IMAGE_ICON, kIconPx, kIconPx, LR_DEFAULTCOLOR));
    if (!hIcon) {
        return;
    }
    ICONINFO ii{};
    if (::GetIconInfo(hIcon, &ii)) {
        if (ii.hbmColor) {
            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = kIconPx;
            bmi.bmiHeader.biHeight = -kIconPx;  // top-down
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            std::vector<std::uint8_t> bgra(static_cast<std::size_t>(kIconPx) * kIconPx * 4);
            HDC screenDc = ::GetDC(nullptr);
            if (screenDc) {
                if (::GetDIBits(screenDc, ii.hbmColor, 0, kIconPx, bgra.data(), &bmi,
                                DIB_RGB_COLORS) == kIconPx) {
                    // Premultiply RGB by alpha for D2D1_ALPHA_MODE_PREMULTIPLIED
                    for (std::size_t i = 0; i < bgra.size(); i += 4) {
                        const std::uint32_t a = bgra[i + 3];
                        bgra[i + 0] = static_cast<std::uint8_t>((bgra[i + 0] * a + 127) / 255);
                        bgra[i + 1] = static_cast<std::uint8_t>((bgra[i + 1] * a + 127) / 255);
                        bgra[i + 2] = static_cast<std::uint8_t>((bgra[i + 2] * a + 127) / 255);
                    }
                    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    d2dContext_->CreateBitmap(D2D1::SizeU(kIconPx, kIconPx), bgra.data(),
                                              kIconPx * 4, &props, &titlebarIconBitmap_);
                }
                ::ReleaseDC(nullptr, screenDc);
            }
            ::DeleteObject(ii.hbmColor);
        }
        if (ii.hbmMask) {
            ::DeleteObject(ii.hbmMask);
        }
    }
    ::DestroyIcon(hIcon);
}

void MainWindow::ReleaseGraphicsDevices() {
    titlebarIconBitmap_.reset();
    skeletonSurface_.reset();
    titlebarSurface_.reset();
    skeletonVisual_.reset();
    titlebarVisual_.reset();
    rootVisual_.reset();
    dcompTarget_.reset();
    dcompDevice_.reset();
    d2dContext_.reset();
    d2dDevice_.reset();
    d3dDevice_.reset();
    dwriteFactory_.reset();
}

void MainWindow::UpdateDCompLayout() {
    if (!hwnd_ || !dcompDevice_ || !titlebarVisual_ || !skeletonVisual_) {
        return;
    }

    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    const UINT width = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT height = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    const UINT titleHeight = std::min<UINT>(height, static_cast<UINT>(DipToPx(kTitleBarHeightDip)));

    titlebarSurface_.reset();
    if (SUCCEEDED(dcompDevice_->CreateSurface(width, titleHeight, DXGI_FORMAT_B8G8R8A8_UNORM,
                                              DXGI_ALPHA_MODE_PREMULTIPLIED, &titlebarSurface_))) {
        titlebarVisual_->SetContent(titlebarSurface_.get());
        titlebarVisual_->SetOffsetX(0.0f);
        titlebarVisual_->SetOffsetY(0.0f);
    }

    skeletonSurface_.reset();
    if (SUCCEEDED(dcompDevice_->CreateSurface(width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                                              DXGI_ALPHA_MODE_PREMULTIPLIED, &skeletonSurface_))) {
        skeletonVisual_->SetContent(skeletonSurface_.get());
        skeletonVisual_->SetOffsetX(0.0f);
        skeletonVisual_->SetOffsetY(0.0f);
    }
}

void MainWindow::RenderSkeletonAndTitlebar() {
    if (!hwnd_ || !dcompDevice_ || !d2dContext_) {
        return;
    }

    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    const float widthDip = static_cast<float>(rc.right - rc.left) * 96.0f / static_cast<float>(dpi_);
    const float heightDip =
        static_cast<float>(rc.bottom - rc.top) * 96.0f / static_cast<float>(dpi_);
    const float titleDip = static_cast<float>(kTitleBarHeightDip);

    // 1. Render 40 DIP native titlebar with DirectWrite
    if (titlebarSurface_) {
        wil::com_ptr<IDXGISurface> dxgiSurface;
        POINT offset{};
        if (SUCCEEDED(titlebarSurface_->BeginDraw(nullptr, IID_PPV_ARGS(&dxgiSurface), &offset))) {
            D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                static_cast<float>(dpi_), static_cast<float>(dpi_));
            wil::com_ptr<ID2D1Bitmap1> targetBitmap;
            if (SUCCEEDED(d2dContext_->CreateBitmapFromDxgiSurface(dxgiSurface.get(), &props,
                                                                   &targetBitmap))) {
                d2dContext_->SetTarget(targetBitmap.get());
                d2dContext_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
                d2dContext_->BeginDraw();
                d2dContext_->SetTransform(D2D1::Matrix3x2F::Translation(
                    static_cast<float>(offset.x) * 96.0f / static_cast<float>(dpi_),
                    static_cast<float>(offset.y) * 96.0f / static_cast<float>(dpi_)));

                if (highContrast_) {
                    const COLORREF winRgb = ::GetSysColor(COLOR_WINDOW);
                    d2dContext_->Clear(D2D1::ColorF(GetRValue(winRgb) / 255.0f,
                                                    GetGValue(winRgb) / 255.0f,
                                                    GetBValue(winRgb) / 255.0f, 1.0f));
                } else if (micaActive_) {
                    d2dContext_->Clear(D2D1::ColorF(0, 0, 0, 0));
                } else {
                    d2dContext_->Clear(FallbackBgColor(effectiveDark_));
                }

                // App icon badge (18x18 DIP)
                EnsureTitlebarIconBitmap();
                if (titlebarIconBitmap_) {
                    d2dContext_->DrawBitmap(titlebarIconBitmap_.get(),
                                            D2D1::RectF(14.0f, 11.0f, 32.0f, 29.0f), 1.0f,
                                            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                } else {
                    wil::com_ptr<ID2D1SolidColorBrush> accentBrush;
                    d2dContext_->CreateSolidColorBrush(
                        ToD2D(PaletteFor(effectiveDark_).accent), &accentBrush);
                    const D2D1_ROUNDED_RECT badge =
                        D2D1::RoundedRect(D2D1::RectF(14.0f, 12.0f, 30.0f, 28.0f), 4.0f, 4.0f);
                    if (accentBrush) {
                        d2dContext_->FillRoundedRectangle(badge, accentBrush.get());
                    }
                }

                // Title text ("截屏翻译") via DirectWrite
                if (dwriteFactory_) {
                    wil::com_ptr<IDWriteTextFormat> textFormat;
                    if (SUCCEEDED(dwriteFactory_->CreateTextFormat(
                            L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f,
                            L"zh-CN", &textFormat))) {
                        textFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                        wil::com_ptr<ID2D1SolidColorBrush> textBrush;
                        d2dContext_->CreateSolidColorBrush(PrimaryTextColor(effectiveDark_),
                                                           &textBrush);
                        if (textBrush) {
                            const D2D1_RECT_F textRect =
                                D2D1::RectF(38.0f, 0.0f, std::max(160.0f, widthDip - 150.0f), titleDip);
                            d2dContext_->DrawTextW(L"截屏翻译", 4, textFormat.get(), textRect,
                                                   textBrush.get());
                        }
                    }
                }

                d2dContext_->EndDraw();
                d2dContext_->SetTarget(nullptr);
            }
            titlebarSurface_->EndDraw();
        }
    }

    // 2. Render static skeleton or native fallback error
    if (skeletonSurface_) {
        wil::com_ptr<IDXGISurface> dxgiSurface;
        POINT offset{};
        if (SUCCEEDED(skeletonSurface_->BeginDraw(nullptr, IID_PPV_ARGS(&dxgiSurface), &offset))) {
            D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                static_cast<float>(dpi_), static_cast<float>(dpi_));
            wil::com_ptr<ID2D1Bitmap1> targetBitmap;
            if (SUCCEEDED(d2dContext_->CreateBitmapFromDxgiSurface(dxgiSurface.get(), &props,
                                                                   &targetBitmap))) {
                d2dContext_->SetTarget(targetBitmap.get());
                d2dContext_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
                d2dContext_->BeginDraw();
                d2dContext_->SetTransform(D2D1::Matrix3x2F::Translation(
                    static_cast<float>(offset.x) * 96.0f / static_cast<float>(dpi_),
                    static_cast<float>(offset.y) * 96.0f / static_cast<float>(dpi_)));

                if (highContrast_) {
                    const COLORREF winRgb = ::GetSysColor(COLOR_WINDOW);
                    d2dContext_->Clear(D2D1::ColorF(GetRValue(winRgb) / 255.0f,
                                                    GetGValue(winRgb) / 255.0f,
                                                    GetBValue(winRgb) / 255.0f, 1.0f));
                } else if (micaActive_) {
                    d2dContext_->Clear(D2D1::ColorF(0, 0, 0, 0));
                } else {
                    d2dContext_->Clear(FallbackBgColor(effectiveDark_));
                }

                if (hasFallbackError_ && dwriteFactory_) {
                    wil::com_ptr<ID2D1SolidColorBrush> cardBrush;
                    wil::com_ptr<ID2D1SolidColorBrush> strokeBrush;
                    wil::com_ptr<ID2D1SolidColorBrush> titleBrush;
                    wil::com_ptr<ID2D1SolidColorBrush> bodyBrush;
                    d2dContext_->CreateSolidColorBrush(CardSurfaceColor(effectiveDark_), &cardBrush);
                    d2dContext_->CreateSolidColorBrush(SubtleStrokeColor(effectiveDark_), &strokeBrush);
                    d2dContext_->CreateSolidColorBrush(PrimaryTextColor(effectiveDark_), &titleBrush);
                    d2dContext_->CreateSolidColorBrush(SecondaryTextColor(effectiveDark_), &bodyBrush);

                    const float pad = 24.0f;
                    const D2D1_ROUNDED_RECT card = D2D1::RoundedRect(
                        D2D1::RectF(pad, titleDip + 16.0f, std::max(pad + 200.0f, widthDip - pad),
                                    std::max(titleDip + 200.0f, heightDip - pad)),
                        12.0f, 12.0f);
                    if (cardBrush) d2dContext_->FillRoundedRectangle(card, cardBrush.get());
                    if (strokeBrush) d2dContext_->DrawRoundedRectangle(card, strokeBrush.get(), 1.0f);

                    wil::com_ptr<IDWriteTextFormat> titleFmt;
                    wil::com_ptr<IDWriteTextFormat> bodyFmt;
                    dwriteFactory_->CreateTextFormat(L"Segoe UI Variable", nullptr,
                                                     DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                     DWRITE_FONT_STYLE_NORMAL,
                                                     DWRITE_FONT_STRETCH_NORMAL, 20.0f, L"zh-CN",
                                                     &titleFmt);
                    dwriteFactory_->CreateTextFormat(L"Segoe UI Variable", nullptr,
                                                     DWRITE_FONT_WEIGHT_NORMAL,
                                                     DWRITE_FONT_STYLE_NORMAL,
                                                     DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"zh-CN",
                                                     &bodyFmt);
                    if (titleFmt && titleBrush) {
                        d2dContext_->DrawTextW(
                            fallbackTitle_.c_str(), static_cast<UINT32>(fallbackTitle_.size()),
                            titleFmt.get(),
                            D2D1::RectF(pad + 24.0f, titleDip + 44.0f, widthDip - pad - 24.0f,
                                        titleDip + 84.0f),
                            titleBrush.get());
                    }
                    if (bodyFmt && bodyBrush) {
                        d2dContext_->DrawTextW(
                            fallbackMessage_.c_str(), static_cast<UINT32>(fallbackMessage_.size()),
                            bodyFmt.get(),
                            D2D1::RectF(pad + 24.0f, titleDip + 92.0f, widthDip - pad - 24.0f,
                                        heightDip - pad - 72.0f),
                            bodyBrush.get());
                    }
                } else if (skeletonVisible_) {
                    // Static skeleton matching §9.3 wireframe (toolbar + dual-pane card + action bar)
                    wil::com_ptr<ID2D1SolidColorBrush> cardBrush;
                    wil::com_ptr<ID2D1SolidColorBrush> strokeBrush;
                    wil::com_ptr<ID2D1SolidColorBrush> blockBrush;
                    d2dContext_->CreateSolidColorBrush(CardSurfaceColor(effectiveDark_), &cardBrush);
                    d2dContext_->CreateSolidColorBrush(SubtleStrokeColor(effectiveDark_), &strokeBrush);
                    d2dContext_->CreateSolidColorBrush(SkeletonBlockColor(effectiveDark_), &blockBrush);

                    const float margin = 20.0f;
                    const float toolbarY = titleDip + 8.0f;
                    if (blockBrush) {
                        // Language pill & status chip placeholders
                        d2dContext_->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(margin, toolbarY, margin + 210.0f, toolbarY + 32.0f),
                                              16.0f, 16.0f),
                            blockBrush.get());
                        d2dContext_->FillRoundedRectangle(
                            D2D1::RoundedRect(
                                D2D1::RectF(std::max(margin + 230.0f, widthDip - margin - 200.0f),
                                            toolbarY, widthDip - margin, toolbarY + 32.0f),
                                16.0f, 16.0f),
                            blockBrush.get());
                    }

                    const float cardTop = toolbarY + 44.0f;
                    const float cardBottom = std::max(cardTop + 120.0f, heightDip - 64.0f);
                    const D2D1_ROUNDED_RECT card = D2D1::RoundedRect(
                        D2D1::RectF(margin, cardTop, std::max(margin + 100.0f, widthDip - margin),
                                    cardBottom),
                        12.0f, 12.0f);
                    if (cardBrush) d2dContext_->FillRoundedRectangle(card, cardBrush.get());
                    if (strokeBrush) {
                        d2dContext_->DrawRoundedRectangle(card, strokeBrush.get(), 1.0f);
                        const float midX = widthDip * 0.5f;
                        d2dContext_->DrawLine(D2D1::Point2F(midX, cardTop + 12.0f),
                                              D2D1::Point2F(midX, cardBottom - 12.0f),
                                              strokeBrush.get(), 1.0f);
                    }
                }

                d2dContext_->EndDraw();
                d2dContext_->SetTarget(nullptr);
            }
            skeletonSurface_->EndDraw();
        }
    }

    dcompDevice_->Commit();
}

void MainWindow::BeginSkeletonFadeOut() {
    if (!skeletonVisible_ || !dcompDevice_ || !skeletonVisual_) {
        return;
    }
    skeletonVisible_ = false;

    bool effectiveReduceMotion = appearance_.reduceMotion;
    BOOL clientAnim = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &clientAnim, 0) && !clientAnim) {
        effectiveReduceMotion = true;
    }

    if (effectiveReduceMotion || highContrast_) {
        RenderSkeletonAndTitlebar();
        return;
    }

    wil::com_ptr<IDCompositionVisual2> visual2;
    if (SUCCEEDED(skeletonVisual_->QueryInterface(IID_PPV_ARGS(&visual2)))) {
        // Note: Opacity fade via IDCompositionEffectGroup + 150ms cubic animation.
        wil::com_ptr<IDCompositionEffectGroup> effectGroup;
        if (SUCCEEDED(dcompDevice_->CreateEffectGroup(&effectGroup))) {
            wil::com_ptr<IDCompositionAnimation> anim;
            if (SUCCEEDED(dcompDevice_->CreateAnimation(&anim))) {
                // 150ms fade: 1.0 -> 0.0
                constexpr float T = 0.150f;
                anim->AddCubic(0.0, 1.0f, 0.0f, 0.0f, -1.0f / (T * T * T));
                anim->End(T, 0.0f);
                effectGroup->SetOpacity(anim.get());
                visual2->SetEffect(effectGroup.get());
                dcompDevice_->Commit();
                if (hwnd_) {
                    ::SetTimer(hwnd_, kSkeletonFadeTimerId, 160, nullptr);
                }
                return;
            }
        }
    }

    RenderSkeletonAndTitlebar();
}

void MainWindow::ShowFallbackError(const std::wstring& title, const std::wstring& message,
                                   bool showInstallButton, bool showRetryButton) {
    hasFallbackError_ = true;
    skeletonVisible_ = false;
    fallbackTitle_ = title;
    fallbackMessage_ = message;

    if (showInstallButton && !installBtnHwnd_ && hwnd_) {
        installBtnHwnd_ = ::CreateWindowExW(
            0, L"BUTTON", L"安装 WebView2 运行时",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            0, 0, 180, 34, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kInstallBtnId)),
            hInstance_, nullptr);
    } else if (!showInstallButton && installBtnHwnd_) {
        ::DestroyWindow(installBtnHwnd_);
        installBtnHwnd_ = nullptr;
    }

    if (showRetryButton && !retryBtnHwnd_ && hwnd_) {
        retryBtnHwnd_ = ::CreateWindowExW(
            0, L"BUTTON", L"重试",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            0, 0, 100, 34, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kRetryBtnId)),
            hInstance_, nullptr);
    } else if (!showRetryButton && retryBtnHwnd_) {
        ::DestroyWindow(retryBtnHwnd_);
        retryBtnHwnd_ = nullptr;
    }

    LayoutFallbackButtons();
    RenderSkeletonAndTitlebar();
}

void MainWindow::ClearFallbackError() {
    if (!hasFallbackError_) {
        return;
    }
    hasFallbackError_ = false;
    if (installBtnHwnd_) {
        ::DestroyWindow(installBtnHwnd_);
        installBtnHwnd_ = nullptr;
    }
    if (retryBtnHwnd_) {
        ::DestroyWindow(retryBtnHwnd_);
        retryBtnHwnd_ = nullptr;
    }
    RenderSkeletonAndTitlebar();
}

void MainWindow::LayoutFallbackButtons() {
    if (!hwnd_) {
        return;
    }
    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    const int y = std::max(DipToPx(kTitleBarHeightDip + 120),
                           static_cast<int>(rc.bottom) - DipToPx(84));
    int x = DipToPx(48);
    if (installBtnHwnd_) {
        ::MoveWindow(installBtnHwnd_, x, y, DipToPx(180), DipToPx(34), TRUE);
        x += DipToPx(192);
    }
    if (retryBtnHwnd_) {
        ::MoveWindow(retryBtnHwnd_, x, y, DipToPx(100), DipToPx(34), TRUE);
    }
}

LRESULT CALLBACK MainWindow::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleMessage(msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MainWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT dwmResult = 0;
    if (::DwmDefWindowProc(hwnd_, msg, wParam, lParam, &dwmResult)) {
        return dwmResult;
    }

    switch (msg) {
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                const UINT dpi = ::GetDpiForWindow(hwnd_);
                const int frameX = ::GetSystemMetricsForDpi(SM_CXFRAME, dpi) +
                                   ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                const int frameY = ::GetSystemMetricsForDpi(SM_CYFRAME, dpi) +
                                   ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                params->rgrc[0].left += frameX;
                params->rgrc[0].right -= frameX;
                params->rgrc[0].bottom -= frameY;
                if (::IsZoomed(hwnd_)) {
                    params->rgrc[0].top += frameY;
                }
                return 0;
            }
            break;
        }

        case WM_NCHITTEST: {
            const POINT ptScreen{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            POINT ptClient = ptScreen;
            ::ScreenToClient(hwnd_, &ptClient);

            RECT rcClient{};
            ::GetClientRect(hwnd_, &rcClient);

            const int borderPx = ::GetSystemMetricsForDpi(SM_CXFRAME, dpi_) +
                                 ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi_);
            const bool onLeft = ptClient.x < borderPx;
            const bool onRight = ptClient.x >= rcClient.right - borderPx;
            const bool onTop = ptClient.y < borderPx;
            const bool onBottom = ptClient.y >= rcClient.bottom - borderPx;

            if (!::IsZoomed(hwnd_)) {
                if (onTop && onLeft) return HTTOPLEFT;
                if (onTop && onRight) return HTTOPRIGHT;
                if (onBottom && onLeft) return HTBOTTOMLEFT;
                if (onBottom && onRight) return HTBOTTOMRIGHT;
                if (onTop) return HTTOP;
                if (onBottom) return HTBOTTOM;
                if (onLeft) return HTLEFT;
                if (onRight) return HTRIGHT;
            }

            const int titleHeightPx = DipToPx(kTitleBarHeightDip);
            const int captionSafeRightPx = rcClient.right - DipToPx(140);
            if (ptClient.y >= 0 && ptClient.y < titleHeightPx && ptClient.x < captionSafeRightPx) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = DipToPx(kMinWidthDip);
            mmi->ptMinTrackSize.y = DipToPx(kMinHeightDip);
            return 0;
        }

        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                ::SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                               suggested->right - suggested->left,
                               suggested->bottom - suggested->top,
                               SWP_NOZORDER | SWP_NOACTIVATE);
            }
            UpdateDCompLayout();
            RenderSkeletonAndTitlebar();
            if (callbacks_.onBoundsChanged) {
                callbacks_.onBoundsChanged(GetWebViewBoundsPx());
            }
            return 0;
        }

        case WM_SIZE:
        case WM_WINDOWPOSCHANGED: {
            if (msg == WM_SIZE && wParam == SIZE_MINIMIZED) {
                return 0;
            }
            UpdateDCompLayout();
            RenderSkeletonAndTitlebar();
            LayoutFallbackButtons();
            if (callbacks_.onBoundsChanged) {
                callbacks_.onBoundsChanged(GetWebViewBoundsPx());
            }
            return (msg == WM_SIZE) ? 0 : ::DefWindowProcW(hwnd_, msg, wParam, lParam);
        }

        case WM_SYSCOMMAND: {
            if ((wParam & 0xFFF0) == SC_MINIMIZE) {
                if (callbacks_.onMinimizeRequested) {
                    callbacks_.onMinimizeRequested();
                    return 0;
                }
            }
            break;
        }

        case WM_CLOSE: {
            if (callbacks_.onCloseRequested) {
                callbacks_.onCloseRequested();
                return 0;
            }
            break;
        }

        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (id == kInstallBtnId && callbacks_.onInstallWebView2Clicked) {
                callbacks_.onInstallWebView2Clicked();
                return 0;
            }
            if (id == kRetryBtnId && callbacks_.onRetryUiClicked) {
                callbacks_.onRetryUiClicked();
                return 0;
            }
            break;
        }

        case WM_TIMER: {
            if (wParam == kSkeletonFadeTimerId) {
                ::KillTimer(hwnd_, kSkeletonFadeTimerId);
                RenderSkeletonAndTitlebar();
                return 0;
            }
            break;
        }

        case WM_SETTINGCHANGE: {
            UpdateThemeAndBackdrop();
            RenderSkeletonAndTitlebar();
            return 0;
        }

        case WM_NCDESTROY: {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            if (callbacks_.onDestroyed) {
                callbacks_.onDestroyed();
            }
            return 0;
        }
    }

    return ::DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace st::platform::windows::ui
