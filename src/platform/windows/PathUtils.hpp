#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace st::platform::windows {

/// Returns the full path to the current executable using a dynamically resized
/// GetModuleFileNameW buffer (handles long paths safely).
std::filesystem::path GetExecutablePath();

/// Returns the directory containing the current executable.
std::filesystem::path GetExecutableDirectory();

/// Returns %LOCALAPPDATA%\ScreenTranslate (or fallback if SHGetKnownFolderPath fails).
std::filesystem::path GetAppLocalDataDirectory();

/// Converts UTF-8 string to UTF-16 wstring.
std::wstring Utf8ToWide(std::string_view utf8);

/// Converts UTF-16 wstring to UTF-8 string.
std::string WideToUtf8(std::wstring_view wide);

}  // namespace st::platform::windows
