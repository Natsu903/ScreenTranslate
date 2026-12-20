#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace st::domain {

enum class CloseAction { Tray, Exit };
enum class ThemeMode { System, Light, Dark };
enum class AccentMode { Brand, System };
enum class MaterialMode { Auto, Solid };
enum class LocationMode { ApplicationDirectory, CustomDirectory };
enum class DeviceMode { Automatic, Gpu, Cpu };

struct WindowSettings {
    CloseAction closeAction{CloseAction::Tray};
    bool reduceMotion{false};
    ThemeMode theme{ThemeMode::System};
    AccentMode accent{AccentMode::Brand};
    MaterialMode material{MaterialMode::Auto};
};

struct StartupSettings {
    bool enabled{false};
};

struct ModelSettings {
    LocationMode locationMode{LocationMode::ApplicationDirectory};
    std::string customDirectory;
    std::string fileName{"Hy-MT3-1.8B-Q8_0.gguf"};
    int loadDelayMilliseconds{0};
    int idleUnloadSeconds{120};
    int startupTimeoutSeconds{30};
    DeviceMode deviceMode{DeviceMode::Automatic};
};

struct ScreenshotSettings {
    std::vector<std::string> hotkeyModifiers{"control", "alt"};
    std::string hotkeyVirtualKey{"T"};
    int ocrIdleSeconds{15};
    bool preloadDuringRecognition{true};
};

struct SelectionSettings {
    bool dragToTranslate{false};
    bool hoverToTranslate{false};
    int selectionDebounceMilliseconds{120};
    int hoverDelayMilliseconds{550};
    std::string targetLanguage{"简体中文"};
    std::vector<std::string> excludedApplications;
};

struct LocalApiSettings {
    bool enabled{true};
    std::string bindAddress{"127.0.0.1"};
    uint16_t port{17863};
    int maxQueuedApiRequests{12};
    int requestsPerSecond{5};
    int burstRequests{8};
    std::vector<std::string> allowedOrigins{
        "chrome-extension://amkbmndfnliijdhojkpoglbnaaahippg",
        "chrome-extension://bpoadfkcbjbfhfodiogcnhhhpibjhbnh",
    };
};

struct TimingPolicy {
    static constexpr int kMinLoadDelayMs = 0;
    static constexpr int kMaxLoadDelayMs = 3000;
    static constexpr int kMinIdleUnloadSeconds = 10;
    static constexpr int kMaxIdleUnloadSeconds = 3600;
    static constexpr int kMinStartupTimeoutSeconds = 5;
    static constexpr int kMaxStartupTimeoutSeconds = 120;
    static constexpr int kMinOcrIdleSeconds = 0;
    static constexpr int kMaxOcrIdleSeconds = 300;
    static constexpr int kMinSelectionDebounceMs = 50;
    static constexpr int kMaxSelectionDebounceMs = 600;
    static constexpr int kMinHoverDelayMs = 200;
    static constexpr int kMaxHoverDelayMs = 2000;
};

struct Settings {
    static constexpr int kCurrentSchemaVersion = 3;

    int schemaVersion{kCurrentSchemaVersion};
    WindowSettings window;
    StartupSettings startup;
    ModelSettings model;
    ScreenshotSettings screenshot;
    SelectionSettings selection;
    LocalApiSettings localApi;
};

// Clamps timing and numeric settings to §5.1 ranges and ensures leaf-only model fileName.
void sanitize_settings(Settings& settings);

// Returns true if leafName is a safe single filename without directory separators or "..".
[[nodiscard]] bool is_safe_leaf_filename(std::string_view leafName) noexcept;

[[nodiscard]] std::string_view to_string(CloseAction v) noexcept;
[[nodiscard]] std::string_view to_string(ThemeMode v) noexcept;
[[nodiscard]] std::string_view to_string(AccentMode v) noexcept;
[[nodiscard]] std::string_view to_string(MaterialMode v) noexcept;
[[nodiscard]] std::string_view to_string(LocationMode v) noexcept;
[[nodiscard]] std::string_view to_string(DeviceMode v) noexcept;

}  // namespace st::domain
