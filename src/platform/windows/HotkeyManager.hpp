#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <vector>

namespace st::platform::windows {

/// Global hotkey with safe hot-swap (§8.1 #1): new combo is registered under a
/// temporary ID first; the old combo is released only on success.
class HotkeyManager {
public:
    static constexpr int kCaptureHotkeyIdA = 0x5701;
    static constexpr int kCaptureHotkeyIdB = 0x5702;

    HotkeyManager() = default;
    ~HotkeyManager();

    HotkeyManager(const HotkeyManager&) = delete;
    HotkeyManager& operator=(const HotkeyManager&) = delete;

    /// Parses settings strings ("control","alt","shift","win" + "T" / "0".."9" / "F1".."F12")
    /// into Win32 values.
    static bool Parse(const std::vector<std::string>& modifiers, const std::string& key,
                      UINT& outModifiers, UINT& outVk);
    static std::wstring FormatWin32Hotkey(UINT modifiers, UINT vk);

    /// Returns true on success (also when the combination is unchanged).
    /// On failure the previous registration stays active and lastError() holds GetLastError.
    bool Apply(HWND ownerHwnd, UINT modifiers, UINT vk);

    void Unregister();
    bool is_registered() const noexcept { return activeId_ != 0; }
    UINT active_modifiers() const noexcept { return activeMods_; }
    UINT active_vk() const noexcept { return activeVk_; }
    std::wstring FormatActiveHotkey() const;
    bool IsCaptureHotkey(int id) const noexcept { return id == activeId_ && activeId_ != 0; }
    DWORD lastError() const noexcept { return lastError_; }

private:
    HWND hwnd_{nullptr};
    int activeId_{0};
    UINT activeMods_{0};
    UINT activeVk_{0};
    DWORD lastError_{0};
};

}  // namespace st::platform::windows
