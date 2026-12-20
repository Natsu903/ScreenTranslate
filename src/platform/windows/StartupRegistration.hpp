#pragma once

#include <filesystem>
#include <string>

namespace st::platform::windows {

struct StartupStatus {
    bool registered = false;
    bool stalePath = false;
    std::filesystem::path shortcutPath;
    std::filesystem::path targetPath;
    std::string errorCode;
    std::string errorMessage;
};

/// Manages per-user login autostart via FOLDERID_Startup\ScreenTranslate.lnk
/// using IShellLinkW / IPersistFile with read-back and stale-path detection (§9.10).
class StartupRegistration {
public:
    static constexpr const wchar_t* kShortcutFileName = L"ScreenTranslate.lnk";
    static constexpr const wchar_t* kStartupArguments = L"--background --autostart";

    StartupStatus QueryStatus() const;
    StartupStatus SetEnabled(bool enabled) const;
};

}  // namespace st::platform::windows
