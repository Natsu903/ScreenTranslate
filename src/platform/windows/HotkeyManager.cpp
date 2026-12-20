#include "HotkeyManager.hpp"

#include <algorithm>
#include <cctype>

namespace st::platform::windows {

HotkeyManager::~HotkeyManager() {
    Unregister();
}

bool HotkeyManager::Parse(const std::vector<std::string>& modifiers, const std::string& key,
                          UINT& outModifiers, UINT& outVk) {
    UINT mods = 0;
    for (const auto& m : modifiers) {
        std::string lower = m;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == "control" || lower == "ctrl") mods |= MOD_CONTROL;
        else if (lower == "alt") mods |= MOD_ALT;
        else if (lower == "shift") mods |= MOD_SHIFT;
        else if (lower == "win" || lower == "windows") mods |= MOD_WIN;
        else return false;
    }
    if (mods == 0 || key.empty()) {
        return false;
    }
    std::string upper = key;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });

    UINT vk = 0;
    if (upper.size() == 1) {
        const char c = upper[0];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            vk = static_cast<UINT>(c);
        } else {
            return false;
        }
    } else if (upper.size() >= 2 && upper.size() <= 3 && upper[0] == 'F') {
        int fNum = 0;
        for (std::size_t i = 1; i < upper.size(); ++i) {
            if (upper[i] < '0' || upper[i] > '9') {
                return false;
            }
            fNum = fNum * 10 + (upper[i] - '0');
        }
        if (fNum < 1 || fNum > 12) {
            return false;
        }
        vk = static_cast<UINT>(VK_F1 + (fNum - 1));
    } else {
        return false;
    }

    outModifiers = mods;
    outVk = vk;
    return true;
}

bool HotkeyManager::Apply(HWND ownerHwnd, UINT modifiers, UINT vk) {
    lastError_ = 0;
    if (activeId_ != 0 && hwnd_ == ownerHwnd && activeMods_ == modifiers && activeVk_ == vk) {
        return true;
    }

    const int newId = (activeId_ == kCaptureHotkeyIdA) ? kCaptureHotkeyIdB : kCaptureHotkeyIdA;
    if (!::RegisterHotKey(ownerHwnd, newId, modifiers | MOD_NOREPEAT, vk)) {
        lastError_ = ::GetLastError();
        return false;
    }
    if (activeId_ != 0 && hwnd_) {
        ::UnregisterHotKey(hwnd_, activeId_);
    }
    hwnd_ = ownerHwnd;
    activeId_ = newId;
    activeMods_ = modifiers;
    activeVk_ = vk;
    return true;
}

std::wstring HotkeyManager::FormatWin32Hotkey(UINT modifiers, UINT vk) {
    if (modifiers == 0 || vk == 0) {
        return {};
    }
    std::wstring out;
    auto append = [&out](std::wstring_view part) {
        if (!out.empty()) {
            out.push_back(L'+');
        }
        out.append(part);
    };
    if ((modifiers & MOD_CONTROL) != 0) append(L"Ctrl");
    if ((modifiers & MOD_SHIFT) != 0) append(L"Shift");
    if ((modifiers & MOD_ALT) != 0) append(L"Alt");
    if ((modifiers & MOD_WIN) != 0) append(L"Win");
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        out.push_back(L'+');
        out.push_back(static_cast<wchar_t>(vk));
    } else if (vk >= VK_F1 && vk <= VK_F12) {
        out.push_back(L'+');
        out.push_back(L'F');
        out.append(std::to_wstring(static_cast<int>(vk - VK_F1) + 1));
    } else {
        return {};
    }
    return out;
}

std::wstring HotkeyManager::FormatActiveHotkey() const {
    return is_registered() ? FormatWin32Hotkey(activeMods_, activeVk_) : std::wstring{};
}

void HotkeyManager::Unregister() {
    if (activeId_ != 0 && hwnd_) {
        ::UnregisterHotKey(hwnd_, activeId_);
    }
    activeId_ = 0;
    activeMods_ = 0;
    activeVk_ = 0;
    lastError_ = 0;
    hwnd_ = nullptr;
}

}  // namespace st::platform::windows
