#include "ModelCatalog.hpp"
#include "PathUtils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cwctype>
#include <fstream>

namespace st::platform::windows {

namespace {

std::wstring ToLowerWide(std::wstring_view input) {
    std::wstring out(input);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

bool EndsWithInsensitive(std::wstring_view str, std::wstring_view suffix) {
    if (str.size() < suffix.size()) {
        return false;
    }
    return ToLowerWide(str.substr(str.size() - suffix.size())) == ToLowerWide(suffix);
}

bool IsIgnoredTempFile(std::wstring_view fileName) {
    return EndsWithInsensitive(fileName, L".part") ||
           EndsWithInsensitive(fileName, L".tmp") ||
           EndsWithInsensitive(fileName, L".crdownload") ||
           EndsWithInsensitive(fileName, L".download");
}

bool IsPathInsideDirectory(const std::filesystem::path& filePath,
                           const std::filesystem::path& directory) {
    std::error_code ec;
    const auto canonDir = std::filesystem::weakly_canonical(directory, ec);
    if (ec || canonDir.empty()) {
        return false;
    }
    const auto canonFile = std::filesystem::weakly_canonical(filePath, ec);
    if (ec || canonFile.empty()) {
        return false;
    }
    const auto canonParent = canonFile.parent_path();
    const std::wstring sDir = ToLowerWide(canonDir.wstring());
    const std::wstring sParent = ToLowerWide(canonParent.wstring());
    return sDir == sParent;
}

std::string DeriveModelId(const std::wstring& leafName, bool& outVerified, bool& outRecommended) {
    const std::wstring lower = ToLowerWide(leafName);
    if (lower == L"hy-mt3-1.8b-q8_0.gguf") {
        outVerified = true;
        outRecommended = true;
        return "Hy-MT3-1.8B-Q8_0";
    }
    if (lower.find(L"hy-mt3-1.8b") != std::wstring::npos) {
        outVerified = true;
        outRecommended = true;
        return WideToUtf8(std::filesystem::path(leafName).stem().wstring());
    }
    if (lower.find(L"hy-mt3-7b") != std::wstring::npos ||
        lower.find(L"hunyuan-mt") != std::wstring::npos) {
        outVerified = true;
        outRecommended = false;
        return WideToUtf8(std::filesystem::path(leafName).stem().wstring());
    }
    outVerified = false;
    outRecommended = false;
    return WideToUtf8(std::filesystem::path(leafName).stem().wstring());
}

}  // namespace

std::filesystem::path ModelCatalog::ResolveDirectory(ModelLocationMode mode,
                                                     const std::wstring& customDirectory,
                                                     bool createDefaultIfMissing) {
    if (mode == ModelLocationMode::CustomDirectory) {
        if (customDirectory.empty()) {
            return {};
        }
        return std::filesystem::path(customDirectory);
    }

    const auto defaultDir = GetExecutableDirectory() / L"models";
    if (createDefaultIfMissing && !defaultDir.empty()) {
        std::error_code ec;
        if (!std::filesystem::exists(defaultDir, ec)) {
            std::filesystem::create_directories(defaultDir, ec);
        }
    }
    return defaultDir;
}

bool ModelCatalog::IsValidLeafFileName(std::wstring_view fileName) {
    if (fileName.empty() || fileName == L"." || fileName == L"..") {
        return false;
    }
    for (wchar_t ch : fileName) {
        if (ch == L'\\' || ch == L'/' || ch == L':' || ch < 32) {
            return false;
        }
    }
    return true;
}

bool ModelCatalog::ValidateGgufHeader(const std::filesystem::path& filePath,
                                      std::uint64_t& outSizeBytes) {
    outSizeBytes = 0;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(filePath, ec)) {
        return false;
    }
    const auto sz = std::filesystem::file_size(filePath, ec);
    if (ec || sz < 24) {
        return false;
    }
    outSizeBytes = sz;

    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }

    std::array<std::uint8_t, 24> header{};
    ifs.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (ifs.gcount() != 24) {
        return false;
    }

    // GGUF magic: 'G' 'G' 'U' 'F'
    if (header[0] != 'G' || header[1] != 'G' || header[2] != 'U' || header[3] != 'F') {
        return false;
    }

    std::uint32_t version = 0;
    std::memcpy(&version, header.data() + 4, sizeof(version));
    if (version < 1 || version > 3) {
        return false;
    }

    return true;
}

ModelCandidate ModelCatalog::ValidateCandidate(const std::filesystem::path& directory,
                                               const std::wstring& leafFileName) const {
    ModelCandidate candidate;
    candidate.fileName = leafFileName;

    bool verifiedModel = false;
    bool recommended = false;
    candidate.modelId = DeriveModelId(leafFileName, verifiedModel, recommended);
    candidate.isRecommended = recommended;

    if (!IsValidLeafFileName(leafFileName) || !EndsWithInsensitive(leafFileName, L".gguf")) {
        return candidate;
    }

    const auto fullPath = directory / leafFileName;
    if (!IsPathInsideDirectory(fullPath, directory)) {
        return candidate;
    }

    std::error_code ec;
    if (!std::filesystem::exists(fullPath, ec) || !std::filesystem::is_regular_file(fullPath, ec)) {
        return candidate;
    }

    std::uint64_t sizeBytes = 0;
    const bool validHeader = ValidateGgufHeader(fullPath, sizeBytes);
    candidate.sizeBytes = sizeBytes;
    candidate.readable = (sizeBytes > 0);
    candidate.ggufHeaderValid = validHeader;
    candidate.compatibilityVerified = validHeader && verifiedModel;
    if (candidate.compatibilityVerified) {
        candidate.verificationLevel = "manifest_verified";
    } else if (validHeader && candidate.readable) {
        candidate.verificationLevel = "header_valid";
    } else {
        candidate.verificationLevel = "invalid";
    }
    return candidate;
}

ModelCatalogScanResult ModelCatalog::Scan(ModelLocationMode mode,
                                          const std::wstring& customDirectory,
                                          const std::wstring& preferredFileName) const {
    ModelCatalogScanResult result;
    result.locationMode = mode;
    result.resolvedDirectory =
        ResolveDirectory(mode, customDirectory, mode == ModelLocationMode::ApplicationDirectory);

    if (result.resolvedDirectory.empty()) {
        result.errorCode = "model_not_found";
        result.errorMessage = "Model directory path is empty.";
        return result;
    }

    std::error_code ec;
    result.directoryExists = std::filesystem::exists(result.resolvedDirectory, ec) &&
                             std::filesystem::is_directory(result.resolvedDirectory, ec);
    if (!result.directoryExists) {
        result.errorCode = "model_not_found";
        result.errorMessage = "Model directory does not exist.";
        return result;
    }

    std::filesystem::directory_iterator it(
        result.resolvedDirectory, std::filesystem::directory_options::skip_permission_denied, ec);
    if (ec) {
        result.directoryReadable = false;
        result.errorCode = "model_not_found";
        result.errorMessage = "Model directory is not readable.";
        return result;
    }
    result.directoryReadable = true;

    for (const auto& entry : it) {
        std::error_code entryEc;
        if (!entry.is_regular_file(entryEc)) {
            continue;
        }
        const std::wstring leaf = entry.path().filename().wstring();
        if (IsIgnoredTempFile(leaf) || !EndsWithInsensitive(leaf, L".gguf")) {
            continue;
        }
        auto candidate = ValidateCandidate(result.resolvedDirectory, leaf);
        if (candidate.sizeBytes == 0) {
            continue;
        }
        result.candidates.push_back(std::move(candidate));
    }

    // Sort: recommended 1.8B first, then alphabetically.
    std::sort(result.candidates.begin(), result.candidates.end(),
              [](const ModelCandidate& a, const ModelCandidate& b) {
                  if (a.isRecommended != b.isRecommended) {
                      return a.isRecommended;
                  }
                  return ToLowerWide(a.fileName) < ToLowerWide(b.fileName);
              });

    // Selection priority (§3.2):
    // 1. Saved preferredFileName if valid leaf name
    // 2. Standard 1.8B if present
    // 3. Otherwise wait for manual user selection (no silent switch if preferred was missing)
    if (!preferredFileName.empty() && IsValidLeafFileName(preferredFileName)) {
        const std::wstring lowerPref = ToLowerWide(preferredFileName);
        for (const auto& c : result.candidates) {
            if (ToLowerWide(c.fileName) == lowerPref) {
                result.selectedCandidate = c;
                if (!c.ggufHeaderValid) {
                    result.errorCode = "model_invalid";
                    result.errorMessage = "Selected GGUF file failed header validation.";
                }
                return result;
            }
        }
        // Preferred file was configured but is missing in this directory (§3.2: do not silently switch).
        result.errorCode = "model_not_found";
        result.errorMessage = "Configured model file was not found in the selected directory.";
        return result;
    }

    if (result.candidates.empty()) {
        result.errorCode = "model_not_found";
        result.errorMessage = "No .gguf models found in directory.";
        return result;
    }

    for (const auto& c : result.candidates) {
        if (c.isRecommended && c.ggufHeaderValid) {
            result.selectedCandidate = c;
            return result;
        }
    }

    return result;
}

std::optional<std::filesystem::path> ModelCatalog::PickFolderDialog(
    void* ownerHwnd, const std::filesystem::path& initialDir) {
    wil::com_ptr<IFileOpenDialog> dialog;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dialog)))) {
        return std::nullopt;
    }

    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }

    dialog->SetTitle(L"选择模型文件夹");

    if (!initialDir.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(initialDir, ec)) {
            wil::com_ptr<IShellItem> folderItem;
            if (SUCCEEDED(::SHCreateItemFromParsingName(initialDir.c_str(), nullptr,
                                                       IID_PPV_ARGS(&folderItem)))) {
                dialog->SetFolder(folderItem.get());
            }
        }
    }

    const HRESULT hr = dialog->Show(static_cast<HWND>(ownerHwnd));
    if (FAILED(hr)) {
        return std::nullopt;
    }

    wil::com_ptr<IShellItem> resultItem;
    if (FAILED(dialog->GetResult(&resultItem)) || !resultItem) {
        return std::nullopt;
    }

    wil::unique_cotaskmem_string pathStr;
    if (FAILED(resultItem->GetDisplayName(SIGDN_FILESYSPATH, &pathStr)) || !pathStr) {
        return std::nullopt;
    }

    return std::filesystem::path(pathStr.get());
}

bool ModelCatalog::OpenDirectoryInExplorer(const std::filesystem::path& directory) {
    if (directory.empty()) {
        return false;
    }
    const HINSTANCE res = ::ShellExecuteW(nullptr, L"open", directory.c_str(), nullptr, nullptr,
                                          SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

}  // namespace st::platform::windows
