#include "SelectionMonitor.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace st::platform::windows {

namespace {

constexpr const wchar_t* kInputWindowClass = L"ScreenTranslate_RawInputWindow_v1";
constexpr UINT_PTR kDragDebounceTimerId = 7001;
constexpr UINT_PTR kHoverDelayTimerId = 7002;
constexpr UINT kConfigUpdatedMsg = WM_APP + 10;

bool ExceededDragThreshold(POINT a, POINT b) {
    const int cx = std::max(8, ::GetSystemMetrics(SM_CXDRAG) * 2);
    const int cy = std::max(8, ::GetSystemMetrics(SM_CYDRAG) * 2);
    return std::abs(b.x - a.x) >= cx || std::abs(b.y - a.y) >= cy;
}

bool IsCurrentCursorIBeam() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!::GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || !ci.hCursor) {
        return false;
    }
    static HCURSOR ibeamCursor = ::LoadCursorW(nullptr, IDC_IBEAM);
    return ci.hCursor == ibeamCursor;
}

bool ExceededHoverTolerance(POINT a, POINT b, HWND refHwnd) {
    UINT dpi = 96;
    if (HMONITOR mon = ::MonitorFromPoint(b, MONITOR_DEFAULTTONEAREST)) {
        (void)mon;
    }
    if (refHwnd) {
        dpi = ::GetDpiForWindow(refHwnd);
    }
    const int tolPx = ::MulDiv(4, static_cast<int>(dpi ? dpi : 96), 96);
    return std::abs(b.x - a.x) > tolPx || std::abs(b.y - a.y) > tolPx;
}

bool IsCardOrOverlayWindow(HWND hwnd) {
    if (!hwnd) {
        return false;
    }
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ::GetCurrentProcessId()) {
        return false;
    }
    HWND root = ::GetAncestor(hwnd, GA_ROOT);
    HWND target = root ? root : hwnd;
    wchar_t cls[64]{};
    if (::GetClassNameW(target, cls, static_cast<int>(std::size(cls))) <= 0) {
        return false;
    }
    return std::wcscmp(cls, L"ScreenTranslate_CardSurface_v1") == 0 ||
           std::wcscmp(cls, L"ScreenTranslate_CaptureOverlay_v1") == 0;
}

}  // namespace

SelectionMonitor::~SelectionMonitor() {
    Stop();
}

void SelectionMonitor::Configure(const SelectionMonitorConfig& config,
                                 SelectionMonitorCallbacks callbacks) {
    const bool wantRunning =
        config.dragEnabled || config.hoverEnabled || config.watchOutsideClick;
    {
        std::lock_guard lock(mutex_);
        config_ = config;
        callbacks_ = std::move(callbacks);
    }
    ++generation_;

    if (!wantRunning) {
        Stop();
        return;
    }

    if (running_.load()) {
        if (hwnd_) {
            ::PostMessageW(hwnd_, kConfigUpdatedMsg, 0, 0);
        }
        return;
    }

    running_.store(true);
    thread_ = std::jthread([this](std::stop_token st) { InputThreadMain(st); });
}

void SelectionMonitor::Stop() {
    if (!running_.exchange(false)) {
        return;
    }
    ++generation_;
    if (hwnd_) {
        ::PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    } else if (threadId_ != 0) {
        ::PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    }
    if (thread_.joinable()) {
        thread_.request_stop();
        thread_.join();
    }
    hwnd_ = nullptr;
    threadId_ = 0;
}

std::uint64_t SelectionMonitor::InvalidateGeneration() {
    return ++generation_;
}

void SelectionMonitor::InputThreadMain(std::stop_token stopToken) {
    threadId_ = ::GetCurrentThreadId();
    const HINSTANCE hInst = ::GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &SelectionMonitor::WindowProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kInputWindowClass;
    ::RegisterClassExW(&wc);

    hwnd_ = ::CreateWindowExW(
        0, kInputWindowClass, L"ScreenTranslateRawInput", WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, hInst, this);

    if (!hwnd_) {
        running_.store(false);
        return;
    }

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;  // Generic Desktop
    rid.usUsage = 0x02;      // Mouse ONLY (never keyboard)
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = hwnd_;
    ::RegisterRawInputDevices(&rid, 1, sizeof(rid));

    MSG msg{};
    while (!stopToken.stop_requested() && ::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    // Unregister Raw Input immediately (§7.1)
    rid.dwFlags = RIDEV_REMOVE;
    rid.hwndTarget = nullptr;
    ::RegisterRawInputDevices(&rid, 1, sizeof(rid));

    if (hwnd_) {
        ::DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    running_.store(false);
}

LRESULT CALLBACK SelectionMonitor::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SelectionMonitor* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<SelectionMonitor*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<SelectionMonitor*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleMessage(msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT SelectionMonitor::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_INPUT: {
            UINT size = 0;
            ::GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size,
                              sizeof(RAWINPUTHEADER));
            if (size > 0 && size <= 1024) {
                std::vector<BYTE> buf(size);
                if (::GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buf.data(),
                                      &size, sizeof(RAWINPUTHEADER)) == size) {
                    const auto* raw = reinterpret_cast<const RAWINPUT*>(buf.data());
                    if (raw->header.dwType == RIM_TYPEMOUSE) {
                        HandleRawMouse(raw->data.mouse);
                    }
                }
            }
            return 0;
        }

        case kConfigUpdatedMsg: {
            ::KillTimer(hwnd_, kDragDebounceTimerId);
            ::KillTimer(hwnd_, kHoverDelayTimerId);
            leftDown_ = false;
            hasHoverAnchor_ = false;
            return 0;
        }

        case WM_TIMER: {
            if (wParam == kDragDebounceTimerId) {
                ::KillTimer(hwnd_, kDragDebounceTimerId);
                SelectionMonitorCallbacks cb;
                bool dragEnabled = false;
                {
                    std::lock_guard lock(mutex_);
                    cb = callbacks_;
                    dragEnabled = config_.dragEnabled;
                }
                if (dragEnabled && cb.onGestureTriggered &&
                    pendingDragGen_ == generation_.load()) {
                    SelectionGestureEvent ev;
                    ev.kind = SelectionGestureKind::Drag;
                    ev.generation = pendingDragGen_;
                    ev.downPoint = downPt_;
                    ev.upPoint = pendingDragUpPt_;
                    ev.targetRootHwnd = pendingDragRootHwnd_;
                    ev.wasIBeamCursor = downWasIBeam_ || IsCurrentCursorIBeam();
                    cb.onGestureTriggered(ev);
                }
                return 0;
            }
            if (wParam == kHoverDelayTimerId) {
                ::KillTimer(hwnd_, kHoverDelayTimerId);
                if (leftDown_) {
                    return 0;
                }
                POINT curPt{};
                ::GetCursorPos(&curPt);
                if (hasHoverAnchor_ && ExceededHoverTolerance(hoverAnchor_, curPt, hwnd_)) {
                    return 0;
                }
                SelectionMonitorCallbacks cb;
                bool hoverEnabled = false;
                {
                    std::lock_guard lock(mutex_);
                    cb = callbacks_;
                    hoverEnabled = config_.hoverEnabled;
                }
                if (hoverEnabled && cb.onGestureTriggered) {
                    SelectionGestureEvent ev;
                    ev.kind = SelectionGestureKind::Hover;
                    ev.generation = generation_.load();
                    ev.downPoint = curPt;
                    ev.upPoint = curPt;
                    cb.onGestureTriggered(ev);
                }
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            ::KillTimer(hwnd_, kDragDebounceTimerId);
            ::KillTimer(hwnd_, kHoverDelayTimerId);
            ::PostQuitMessage(0);
            return 0;
    }

    return ::DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void SelectionMonitor::HandleRawMouse(const RAWMOUSE& mouse) {
    SelectionMonitorConfig cfg;
    SelectionMonitorCallbacks cb;
    {
        std::lock_guard lock(mutex_);
        cfg = config_;
        cb = callbacks_;
    }

    const USHORT flags = mouse.usButtonFlags;

    if (flags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL)) {
        POINT pt{};
        ::GetCursorPos(&pt);
        HWND hit = ::WindowFromPoint(pt);
        DWORD hitPid = 0;
        if (hit) {
            ::GetWindowThreadProcessId(hit, &hitPid);
        }
        if (hitPid == ::GetCurrentProcessId()) {
            return;
        }
        // Scrolling outside our own windows invalidates current hover/drag generation (§7.2 #2)
        ++generation_;
        ::KillTimer(hwnd_, kDragDebounceTimerId);
        ::KillTimer(hwnd_, kHoverDelayTimerId);
        hasHoverAnchor_ = false;
        if (cb.onHoverCancelled) {
            cb.onHoverCancelled();
        }
        return;
    }

    if (flags & RI_MOUSE_LEFT_BUTTON_DOWN) {
        POINT pt{};
        ::GetCursorPos(&pt);
        HWND hit = ::WindowFromPoint(pt);
        if (IsCardOrOverlayWindow(hit)) {
            // Clicking or dragging inside our own floating card or capture overlay must never
            // dismiss it or start a global selection gesture.
            return;
        }
        if (cb.onOutsideClick) {
            cb.onOutsideClick(pt);
        }
        DWORD hitPid = 0;
        if (hit) {
            ::GetWindowThreadProcessId(hit, &hitPid);
        }
        if (hitPid == ::GetCurrentProcessId()) {
            // Clicking inside our own MainWindow cancels hover but does not start global drag.
            ::KillTimer(hwnd_, kHoverDelayTimerId);
            ::KillTimer(hwnd_, kDragDebounceTimerId);
            hasHoverAnchor_ = false;
            if (cb.onHoverCancelled) {
                cb.onHoverCancelled();
            }
            return;
        }
        if (!cfg.dragEnabled && !cfg.hoverEnabled) {
            return;
        }
        bool isNonClientDrag = false;
        if (hit) {
            DWORD_PTR htRes = 0;
            if (::SendMessageTimeoutW(hit, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y),
                                      SMTO_ABORTIFHUNG | SMTO_BLOCK, 30, &htRes)) {
                const LRESULT ht = static_cast<LRESULT>(htRes);
                switch (ht) {
                    case HTCAPTION:
                    case HTSYSMENU:
                    case HTMINBUTTON:
                    case HTMAXBUTTON:
                    case HTCLOSE:
                    case HTVSCROLL:
                    case HTHSCROLL:
                    case HTLEFT:
                    case HTRIGHT:
                    case HTTOP:
                    case HTBOTTOM:
                    case HTTOPLEFT:
                    case HTTOPRIGHT:
                    case HTBOTTOMLEFT:
                    case HTBOTTOMRIGHT:
                    case HTSIZE:
                        isNonClientDrag = true;
                        break;
                    default:
                        break;
                }
            }
        }
        // Mouse-down cancels hover immediately; drag has priority (§7.1)
        ::KillTimer(hwnd_, kHoverDelayTimerId);
        ::KillTimer(hwnd_, kDragDebounceTimerId);
        hasHoverAnchor_ = false;
        if (cb.onHoverCancelled) {
            cb.onHoverCancelled();
        }
        if (isNonClientDrag) {
            leftDown_ = false;
            downWasIBeam_ = false;
            return;
        }
        leftDown_ = true;
        downWasIBeam_ = IsCurrentCursorIBeam();
        downPt_ = pt;
        return;
    }

    if (flags & RI_MOUSE_LEFT_BUTTON_UP) {
        const bool wasDown = leftDown_;
        leftDown_ = false;
        if (wasDown && cfg.dragEnabled) {
            POINT upPt{};
            ::GetCursorPos(&upPt);
            if (ExceededDragThreshold(downPt_, upPt)) {
                pendingDragUpPt_ = upPt;
                pendingDragGen_ = ++generation_;
                HWND hitUp = ::WindowFromPoint(upPt);
                pendingDragRootHwnd_ = hitUp ? ::GetAncestor(hitUp, GA_ROOT) : nullptr;
                ::SetTimer(hwnd_, kDragDebounceTimerId,
                           static_cast<UINT>(std::clamp(cfg.selectionDebounceMs, 50, 600)),
                           nullptr);
            }
        }
        return;
    }

    if ((flags & (RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN)) != 0) {
        POINT pt{};
        ::GetCursorPos(&pt);
        HWND hit = ::WindowFromPoint(pt);
        if (!IsCardOrOverlayWindow(hit)) {
            ::KillTimer(hwnd_, kHoverDelayTimerId);
            hasHoverAnchor_ = false;
            if (cb.onOutsideClick) {
                cb.onOutsideClick(pt);
            }
        }
        return;
    }

    // Mouse movement
    if ((mouse.lLastX != 0 || mouse.lLastY != 0) && (cfg.dragEnabled || cfg.hoverEnabled)) {
        POINT curPt{};
        ::GetCursorPos(&curPt);
        if (cb.onCursorMoved) {
            cb.onCursorMoved(curPt);
        }

        if (cfg.hoverEnabled && !leftDown_) {
            if (!hasHoverAnchor_ || ExceededHoverTolerance(hoverAnchor_, curPt, hwnd_)) {
                hoverAnchor_ = curPt;
                hasHoverAnchor_ = true;
                ::SetTimer(hwnd_, kHoverDelayTimerId,
                           static_cast<UINT>(std::clamp(cfg.hoverDelayMs, 200, 2000)),
                           nullptr);
            }
        }
    }
}

}  // namespace st::platform::windows
