#pragma once

#include "domain/error.hpp"
#include "domain/settings.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace st::domain {

enum class ModelState {
    Unloaded,
    Pending,
    Loading,
    Ready,
    Busy,
    Draining,
    Stopping,
    Failed,
};

constexpr std::string_view to_string(ModelState state) noexcept {
    switch (state) {
        case ModelState::Unloaded: return "Unloaded";
        case ModelState::Pending: return "Pending";
        case ModelState::Loading: return "Loading";
        case ModelState::Ready: return "Ready";
        case ModelState::Busy: return "Busy";
        case ModelState::Draining: return "Draining";
        case ModelState::Stopping: return "Stopping";
        case ModelState::Failed: return "Failed";
    }
    return "Unknown";
}

struct ModelFileInfo {
    std::string fileName;
    uint64_t sizeBytes{0};
    bool readable{false};
    bool headerValid{false};
    bool isVerifiedBaseline{false};
    std::string modelId;
    std::string compatibilityLabel;
    std::string verificationLevel{"invalid"};  // header_valid | manifest_verified | runtime_loaded | invalid
};

struct ModelSnapshot {
    LocationMode locationMode{LocationMode::ApplicationDirectory};
    std::string resolvedDirectory;
    std::string fileName;
    bool verified{false};
    std::string modelId;
    uint64_t configGeneration{0};
};

struct ModelCatalogScanResult {
    std::string resolvedDirectory;
    std::vector<ModelFileInfo> models;
};

class IModelCatalog {
public:
    virtual ~IModelCatalog() = default;

    [[nodiscard]] virtual Outcome<ModelCatalogScanResult> scan(
        LocationMode mode,
        std::string_view customDirectory) const = 0;

    [[nodiscard]] virtual Outcome<ModelSnapshot> resolve_selected(
        const ModelSettings& settings,
        uint64_t configGeneration) const = 0;

    [[nodiscard]] virtual Outcome<ModelFileInfo> validate_file(
        std::string_view directory,
        std::string_view leafFileName) const = 0;
};

}  // namespace st::domain
