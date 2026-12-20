#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace st::platform::windows {

struct SystemVisualState {
    bool darkMode{false};
    bool highContrast{false};
    bool reduceMotion{false};
    std::string accentHex;  // "#RRGGBB" from UISettings::GetColorValue(Accent)
};

/// Queries Windows system theme, high-contrast, client-area animation preference,
/// and Windows 10/11 accent color via UISettings COM/WinRT.
SystemVisualState QuerySystemVisualState();

}  // namespace st::platform::windows
