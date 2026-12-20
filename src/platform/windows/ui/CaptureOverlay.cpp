#include "CaptureOverlay.hpp"
#include "DesignTokens.generated.h"
#include "SurfaceManager.hpp"
#include "adapters/ocr/OcrIpcProtocol.hpp"
#include "domain/logger.hpp"

#include <d2d1effects.h>
#include <dxgi1_2.h>
#include <windowsx.h>

#include <algorithm>
#include <cwchar>
#include <string>

#pragma comment(lib, "dxguid.lib")

namespace st::platform::windows::ui {

namespace {

constexpr const wchar_t* kOverlayWindowClass = L"ScreenTranslate_CaptureOverlay_v1";

D2D1_COLOR_F ToD2D(const screentranslate::tokens::ColorRgba& c) {
    return D2D1::ColorF(c.r, c.g, c.b, c.a);
}

}  // namespace

CaptureOverlay::CaptureOverlay(SurfaceManager& surfaceManager)
    : surfaceManager_(surfaceManager) {}

CaptureOverlay::~CaptureOverlay() {
    CleanupWindowsAndTextures();
}

bool CaptureOverlay::Show(HINSTANCE hInstance, std::vector<CapturedMonitorFrame> frames,
                          bool darkMode, bool reduceMotion, Callbacks callbacks,
                          std::size_t unavailableMonitors) {
    CleanupWindowsAndTextures();
    if (frames.empty()) {
        return false;
    }
    if (!surfaceManager_.EnsureDevices() || !surfaceManager_.dcompDevice() ||
        !surfaceManager_.d2dContext()) {
        st::domain::log_error("capture", "overlay_devices_unavailable",
                              "Cannot show capture overlay: D3D/D2D/DComp devices unavailable");
        return false;
    }
    surfaceManager_.SetOverlayActive(true);

    hInstance_ = hInstance ? hInstance : ::GetModuleHandleW(nullptr);
    darkMode_ = darkMode;
    reduceMotion_ = reduceMotion;
    callbacks_ = std::move(callbacks);
    dragging_ = false;
    regionOversized_ = false;
    unavailableMonitors_ = unavailableMonitors;
    ::GetCursorPos(&cursorVirtualPx_);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &CaptureOverlay::WindowProc;
    wc.hInstance = hInstance_;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = kOverlayWindowClass;
    ::RegisterClassExW(&wc);

    for (auto& f : frames) {
        auto mw = std::make_unique<MonitorWindow>();
        mw->frame = std::move(f);

        const RECT r = mw->frame.monitorRectPx;
        mw->hwnd = ::CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
            kOverlayWindowClass, L"ScreenTranslateCaptureOverlay", WS_POPUP,
            r.left, r.top, r.right - r.left, r.bottom - r.top,
            nullptr, nullptr, hInstance_, this);

        if (!mw->hwnd) {
            st::domain::log_error("capture", "overlay_hwnd_failed",
                                  "CreateWindowExW failed for CaptureOverlay");
            CleanupWindowsAndTextures();
            return false;
        }
        ::SetPropW(mw->hwnd, L"ST_MW", mw.get());

        auto* dcomp = surfaceManager_.dcompDevice();
        if (FAILED(dcomp->CreateTargetForHwnd(mw->hwnd, TRUE, &mw->dcompTarget)) ||
            FAILED(dcomp->CreateVisual(&mw->rootVisual)) ||
            FAILED(dcomp->CreateVisual(&mw->bgVisual)) ||
            FAILED(dcomp->CreateVisual(&mw->dimVisual))) {
            st::domain::log_error("capture", "overlay_dcomp_visual_failed",
                                  "Failed to create DComp target/visuals for CaptureOverlay");
            CleanupWindowsAndTextures();
            return false;
        }

        mw->rootVisual->AddVisual(mw->bgVisual.get(), FALSE, nullptr);
        // Place dimVisual explicitly ABOVE bgVisual (with referenceVisual == nullptr,
        // insertAbove == TRUE would put dimVisual at the bottom behind bgVisual).
        mw->rootVisual->AddVisual(mw->dimVisual.get(), TRUE, mw->bgVisual.get());
        mw->dcompTarget->SetRoot(mw->rootVisual.get());

        if (FAILED(dcomp->CreateSurface(mw->frame.widthPx, mw->frame.heightPx,
                                        DXGI_FORMAT_B8G8R8A8_UNORM,
                                        DXGI_ALPHA_MODE_PREMULTIPLIED, &mw->bgSurface)) ||
            FAILED(dcomp->CreateSurface(mw->frame.widthPx, mw->frame.heightPx,
                                        DXGI_FORMAT_B8G8R8A8_UNORM,
                                        DXGI_ALPHA_MODE_PREMULTIPLIED, &mw->dimSurface))) {
            CleanupWindowsAndTextures();
            return false;
        }

        mw->bgVisual->SetContent(mw->bgSurface.get());
        mw->dimVisual->SetContent(mw->dimSurface.get());

        RenderDimmedBackground(*mw);
        RenderOverlayWindow(*mw);

        windows_.push_back(std::move(mw));
    }

    surfaceManager_.dcompDevice()->Commit();
    active_ = true;
    st::domain::log_info("capture", "overlay_shown",
                         "Capture overlay displayed across " + std::to_string(windows_.size()) +
                             " monitor(s)");

    // ShowWindow ONLY after first DComp Commit (§9.5)
    for (auto& mw : windows_) {
        ::ShowWindow(mw->hwnd, SW_SHOW);
    }
    if (!windows_.empty()) {
        ::SetForegroundWindow(windows_.front()->hwnd);
    }
    return true;
}

void CaptureOverlay::Cancel() {
    if (!active_) {
        return;
    }
    st::domain::log_debug("capture", "overlay_cancelled", "Capture overlay cancelled");
    auto cb = callbacks_.onCancelled;
    CleanupWindowsAndTextures();
    if (cb) {
        cb();
    }
}

void CaptureOverlay::CleanupWindowsAndTextures() {
    active_ = false;
    dragging_ = false;
    surfaceManager_.SetOverlayActive(false);
    if (::GetCapture()) {
        ::ReleaseCapture();
    }
    for (auto& mw : windows_) {
        if (mw->hwnd) {
            ::RemovePropW(mw->hwnd, L"ST_MW");
            ::DestroyWindow(mw->hwnd);
            mw->hwnd = nullptr;
        }
        mw->srcBitmap.reset();
        mw->dimSurface.reset();
        mw->bgSurface.reset();
        mw->dimVisual.reset();
        mw->bgVisual.reset();
        mw->rootVisual.reset();
        mw->dcompTarget.reset();
        mw->frame.gpuTexture.reset();
    }
    windows_.clear();
}

RECT CaptureOverlay::NormalizedSelectionRect() const noexcept {
    RECT r{};
    r.left = std::min(dragStartVirtualPx_.x, cursorVirtualPx_.x);
    r.top = std::min(dragStartVirtualPx_.y, cursorVirtualPx_.y);
    r.right = std::max(dragStartVirtualPx_.x, cursorVirtualPx_.x);
    r.bottom = std::max(dragStartVirtualPx_.y, cursorVirtualPx_.y);
    return r;
}

void CaptureOverlay::RenderDimmedBackground(MonitorWindow& mw) {
    if (!mw.frame.gpuTexture || !mw.bgSurface || !surfaceManager_.d2dContext()) {
        return;
    }

    auto* dc = surfaceManager_.d2dContext();
    wil::com_ptr<IDXGISurface> srcDxgi;
    if (FAILED(mw.frame.gpuTexture->QueryInterface(IID_PPV_ARGS(&srcDxgi))) || !srcDxgi) {
        return;
    }

    D2D1_BITMAP_PROPERTIES1 srcProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f, 96.0f);
    if (FAILED(dc->CreateBitmapFromDxgiSurface(srcDxgi.get(), &srcProps, &mw.srcBitmap)) ||
        !mw.srcBitmap) {
        return;
    }

    wil::com_ptr<IDXGISurface> dstDxgi;
    POINT offset{};
    if (FAILED(mw.bgSurface->BeginDraw(nullptr, IID_PPV_ARGS(&dstDxgi), &offset)) || !dstDxgi) {
        return;
    }

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    wil::com_ptr<ID2D1Bitmap1> targetBmp;
    if (SUCCEEDED(dc->CreateBitmapFromDxgiSurface(dstDxgi.get(), &props, &targetBmp)) &&
        targetBmp) {
        dc->SetTarget(targetBmp.get());
        dc->SetDpi(96.0f, 96.0f);
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x),
                                                       static_cast<float>(offset.y)));
        dc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f));

        const float w = static_cast<float>(mw.frame.widthPx);
        const float h = static_cast<float>(mw.frame.heightPx);

        wil::com_ptr<ID2D1Effect> colorMatrix;
        if (SUCCEEDED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &colorMatrix)) && colorMatrix) {
            // Desaturate (18% saturation) + dim (46% brightness) using Rec.709 luminance
            constexpr float sat = 0.18f;
            constexpr float gain = 0.46f;
            constexpr float invSat = 1.0f - sat;
            constexpr float lr = 0.2126f * invSat;
            constexpr float lg = 0.7152f * invSat;
            constexpr float lb = 0.0722f * invSat;
            const D2D1_MATRIX_5X4_F mat = D2D1::Matrix5x4F(
                gain * (lr + sat), gain * lr, gain * lr, 0.0f,
                gain * lg, gain * (lg + sat), gain * lg, 0.0f,
                gain * lb, gain * lb, gain * (lb + sat), 0.0f,
                0.0f, 0.0f, 0.0f, 1.0f,
                0.0f, 0.0f, 0.0f, 0.0f);
            colorMatrix->SetInput(0, mw.srcBitmap.get());
            colorMatrix->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, mat);
            dc->DrawImage(colorMatrix.get(), D2D1::Point2F(0.0f, 0.0f));

            wil::com_ptr<ID2D1SolidColorBrush> scrimBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(0.05f, 0.07f, 0.11f, 0.42f), &scrimBrush);
            if (scrimBrush) {
                dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, h), scrimBrush.get());
            }
        } else {
            dc->DrawBitmap(mw.srcBitmap.get());
            wil::com_ptr<ID2D1SolidColorBrush> scrimBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(0.04f, 0.06f, 0.10f, 0.62f), &scrimBrush);
            if (scrimBrush) {
                dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, h), scrimBrush.get());
            }
        }

        const HRESULT endHr = dc->EndDraw();
        if (FAILED(endHr)) {
            st::domain::log_warn("capture", "overlay_bg_enddraw_failed",
                                 "RenderDimmedBackground EndDraw failed");
        }
        dc->SetTarget(nullptr);
    }

    mw.bgSurface->EndDraw();
}

void CaptureOverlay::RenderAllOverlays() {
    if (!active_) {
        return;
    }
    for (auto& mw : windows_) {
        RenderOverlayWindow(*mw);
    }
    if (surfaceManager_.dcompDevice()) {
        surfaceManager_.dcompDevice()->Commit();
    }
}

void CaptureOverlay::RenderOverlayWindow(MonitorWindow& mw) {
    if (!mw.dimSurface || !surfaceManager_.d2dContext()) {
        return;
    }

    auto* dc = surfaceManager_.d2dContext();
    wil::com_ptr<IDXGISurface> dstDxgi;
    POINT offset{};
    if (FAILED(mw.dimSurface->BeginDraw(nullptr, IID_PPV_ARGS(&dstDxgi), &offset)) || !dstDxgi) {
        return;
    }

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    wil::com_ptr<ID2D1Bitmap1> targetBmp;
    if (SUCCEEDED(dc->CreateBitmapFromDxgiSurface(dstDxgi.get(), &props, &targetBmp))) {
        dc->SetTarget(targetBmp.get());
        dc->SetDpi(96.0f, 96.0f);
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x),
                                                       static_cast<float>(offset.y)));
        dc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f));

        const float w = static_cast<float>(mw.frame.widthPx);
        const float h = static_cast<float>(mw.frame.heightPx);
        const float dpiScale = static_cast<float>(mw.frame.dpi) / 96.0f;

        // Transparent overlay layer above the dimmed/grayed background surface
        dc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

        const RECT monR = mw.frame.monitorRectPx;
        const auto& pal = darkMode_ ? screentranslate::tokens::DarkColors
                                    : screentranslate::tokens::LightColors;
        if (dragging_) {
            const RECT sel = NormalizedSelectionRect();
            RECT localInter{};
            const bool hasInter = (::IntersectRect(&localInter, &sel, &monR) != FALSE);
            if (hasInter) {
                const D2D1_RECT_F clearRc = D2D1::RectF(
                    static_cast<float>(localInter.left - monR.left),
                    static_cast<float>(localInter.top - monR.top),
                    static_cast<float>(localInter.right - monR.left),
                    static_cast<float>(localInter.bottom - monR.top));

                // Blit 100% original full-color bright pixels inside the selection cutout
                if (mw.srcBitmap) {
                    const D2D1_SIZE_F bmpSize = mw.srcBitmap->GetSize();
                    const D2D1_RECT_F clampedSrc = D2D1::RectF(
                        std::clamp(clearRc.left, 0.0f, bmpSize.width),
                        std::clamp(clearRc.top, 0.0f, bmpSize.height),
                        std::clamp(clearRc.right, 0.0f, bmpSize.width),
                        std::clamp(clearRc.bottom, 0.0f, bmpSize.height));
                    if (clampedSrc.right > clampedSrc.left && clampedSrc.bottom > clampedSrc.top) {
                        dc->DrawBitmap(mw.srcBitmap.get(), clampedSrc, 1.0f,
                                       D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, clampedSrc);
                    }
                }

                wil::com_ptr<ID2D1SolidColorBrush> whiteBrush;
                wil::com_ptr<ID2D1SolidColorBrush> accentBrush;
                dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.94f), &whiteBrush);
                dc->CreateSolidColorBrush(ToD2D(pal.accent), &accentBrush);

                const float strokePx = std::max(1.0f, dpiScale);
                if (accentBrush) {
                    const D2D1_RECT_F outerRc = D2D1::RectF(
                        clearRc.left - strokePx, clearRc.top - strokePx,
                        clearRc.right + strokePx, clearRc.bottom + strokePx);
                    dc->DrawRectangle(outerRc, accentBrush.get(), 2.0f * strokePx);
                }
                if (whiteBrush) {
                    dc->DrawRectangle(clearRc, whiteBrush.get(), strokePx);
                }

                // 4 corner L-brackets for crisp visual anchor
                const float boxW = clearRc.right - clearRc.left;
                const float boxH = clearRc.bottom - clearRc.top;
                const float armLen = std::min(14.0f * strokePx, std::min(boxW, boxH) * 0.35f);
                if (armLen >= 4.0f && whiteBrush) {
                    const float thick = 3.0f * strokePx;
                    const float L = clearRc.left;
                    const float T = clearRc.top;
                    const float R = clearRc.right;
                    const float B = clearRc.bottom;
                    // Top-left
                    dc->DrawLine(D2D1::Point2F(L, T), D2D1::Point2F(L + armLen, T), whiteBrush.get(), thick);
                    dc->DrawLine(D2D1::Point2F(L, T), D2D1::Point2F(L, T + armLen), whiteBrush.get(), thick);
                    // Top-right
                    dc->DrawLine(D2D1::Point2F(R - armLen, T), D2D1::Point2F(R, T), whiteBrush.get(), thick);
                    dc->DrawLine(D2D1::Point2F(R, T), D2D1::Point2F(R, T + armLen), whiteBrush.get(), thick);
                    // Bottom-left
                    dc->DrawLine(D2D1::Point2F(L, B), D2D1::Point2F(L + armLen, B), whiteBrush.get(), thick);
                    dc->DrawLine(D2D1::Point2F(L, B - armLen), D2D1::Point2F(L, B), whiteBrush.get(), thick);
                    // Bottom-right
                    dc->DrawLine(D2D1::Point2F(R - armLen, B), D2D1::Point2F(R, B), whiteBrush.get(), thick);
                    dc->DrawLine(D2D1::Point2F(R, B - armLen), D2D1::Point2F(R, B), whiteBrush.get(), thick);
                }
            }

            // Floating dimension pill anchored above selection top-left (or inside/below near top)
            const POINT badgeAnchor{sel.left, sel.top};
            const bool showOnThisMon =
                hasInter && (sel.right - sel.left) > 0 && (sel.bottom - sel.top) > 0 &&
                (::PtInRect(&monR, badgeAnchor) || ::PtInRect(&monR, cursorVirtualPx_));
            if (showOnThisMon && surfaceManager_.dwriteFactory()) {
                const int selW = sel.right - sel.left;
                const int selH = sel.bottom - sel.top;
                const bool overBudget =
                    selW >= 8 && selH >= 8 &&
                    !st::adapters::ocr::ipc::is_region_within_ocr_budget(
                        static_cast<std::uint32_t>(selW), static_cast<std::uint32_t>(selH));
                const std::wstring label =
                    overBudget
                        ? L"选区超出单次识别上限（64 MiB），请缩小范围"
                        : (std::to_wstring(selW) + L" × " + std::to_wstring(selH));
                const float pillW = (overBudget ? 316.0f : 106.0f) * dpiScale;
                const float pillH = 26.0f * dpiScale;
                const float anchorX = static_cast<float>(localInter.left - monR.left);
                const float anchorTopY = static_cast<float>(localInter.top - monR.top);
                const float gap = 8.0f * dpiScale;
                const float px = std::clamp(anchorX, 8.0f * dpiScale,
                                            std::max(8.0f * dpiScale, w - pillW - 8.0f * dpiScale));
                float py = anchorTopY - pillH - gap;
                if (py < 8.0f * dpiScale) {
                    py = std::min(anchorTopY + gap, std::max(8.0f * dpiScale, h - pillH - 8.0f * dpiScale));
                }

                wil::com_ptr<ID2D1SolidColorBrush> pillBg;
                wil::com_ptr<ID2D1SolidColorBrush> pillBorder;
                wil::com_ptr<ID2D1SolidColorBrush> pillText;
                if (overBudget) {
                    dc->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.16f, 0.14f, 0.94f), &pillBg);
                    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.72f, 0.70f, 0.55f), &pillBorder);
                } else {
                    dc->CreateSolidColorBrush(D2D1::ColorF(0.06f, 0.07f, 0.10f, 0.90f), &pillBg);
                    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f), &pillBorder);
                }
                dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &pillText);
                const D2D1_ROUNDED_RECT pillRc = D2D1::RoundedRect(
                    D2D1::RectF(px, py, px + pillW, py + pillH), 13.0f * dpiScale, 13.0f * dpiScale);
                if (pillBg) dc->FillRoundedRectangle(pillRc, pillBg.get());
                if (pillBorder) dc->DrawRoundedRectangle(pillRc, pillBorder.get(), 1.0f);

                wil::com_ptr<IDWriteTextFormat> fmt;
                if (SUCCEEDED(surfaceManager_.dwriteFactory()->CreateTextFormat(
                        screentranslate::tokens::fonts::kPrimarySans, nullptr,
                        DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, 12.0f * dpiScale, L"zh-CN", &fmt)) &&
                    pillText) {
                    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    dc->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), fmt.get(),
                                  pillRc.rect, pillText.get());
                }
            }
        } else if (::PtInRect(&monR, cursorVirtualPx_)) {
            // Subtle crosshair + bright center reticle + top instruction pill before drag
            wil::com_ptr<ID2D1SolidColorBrush> crossBrush;
            wil::com_ptr<ID2D1SolidColorBrush> accentBrush;
            dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.45f), &crossBrush);
            dc->CreateSolidColorBrush(ToD2D(pal.accent), &accentBrush);
            const float cx = static_cast<float>(cursorVirtualPx_.x - monR.left);
            const float cy = static_cast<float>(cursorVirtualPx_.y - monR.top);
            if (crossBrush) {
                dc->DrawLine(D2D1::Point2F(0.0f, cy), D2D1::Point2F(w, cy), crossBrush.get(), 1.0f);
                dc->DrawLine(D2D1::Point2F(cx, 0.0f), D2D1::Point2F(cx, h), crossBrush.get(), 1.0f);
            }
            if (accentBrush) {
                dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 6.0f * dpiScale, 6.0f * dpiScale),
                                accentBrush.get(), 2.0f * dpiScale);
            }

            if (surfaceManager_.dwriteFactory()) {
                const float hintW = 328.0f * dpiScale;
                const float hintH = 34.0f * dpiScale;
                const float hx = (w - hintW) * 0.5f;
                const float hy = 28.0f * dpiScale;
                wil::com_ptr<ID2D1SolidColorBrush> hintBg;
                wil::com_ptr<ID2D1SolidColorBrush> hintBorder;
                wil::com_ptr<ID2D1SolidColorBrush> hintText;
                dc->CreateSolidColorBrush(D2D1::ColorF(0.06f, 0.07f, 0.10f, 0.88f), &hintBg);
                dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f), &hintBorder);
                dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f), &hintText);
                const D2D1_ROUNDED_RECT hintRc = D2D1::RoundedRect(
                    D2D1::RectF(hx, hy, hx + hintW, hy + hintH), 17.0f * dpiScale, 17.0f * dpiScale);
                if (hintBg) dc->FillRoundedRectangle(hintRc, hintBg.get());
                if (hintBorder) dc->DrawRoundedRectangle(hintRc, hintBorder.get(), 1.0f);

                wil::com_ptr<IDWriteTextFormat> fmt;
                if (SUCCEEDED(surfaceManager_.dwriteFactory()->CreateTextFormat(
                        screentranslate::tokens::fonts::kPrimarySans, nullptr,
                        DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, 12.5f * dpiScale, L"zh-CN", &fmt)) &&
                    hintText) {
                    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    const wchar_t* msg = L"拖动鼠标框选翻译区域  ·  右键或 Esc 取消";
                    dc->DrawTextW(msg, static_cast<UINT32>(std::wcslen(msg)), fmt.get(),
                                  hintRc.rect, hintText.get());
                }
            }
        }

        // B11: Show subtle partial-capture badge if one or more monitors were unavailable.
        if (unavailableMonitors_ > 0 && surfaceManager_.dwriteFactory()) {
            const std::wstring badgeMsg =
                L"部分显示器未能捕获（缺失 " + std::to_wstring(unavailableMonitors_) + L" 块）";
            const float bw = 240.0f * dpiScale;
            const float bh = 26.0f * dpiScale;
            const float bx = std::max(8.0f * dpiScale, w - bw - 16.0f * dpiScale);
            const float by = 16.0f * dpiScale;
            wil::com_ptr<ID2D1SolidColorBrush> badgeBg;
            wil::com_ptr<ID2D1SolidColorBrush> badgeFg;
            dc->CreateSolidColorBrush(D2D1::ColorF(0.62f, 0.36f, 0.05f, 0.88f), &badgeBg);
            dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f), &badgeFg);
            const D2D1_ROUNDED_RECT bRc = D2D1::RoundedRect(
                D2D1::RectF(bx, by, bx + bw, by + bh), 13.0f * dpiScale, 13.0f * dpiScale);
            if (badgeBg) dc->FillRoundedRectangle(bRc, badgeBg.get());
            wil::com_ptr<IDWriteTextFormat> bFmt;
            if (SUCCEEDED(surfaceManager_.dwriteFactory()->CreateTextFormat(
                    screentranslate::tokens::fonts::kPrimarySans, nullptr,
                    DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, 11.5f * dpiScale, L"zh-CN", &bFmt)) &&
                badgeFg) {
                bFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                bFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                dc->DrawTextW(badgeMsg.c_str(), static_cast<UINT32>(badgeMsg.size()), bFmt.get(),
                              bRc.rect, badgeFg.get());
            }
        }

        const HRESULT endHr = dc->EndDraw();
        if (FAILED(endHr)) {
            st::domain::log_warn("capture", "overlay_dim_enddraw_failed",
                                 "RenderOverlayWindow EndDraw failed");
        }
        dc->SetTarget(nullptr);
    }

    mw.dimSurface->EndDraw();
}

LRESULT CALLBACK CaptureOverlay::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CaptureOverlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<CaptureOverlay*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<CaptureOverlay*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    auto* mw = reinterpret_cast<MonitorWindow*>(::GetPropW(hwnd, L"ST_MW"));
    if (self && mw) {
        return self->HandleMessage(mw, msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CaptureOverlay::HandleMessage(MonitorWindow* mw, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_LBUTTONDOWN: {
            dragging_ = true;
            ::GetCursorPos(&dragStartVirtualPx_);
            cursorVirtualPx_ = dragStartVirtualPx_;
            ::SetCapture(mw->hwnd);
            RenderAllOverlays();
            return 0;
        }

        case WM_MOUSEMOVE: {
            ::GetCursorPos(&cursorVirtualPx_);
            if (dragging_) {
                const RECT sel = NormalizedSelectionRect();
                const int selW = sel.right - sel.left;
                const int selH = sel.bottom - sel.top;
                regionOversized_ =
                    selW >= 8 && selH >= 8 &&
                    !st::adapters::ocr::ipc::is_region_within_ocr_budget(
                        static_cast<std::uint32_t>(selW), static_cast<std::uint32_t>(selH));
            }
            RenderAllOverlays();
            return 0;
        }

        case WM_LBUTTONUP: {
            if (!dragging_) {
                return 0;
            }
            dragging_ = false;
            ::ReleaseCapture();
            ::GetCursorPos(&cursorVirtualPx_);
            const RECT sel = NormalizedSelectionRect();
            const int selW = sel.right - sel.left;
            const int selH = sel.bottom - sel.top;
            if (selW < 8 || selH < 8) {
                Cancel();
                return 0;
            }
            if (!st::adapters::ocr::ipc::is_region_within_ocr_budget(
                    static_cast<std::uint32_t>(selW), static_cast<std::uint32_t>(selH))) {
                regionOversized_ = true;
                st::domain::log_warn("capture", "overlay_region_oversized",
                                     "Rejected oversized selection: " + std::to_string(selW) +
                                         "x" + std::to_string(selH));
                // Keep overlay open so user can re-drag a smaller region.
                RenderAllOverlays();
                return 0;
            }
            regionOversized_ = false;

            std::vector<CapturedMonitorFrame> frames;
            frames.reserve(windows_.size());
            for (auto& w : windows_) {
                frames.push_back(std::move(w->frame));
            }
            auto cb = callbacks_.onConfirmed;
            CleanupWindowsAndTextures();
            st::domain::log_info("capture", "overlay_confirmed",
                                 "Capture region confirmed: " + std::to_string(selW) + "x" +
                                     std::to_string(selH));
            if (cb) {
                cb(sel, std::move(frames));
            }
            return 0;
        }

        case WM_RBUTTONUP:
            Cancel();
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                Cancel();
                return 0;
            }
            break;

        case WM_DISPLAYCHANGE:
            Cancel();
            return 0;
    }

    return ::DefWindowProcW(mw->hwnd, msg, wParam, lParam);
}

}  // namespace st::platform::windows::ui
