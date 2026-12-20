#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace st::platform::windows {

enum class ModelLocationMode {
    ApplicationDirectory,
    CustomDirectory,
};

struct ModelCandidate {
    std::wstring fileName;       // Leaf name only (e.g., L"Hy-MT3-1.8B-Q8_0.gguf")
    std::string modelId;         // Stable model ID (e.g., "hy-mt3-1.8b-q8_0")
    std::uint64_t sizeBytes = 0;
    bool readable = false;
    bool ggufHeaderValid = false;
    bool compatibilityVerified = false;
    bool isRecommended = false;
    std::string verificationLevel{"invalid"};  // "header_valid" | "manifest_verified" | "runtime_loaded" | "invalid"
};

struct ModelCatalogScanResult {
    ModelLocationMode locationMode = ModelLocationMode::ApplicationDirectory;
    std::filesystem::path resolvedDirectory;
    bool directoryExists = false;
    bool directoryReadable = false;
    std::vector<ModelCandidate> candidates;
    std::optional<ModelCandidate> selectedCandidate;
    std::string errorCode;     // e.g., "model_not_found", "model_invalid"
    std::string errorMessage;
};

/// Enumerates and validates .gguf model files without ever starting the inference engine.
class ModelCatalog {
public:
    static constexpr const wchar_t* kDefaultRecommendedModel = L"Hy-MT3-1.8B-Q8_0.gguf";

    /// Resolves the effective directory for the given mode.
    /// In ApplicationDirectory mode, creates <exe dir>\models if missing and writable.
    /// In CustomDirectory mode, never creates or modifies the directory.
    static std::filesystem::path ResolveDirectory(ModelLocationMode mode,
                                                  const std::wstring& customDirectory,
                                                  bool createDefaultIfMissing = false);

    /// Returns true if fileName is a safe leaf filename (no path separators, "..", or drive letters).
    static bool IsValidLeafFileName(std::wstring_view fileName);

    /// Validates a single GGUF file's header (magic "GGUF", version 1..3, >= 24 bytes).
    static bool ValidateGgufHeader(const std::filesystem::path& filePath, std::uint64_t& outSizeBytes);

    /// Scans the resolved directory for .gguf files and evaluates the selected leaf filename.
    ModelCatalogScanResult Scan(ModelLocationMode mode,
                                const std::wstring& customDirectory,
                                const std::wstring& preferredFileName) const;

    /// Validates a specific candidate file inside the resolved directory.
    ModelCandidate ValidateCandidate(const std::filesystem::path& directory,
                                     const std::wstring& leafFileName) const;

    /// Opens the Windows IFileOpenDialog folder picker (FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST).
    /// Returns std::nullopt if the user cancelled.
    static std::optional<std::filesystem::path> PickFolderDialog(
        void* ownerHwnd, const std::filesystem::path& initialDir = {});

    /// Opens the specified directory in Windows Explorer.
    static bool OpenDirectoryInExplorer(const std::filesystem::path& directory);
};

}  // namespace st::platform::windows
