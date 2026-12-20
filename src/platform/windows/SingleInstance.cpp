#include "SingleInstance.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <string_view>

namespace st::platform::windows {

LaunchOptions ParseLaunchOptions(const wchar_t* commandLine) {
    LaunchOptions opts;
    const wchar_t* raw = commandLine ? commandLine : ::GetCommandLineW();
    if (!raw || *raw == L'\0') {
        return opts;
    }

    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(raw, &argc);
    if (!argv) {
        return opts;
    }

    for (int i = 1; i < argc; ++i) {
        std::wstring_view arg(argv[i]);
        if (arg == L"--background") {
            opts.background = true;
        } else if (arg == L"--autostart") {
            opts.autostart = true;
        }
#ifdef _DEBUG
        else if (arg.rfind(L"--ui-dev-url=", 0) == 0) {
            auto url = arg.substr(13);
            if (!url.empty()) {
                opts.uiDevUrl = std::wstring(url);
            }
        }
#endif
    }

    ::LocalFree(argv);
    return opts;
}

bool SingleInstanceGuard::TryAcquire() {
    if (mutex_) {
        return true;
    }

    wil::unique_mutex handle(::CreateMutexW(nullptr, FALSE, kMutexName));
    if (!handle) {
        return false;
    }

    const DWORD err = ::GetLastError();
    if (err == ERROR_ALREADY_EXISTS) {
        return false;
    }

    mutex_ = std::move(handle);
    return true;
}

unsigned int SingleInstanceGuard::GetShowIntentMessageId() {
    static const unsigned int msgId = ::RegisterWindowMessageW(kShowIntentMessageName);
    return msgId;
}

bool SingleInstanceGuard::ForwardShowIntentToExisting() {
    HWND existing = ::FindWindowW(kMessageWindowClass, nullptr);
    if (!existing) {
        return false;
    }

    DWORD existingPid = 0;
    ::GetWindowThreadProcessId(existing, &existingPid);
    if (existingPid != 0) {
        ::AllowSetForegroundWindow(existingPid);
    }

    const unsigned int showMsg = GetShowIntentMessageId();
    if (showMsg == 0) {
        return false;
    }
    return ::PostMessageW(existing, showMsg, 0, 0) != FALSE;
}

}  // namespace st::platform::windows
