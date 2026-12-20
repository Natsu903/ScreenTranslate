#include "TrayIcon.hpp"

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cwchar>

namespace st::platform::windows {

namespace {

void CopyTruncated(wchar_t* dst, size_t dstCount, const std::wstring& src) {
    if (dstCount == 0) {
        return;
    }
    const size_t n = std::min(src.size(), dstCount - 1);
    std::wmemcpy(dst, src.data(), n);
    dst[n] = L'\0';
}

}  // namespace

TrayIcon::~TrayIcon() {
    Unregister();
    if (ownsIcon_ && icon_) {
        ::DestroyIcon(icon_);
        icon_ = nullptr;
    }
}

bool TrayIcon::Register(HWND ownerHwnd, UINT callbackMsg, HICON icon) {
    ownerHwnd_ = ownerHwnd;
    callbackMsg_ = callbackMsg;
    if (icon) {
        if (ownsIcon_ && icon_) {
            ::DestroyIcon(icon_);
        }
        icon_ = icon;
        ownsIcon_ = false;
    } else if (!icon_) {
        icon_ = ::LoadIconW(nullptr, IDI_APPLICATION);
        ownsIcon_ = false;
    }
    return AddIconInternal();
}

bool TrayIcon::ReRegister() {
    if (!ownerHwnd_) {
        return false;
    }
    registered_ = false;
    return AddIconInternal();
}

void TrayIcon::Unregister() {
    if (!registered_ || !ownerHwnd_) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = ownerHwnd_;
    nid.uID = kTrayIconId;
    ::Shell_NotifyIconW(NIM_DELETE, &nid);
    registered_ = false;
}

bool TrayIcon::AddIconInternal() {
    if (!ownerHwnd_) {
        return false;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = ownerHwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = callbackMsg_;
    nid.hIcon = icon_;
    CopyTruncated(nid.szTip, sizeof(nid.szTip) / sizeof(wchar_t), tooltip_);

    if (!::Shell_NotifyIconW(NIM_ADD, &nid)) {
        registered_ = false;
        return false;
    }

    nid.uVersion = NOTIFYICON_VERSION_4;
    version4_ = (::Shell_NotifyIconW(NIM_SETVERSION, &nid) == TRUE);
    registered_ = true;
    return true;
}

void TrayIcon::UpdateTooltip(const std::wstring& tooltip) {
    tooltip_ = tooltip;
    if (!registered_ || !ownerHwnd_) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = ownerHwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_TIP | NIF_SHOWTIP;
    CopyTruncated(nid.szTip, sizeof(nid.szTip) / sizeof(wchar_t), tooltip_);
    ::Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::ShowInfoNotification(const std::wstring& title, const std::wstring& message) {
    if (!registered_ || !ownerHwnd_) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = ownerHwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    CopyTruncated(nid.szInfoTitle, sizeof(nid.szInfoTitle) / sizeof(wchar_t), title);
    CopyTruncated(nid.szInfo, sizeof(nid.szInfo) / sizeof(wchar_t), message);
    ::Shell_NotifyIconW(NIM_MODIFY, &nid);
}

bool TrayIcon::HandleTrayMessage(WPARAM wParam, LPARAM lParam, const TrayMenuState& menuState,
                                 bool& outOpenMainWindow) {
    outOpenMainWindow = false;
    const UINT event = LOWORD(lParam);

    if (version4_) {
        switch (event) {
            case NIN_SELECT:
            case NIN_KEYSELECT:
                outOpenMainWindow = true;
                return true;

            case WM_CONTEXTMENU: {
                POINT pt{};
                pt.x = GET_X_LPARAM(wParam);
                pt.y = GET_Y_LPARAM(wParam);
                if ((pt.x == -1 && pt.y == -1) || (pt.x == 0 && pt.y == 0)) {
                    ::GetCursorPos(&pt);
                }
                ShowContextMenu(pt, menuState);
                return true;
            }

            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
                // Under NOTIFYICON_VERSION_4, Explorer sends NIN_SELECT and WM_CONTEXTMENU;
                // handling raw button-up here causes duplicate actions and menu lockups.
                return false;

            default:
                return false;
        }
    }

    switch (event) {
        case WM_LBUTTONUP:
            outOpenMainWindow = true;
            return true;

        case WM_RBUTTONUP: {
            POINT pt{};
            ::GetCursorPos(&pt);
            ShowContextMenu(pt, menuState);
            return true;
        }

        default:
            return false;
    }
}

void TrayIcon::ShowContextMenu(POINT anchorPt, const TrayMenuState& state) {
    if (!ownerHwnd_ || menuOpen_) {
        return;
    }
    if (lastMenuClosedTick_ != 0 && (::GetTickCount64() - lastMenuClosedTick_) < 120) {
        return;
    }

    HMENU menu = ::CreatePopupMenu();
    if (!menu) {
        return;
    }
    menuOpen_ = true;

    ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(TrayCommandId::OpenMainWindow),
                  L"打开翻译窗口");
    ::SetMenuDefaultItem(menu, static_cast<UINT>(TrayCommandId::OpenMainWindow), FALSE);

    const std::wstring captureLabel =
        state.hotkeyLabel.empty() ? L"截图翻译" : (L"截图翻译\t" + state.hotkeyLabel);
    ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(TrayCommandId::CaptureScreenshot),
                  captureLabel.c_str());

    const std::wstring dragLabel = L"拖选后自动翻译为" + state.targetLanguageLabel;
    ::AppendMenuW(menu,
                  MF_STRING | (state.dragTranslateEnabled ? MF_CHECKED : MF_UNCHECKED),
                  static_cast<UINT_PTR>(TrayCommandId::ToggleDragTranslate),
                  dragLabel.c_str());

    ::AppendMenuW(menu,
                  MF_STRING | (state.hoverTranslateEnabled ? MF_CHECKED : MF_UNCHECKED),
                  static_cast<UINT_PTR>(TrayCommandId::ToggleHoverTranslate),
                  L"悬停取词");

    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    const std::wstring modelLine = L"模型  " + state.modelSummaryLabel;
    ::AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, modelLine.c_str());

    ::AppendMenuW(menu,
                  MF_STRING | (state.canLoadModel ? MF_ENABLED : (MF_DISABLED | MF_GRAYED)),
                  static_cast<UINT_PTR>(TrayCommandId::LoadModelNow),
                  L"立即加载");

    ::AppendMenuW(menu,
                  MF_STRING | (state.canUnloadModel ? MF_ENABLED : (MF_DISABLED | MF_GRAYED)),
                  static_cast<UINT_PTR>(TrayCommandId::UnloadModel),
                  state.unloadWhenDone ? L"完成后释放" : L"释放模型");

    ::AppendMenuW(menu,
                  MF_STRING | (state.keepLoaded ? MF_CHECKED : MF_UNCHECKED),
                  static_cast<UINT_PTR>(TrayCommandId::ToggleKeepLoaded),
                  L"本次保持加载");

    ::AppendMenuW(menu,
                  MF_STRING | (state.pauseAutoLoad ? MF_CHECKED : MF_UNCHECKED),
                  static_cast<UINT_PTR>(TrayCommandId::TogglePauseAutoLoad),
                  L"暂停自动加载");

    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    ::AppendMenuW(menu,
                  MF_STRING | (state.localApiEnabled ? MF_CHECKED : MF_UNCHECKED),
                  static_cast<UINT_PTR>(TrayCommandId::ToggleLocalApi),
                  L"启用本机 API");

    ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(TrayCommandId::OpenModelSettings),
                  L"模型目录与设置…");

    ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(TrayCommandId::ExitApp),
                  L"退出");

    const UINT flags =
        TPM_RIGHTBUTTON | TPM_BOTTOMALIGN |
        (::GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN);

    // Required per MSDN so the menu closes properly when clicking outside.
    ::SetForegroundWindow(ownerHwnd_);
    ::TrackPopupMenuEx(menu, flags, anchorPt.x, anchorPt.y, ownerHwnd_, nullptr);
    ::PostMessageW(ownerHwnd_, WM_NULL, 0, 0);

    ::DestroyMenu(menu);
    menuOpen_ = false;
    lastMenuClosedTick_ = ::GetTickCount64();
}

}  // namespace st::platform::windows
