#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <wil/com.h>

#include <functional>
#include <memory>
#include <vector>

#include "../CaptureService.hpp"

namespace st::platform::windows::ui {

class SurfaceManager;

/// Per-monitor full-screen native DComp capture selection overlay (§9.5).
class CaptureOverlay {
public:
    struct Callbacks {
        std::function<void(RECT selectedVirtualRectPx,
                           std::vector<CapturedMonitorFrame> frames)>
            onConfirmed;
        std::function<void()> onCancelled;
    };

    explicit CaptureOverlay(SurfaceManager& surfaceManager);
    ~CaptureOverlay();

    CaptureOverlay(const CaptureOverlay&) = delete;
    CaptureOverlay& operator=(const CaptureOverlay&) = delete;

    bool Show(HINSTANCE hInstance, std::vector<CapturedMonitorFrame> frames, bool darkMode,
              bool reduceMotion, Callbacks callbacks,
              std::size_t unavailableMonitors = 0);
    void Cancel();
    bool is_active() const noexcept { return active_; }

private:
    struct MonitorWindow {
        CapturedMonitorFrame frame;
        HWND hwnd{nullptr};
        wil::com_ptr<IDCompositionTarget> dcompTarget;
        wil::com_ptr<IDCompositionVisual> rootVisual;
        wil::com_ptr<IDCompositionVisual> bgVisual;
        wil::com_ptr<IDCompositionVisual> dimVisual;
        wil::com_ptr<IDCompositionSurface> bgSurface;
        wil::com_ptr<IDCompositionSurface> dimSurface;
        wil::com_ptr<ID2D1Bitmap1> srcBitmap;
    };

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(MonitorWindow* mw, UINT msg, WPARAM wParam, LPARAM lParam);

    void RenderDimmedBackground(MonitorWindow& mw);
    void RenderAllOverlays();
    void RenderOverlayWindow(MonitorWindow& mw);
    void CleanupWindowsAndTextures();

    RECT NormalizedSelectionRect() const noexcept;

    SurfaceManager& surfaceManager_;
    HINSTANCE hInstance_{nullptr};
    Callbacks callbacks_;
    bool active_{false};
    bool darkMode_{false};
    bool reduceMotion_{false};

    bool dragging_{false};
    bool regionOversized_{false};
    std::size_t unavailableMonitors_{0};
    POINT dragStartVirtualPx_{};
    POINT cursorVirtualPx_{};
    std::vector<std::unique_ptr<MonitorWindow>> windows_;
};

}  // namespace st::platform::windows::ui
