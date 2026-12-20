#include "domain/settings.hpp"

#include <algorithm>

namespace st::domain {

bool is_safe_leaf_filename(std::string_view leafName) noexcept {
    if (leafName.empty() || leafName == "." || leafName == "..") {
        return false;
    }
    for (char ch : leafName) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '\0') {
            return false;
        }
    }
    return true;
}

void sanitize_settings(Settings& s) {
    s.schemaVersion = Settings::kCurrentSchemaVersion;
    s.model.loadDelayMilliseconds = std::clamp(
        s.model.loadDelayMilliseconds, TimingPolicy::kMinLoadDelayMs, TimingPolicy::kMaxLoadDelayMs);
    s.model.idleUnloadSeconds = std::clamp(
        s.model.idleUnloadSeconds, TimingPolicy::kMinIdleUnloadSeconds, TimingPolicy::kMaxIdleUnloadSeconds);
    s.model.startupTimeoutSeconds = std::clamp(
        s.model.startupTimeoutSeconds, TimingPolicy::kMinStartupTimeoutSeconds, TimingPolicy::kMaxStartupTimeoutSeconds);

    s.screenshot.ocrIdleSeconds = std::clamp(
        s.screenshot.ocrIdleSeconds, TimingPolicy::kMinOcrIdleSeconds, TimingPolicy::kMaxOcrIdleSeconds);

    s.selection.selectionDebounceMilliseconds = std::clamp(
        s.selection.selectionDebounceMilliseconds,
        TimingPolicy::kMinSelectionDebounceMs,
        TimingPolicy::kMaxSelectionDebounceMs);
    s.selection.hoverDelayMilliseconds = std::clamp(
        s.selection.hoverDelayMilliseconds,
        TimingPolicy::kMinHoverDelayMs,
        TimingPolicy::kMaxHoverDelayMs);

    if (s.selection.targetLanguage.empty()) {
        s.selection.targetLanguage = "简体中文";
    }
    if (!s.model.fileName.empty() && !is_safe_leaf_filename(s.model.fileName)) {
        s.model.fileName.clear();
    }
    if (s.localApi.bindAddress.empty()) {
        s.localApi.bindAddress = "127.0.0.1";
    }
    if (s.localApi.port == 0) {
        s.localApi.port = 17863;
    }
    s.localApi.maxQueuedApiRequests = std::clamp(s.localApi.maxQueuedApiRequests, 1, 12);
    s.localApi.requestsPerSecond = std::clamp(s.localApi.requestsPerSecond, 1, 60);
    s.localApi.burstRequests = std::clamp(s.localApi.burstRequests, 1, 120);
}

std::string_view to_string(CloseAction v) noexcept {
    return v == CloseAction::Exit ? "exit" : "tray";
}

std::string_view to_string(ThemeMode v) noexcept {
    switch (v) {
        case ThemeMode::Light: return "light";
        case ThemeMode::Dark: return "dark";
        case ThemeMode::System: return "system";
    }
    return "system";
}

std::string_view to_string(AccentMode v) noexcept {
    return v == AccentMode::System ? "system" : "brand";
}

std::string_view to_string(MaterialMode v) noexcept {
    return v == MaterialMode::Solid ? "solid" : "auto";
}

std::string_view to_string(LocationMode v) noexcept {
    return v == LocationMode::CustomDirectory ? "customDirectory" : "applicationDirectory";
}

std::string_view to_string(DeviceMode v) noexcept {
    switch (v) {
        case DeviceMode::Gpu: return "gpu";
        case DeviceMode::Cpu: return "cpu";
        case DeviceMode::Automatic: return "automatic";
    }
    return "automatic";
}

}  // namespace st::domain
