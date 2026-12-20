#pragma once

#include "domain/contracts.hpp"

#include <filesystem>

namespace st::adapters::settings {

class JsonSettingsStore final : public st::domain::ISettingsStore {
public:
    explicit JsonSettingsStore(std::filesystem::path filePath);

    // Resolves default %LOCALAPPDATA%\ScreenTranslate\settings.json path.
    static std::filesystem::path default_settings_path();

    [[nodiscard]] st::domain::Outcome<st::domain::SettingsLoadResult> load() override;
    [[nodiscard]] st::domain::Outcome<void> save(const st::domain::Settings& settings) override;
    [[nodiscard]] st::domain::Outcome<void> save(const st::domain::Settings& settings,
                                                 bool allowOverwriteFuture);

    [[nodiscard]] bool is_future_schema_protected() const noexcept { return protectNewerSchema_; }
    [[nodiscard]] const std::filesystem::path& file_path() const noexcept { return filePath_; }

private:
    std::filesystem::path filePath_;
    bool protectNewerSchema_{false};
};

}  // namespace st::adapters::settings
