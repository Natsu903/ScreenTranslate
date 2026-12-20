#include "MessageWindow.hpp"
#include "SingleInstance.hpp"

#include <wtsapi32.h>

#include <memory>
#include <utility>

#pragma comment(lib, "wtsapi32.lib")

namespace st::platform::windows {

MessageWindow::~MessageWindow() {
    Destroy();
}

bool MessageWindow::Create(HINSTANCE hInstance, Callbacks callbacks) {
    if (hwnd_) {
        return true;
    }

    hInstance_ = hInstance ? hInstance : ::GetModuleHandleW(nullptr);
    callbacks_ = std::move(callbacks);
    taskbarCreatedMsg_ = ::RegisterWindowMessageW(L"TaskbarCreated");
    showIntentMsg_ = SingleInstanceGuard::GetShowIntentMessageId();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &MessageWindow::WindowProc;
    wc.hInstance = hInstance_;
    wc.lpszClassName = SingleInstanceGuard::kMessageWindowClass;

    if (!::RegisterClassExW(&wc)) {
        if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
    }

    hwnd_ = ::CreateWindowExW(
        WS_EX_TOOLWINDOW,
        SingleInstanceGuard::kMessageWindowClass,
        L"ScreenTranslate",
        WS_POPUP,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        hInstance_,
        this);

    if (hwnd_) {
        ::WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);
    }

    return hwnd_ != nullptr;
}

void MessageWindow::Destroy() {
    if (hwnd_) {
        for (const auto& [id, _] : delayedTasks_) {
            ::KillTimer(hwnd_, id);
        }
        delayedTasks_.clear();
        ::WTSUnRegisterSessionNotification(hwnd_);
        ::DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

bool MessageWindow::PostInvoke(std::function<void()> fn) const {
    if (!hwnd_ || !fn) {
        return false;
    }
    auto* heapFn = new std::function<void()>(std::move(fn));
    if (!::PostMessageW(hwnd_, kInvokeCallbackMsg, 0, reinterpret_cast<LPARAM>(heapFn))) {
        delete heapFn;
        return false;
    }
    return true;
}

bool MessageWindow::PostInvokeDelayed(UINT delayMs, std::function<void()> fn) {
    if (!hwnd_ || !fn) {
        return false;
    }
    const UINT_PTR timerId = nextDelayedTimerId_++;
    if (nextDelayedTimerId_ > kDelayedInvokeTimerBase + 256) {
        nextDelayedTimerId_ = kDelayedInvokeTimerBase;
    }
    delayedTasks_[timerId] = std::move(fn);
    if (::SetTimer(hwnd_, timerId, delayMs, nullptr) == 0) {
        delayedTasks_.erase(timerId);
        return false;
    }
    return true;
}

LRESULT CALLBACK MessageWindow::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MessageWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MessageWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MessageWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleMessage(msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MessageWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        if (callbacks_.onTaskbarCreated) {
            callbacks_.onTaskbarCreated();
        }
        return 0;
    }

    if (showIntentMsg_ != 0 && msg == showIntentMsg_) {
        if (callbacks_.onShowIntent) {
            callbacks_.onShowIntent();
        }
        return 0;
    }

    switch (msg) {
        case kTrayCallbackMsg:
            if (callbacks_.onTrayMessage) {
                callbacks_.onTrayMessage(wParam, lParam);
            }
            return 0;

        case kInvokeCallbackMsg: {
            std::unique_ptr<std::function<void()>> fn(
                reinterpret_cast<std::function<void()>*>(lParam));
            if (fn && *fn) {
                (*fn)();
            }
            return 0;
        }

        case WM_COMMAND:
            if (callbacks_.onCommand) {
                callbacks_.onCommand(LOWORD(wParam));
            }
            return 0;

        case WM_TIMER: {
            const auto timerId = static_cast<UINT_PTR>(wParam);
            auto it = delayedTasks_.find(timerId);
            if (it != delayedTasks_.end()) {
                ::KillTimer(hwnd_, timerId);
                auto fn = std::move(it->second);
                delayedTasks_.erase(it);
                if (fn) {
                    fn();
                }
                return 0;
            }
            return ::DefWindowProcW(hwnd_, msg, wParam, lParam);
        }

        case WM_HOTKEY:
            if (callbacks_.onHotkey) {
                callbacks_.onHotkey(static_cast<int>(wParam));
            }
            return 0;

        case WM_SETTINGCHANGE:
            if (callbacks_.onSettingChange) {
                callbacks_.onSettingChange(reinterpret_cast<const wchar_t*>(lParam));
            }
            return 0;

        case WM_DWMCOLORIZATIONCOLORCHANGED:
            if (callbacks_.onAccentColorChanged) {
                callbacks_.onAccentColorChanged();
            }
            return 0;

        case WM_WTSSESSION_CHANGE:
            if (callbacks_.onSessionLockChanged) {
                if (wParam == WTS_SESSION_LOCK) {
                    callbacks_.onSessionLockChanged(true);
                } else if (wParam == WTS_SESSION_UNLOCK) {
                    callbacks_.onSessionLockChanged(false);
                }
            }
            return 0;

        case WM_POWERBROADCAST:
            if (callbacks_.onPowerStateChanged) {
                if (wParam == PBT_APMSUSPEND) {
                    callbacks_.onPowerStateChanged(true);
                } else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
                    callbacks_.onPowerStateChanged(false);
                }
            }
            return TRUE;

        case WM_QUERYENDSESSION:
            // Never block Windows shutdown/logoff (§9.8, §9.9).
            return TRUE;

        case WM_ENDSESSION:
            if (wParam == TRUE) {
                if (callbacks_.onEndSession) {
                    callbacks_.onEndSession();
                }
                ::PostQuitMessage(0);
            }
            return 0;

        case WM_NCDESTROY:
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            return 0;

        default:
            return ::DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

}  // namespace st::platform::windows
