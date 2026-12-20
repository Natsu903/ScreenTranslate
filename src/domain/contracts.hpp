#pragma once

#include "domain/error.hpp"
#include "domain/settings.hpp"

#include <string>
#include <string_view>

namespace st::domain {

struct SettingsLoadResult {
    Settings settings;
    bool migrated{false};
    int originalSchemaVersion{Settings::kCurrentSchemaVersion};
    bool fellBackToDefaults{false};
    std::string fallbackReason;  // "" | "unreadable" | "corrupt_json" | "unsupported_future_version"
    std::string backupPath;
};

class ISettingsStore {
public:
    virtual ~ISettingsStore() = default;

    [[nodiscard]] virtual Outcome<SettingsLoadResult> load() = 0;
    [[nodiscard]] virtual Outcome<void> save(const Settings& settings) = 0;
};

struct StartupRegistrationState {
    bool enabled{false};
    bool stalePath{false};
    std::string targetPath;
};

class IStartupRegistration {
public:
    virtual ~IStartupRegistration() = default;

    [[nodiscard]] virtual Outcome<StartupRegistrationState> query(std::string_view expectedExePath) const = 0;
    [[nodiscard]] virtual Outcome<StartupRegistrationState> set_enabled(
        bool enabled,
        std::string_view exePath,
        std::string_view arguments) = 0;
};

}  // namespace st::domain
