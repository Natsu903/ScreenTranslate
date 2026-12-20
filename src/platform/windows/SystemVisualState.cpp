#include "SystemVisualState.hpp"

#include <roapi.h>
#include <windows.ui.viewmanagement.h>
#include <winstring.h>
#include <wil/com.h>

#include <cstdio>

namespace st::platform::windows {

namespace {

bool QuerySystemDarkMode() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (::RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme",
            RRF_RT_REG_DWORD,
            nullptr,
            &value,
            &size) == ERROR_SUCCESS) {
        return value == 0;
    }
    return false;
}

bool QueryHighContrast() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return ::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
           (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

bool QueryReduceMotion() {
    BOOL clientAnimations = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &clientAnimations, 0)) {
        return clientAnimations == FALSE;
    }
    return false;
}

std::string QuerySystemAccentHex() {
    HSTRING_HEADER hdr{};
    HSTRING clsName = nullptr;
    const wchar_t* kClass = RuntimeClass_Windows_UI_ViewManagement_UISettings;
    if (FAILED(::WindowsCreateStringReference(
            kClass, static_cast<UINT32>(std::wcslen(kClass)), &hdr, &clsName))) {
        return {};
    }

    wil::com_ptr<IInspectable> insp;
    if (FAILED(::RoActivateInstance(clsName, &insp)) || !insp) {
        return {};
    }

    wil::com_ptr<ABI::Windows::UI::ViewManagement::IUISettings3> uiSettings3;
    if (FAILED(insp->QueryInterface(IID_PPV_ARGS(&uiSettings3))) || !uiSettings3) {
        return {};
    }

    ABI::Windows::UI::Color color{};
    if (FAILED(uiSettings3->GetColorValue(
            ABI::Windows::UI::ViewManagement::UIColorType_Accent, &color))) {
        return {};
    }

    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X",
                  static_cast<unsigned>(color.R),
                  static_cast<unsigned>(color.G),
                  static_cast<unsigned>(color.B));
    return std::string(buf);
}

}  // namespace

SystemVisualState QuerySystemVisualState() {
    SystemVisualState state;
    state.darkMode = QuerySystemDarkMode();
    state.highContrast = QueryHighContrast();
    state.reduceMotion = QueryReduceMotion();
    state.accentHex = QuerySystemAccentHex();
    return state;
}

}  // namespace st::platform::windows
