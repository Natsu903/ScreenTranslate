#include "StartupRegistration.hpp"
#include "PathUtils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <cwctype>

namespace st::platform::windows {

namespace {

std::filesystem::path GetStartupShortcutPath() {
    wil::unique_cotaskmem_string startupDir;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_Startup, KF_FLAG_CREATE, nullptr, &startupDir)) ||
        !startupDir) {
        return {};
    }
    return std::filesystem::path(startupDir.get()) / StartupRegistration::kShortcutFileName;
}

bool PathsEqualCaseInsensitive(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    auto na = std::filesystem::weakly_canonical(a, ec);
    auto nb = std::filesystem::weakly_canonical(b, ec);
    const std::wstring sa = na.empty() ? a.wstring() : na.wstring();
    const std::wstring sb = nb.empty() ? b.wstring() : nb.wstring();
    if (sa.size() != sb.size()) {
        return false;
    }
    return std::equal(sa.begin(), sa.end(), sb.begin(), [](wchar_t c1, wchar_t c2) {
        return std::towlower(c1) == std::towlower(c2);
    });
}

bool ReadShortcutTarget(const std::filesystem::path& lnkPath, std::filesystem::path& outTarget,
                        std::wstring& outArgs) {
    wil::com_ptr<IShellLinkW> shellLink;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&shellLink)))) {
        return false;
    }

    wil::com_ptr<IPersistFile> persistFile;
    if (FAILED(shellLink->QueryInterface(IID_PPV_ARGS(&persistFile)))) {
        return false;
    }

    if (FAILED(persistFile->Load(lnkPath.c_str(), STGM_READ))) {
        return false;
    }

    wchar_t targetBuf[MAX_PATH * 4]{};
    WIN32_FIND_DATAW findData{};
    if (FAILED(shellLink->GetPath(targetBuf, static_cast<int>(std::size(targetBuf)), &findData,
                                  SLGP_RAWPATH))) {
        return false;
    }

    wchar_t argsBuf[512]{};
    if (SUCCEEDED(shellLink->GetArguments(argsBuf, static_cast<int>(std::size(argsBuf))))) {
        outArgs = argsBuf;
    }

    outTarget = targetBuf;
    return !outTarget.empty();
}

}  // namespace

StartupStatus StartupRegistration::QueryStatus() const {
    StartupStatus status;
    status.shortcutPath = GetStartupShortcutPath();
    if (status.shortcutPath.empty()) {
        status.errorCode = "startup_folder_unavailable";
        status.errorMessage = "Unable to resolve user Startup folder.";
        return status;
    }

    std::error_code ec;
    if (!std::filesystem::exists(status.shortcutPath, ec)) {
        status.registered = false;
        status.stalePath = false;
        return status;
    }

    std::filesystem::path target;
    std::wstring args;
    if (!ReadShortcutTarget(status.shortcutPath, target, args)) {
        status.registered = true;
        status.stalePath = true;
        status.errorCode = "startup_shortcut_unreadable";
        status.errorMessage = "Startup shortcut exists but could not be read.";
        return status;
    }

    status.registered = true;
    status.targetPath = target;
    const auto currentExe = GetExecutablePath();
    const bool pathMatches = !currentExe.empty() && PathsEqualCaseInsensitive(target, currentExe);
    const bool argsMatch = args == kStartupArguments;
    status.stalePath = !(pathMatches && argsMatch) || !std::filesystem::exists(target, ec);
    return status;
}

StartupStatus StartupRegistration::SetEnabled(bool enabled) const {
    StartupStatus status;
    status.shortcutPath = GetStartupShortcutPath();
    if (status.shortcutPath.empty()) {
        status.errorCode = "startup_registration_failed";
        status.errorMessage = "Unable to resolve user Startup folder.";
        return status;
    }

    std::error_code ec;
    if (!enabled) {
        if (std::filesystem::exists(status.shortcutPath, ec)) {
            std::filesystem::path target;
            std::wstring args;
            // Only delete shortcuts that belong to ScreenTranslate.
            if (ReadShortcutTarget(status.shortcutPath, target, args)) {
                const auto leaf = target.filename().wstring();
                std::wstring lowerLeaf = leaf;
                std::transform(lowerLeaf.begin(), lowerLeaf.end(), lowerLeaf.begin(), ::towlower);
                if (lowerLeaf != L"screentranslate.exe") {
                    status.errorCode = "startup_registration_failed";
                    status.errorMessage = "Existing startup shortcut does not belong to ScreenTranslate.";
                    return status;
                }
            }
            if (!std::filesystem::remove(status.shortcutPath, ec) && ec) {
                status.errorCode = "startup_registration_failed";
                status.errorMessage = "Failed to remove startup shortcut.";
                return status;
            }
        }
        return QueryStatus();
    }

    const auto exePath = GetExecutablePath();
    const auto exeDir = GetExecutableDirectory();
    if (exePath.empty() || exeDir.empty()) {
        status.errorCode = "startup_registration_failed";
        status.errorMessage = "Unable to resolve ScreenTranslate executable path.";
        return status;
    }

    wil::com_ptr<IShellLinkW> shellLink;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&shellLink)))) {
        status.errorCode = "startup_registration_failed";
        status.errorMessage = "Failed to create IShellLinkW.";
        return status;
    }

    shellLink->SetPath(exePath.c_str());
    shellLink->SetArguments(kStartupArguments);
    shellLink->SetWorkingDirectory(exeDir.c_str());
    shellLink->SetDescription(L"ScreenTranslate Background Service");

    wil::com_ptr<IPersistFile> persistFile;
    if (FAILED(shellLink->QueryInterface(IID_PPV_ARGS(&persistFile)))) {
        status.errorCode = "startup_registration_failed";
        status.errorMessage = "Failed to query IPersistFile.";
        return status;
    }

    if (FAILED(persistFile->Save(status.shortcutPath.c_str(), TRUE))) {
        status.errorCode = "startup_registration_failed";
        status.errorMessage = "Failed to save startup shortcut.";
        return status;
    }

    // Read-back verification (§9.10).
    auto verified = QueryStatus();
    if (!verified.registered || verified.stalePath) {
        verified.errorCode = "startup_registration_failed";
        verified.errorMessage = "Startup shortcut verification failed after write.";
    }
    return verified;
}

}  // namespace st::platform::windows
