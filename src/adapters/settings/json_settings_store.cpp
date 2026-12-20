#include "adapters/settings/json_settings_store.hpp"

#include <boost/json.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

#include <fstream>
#include <sstream>
#include <string>

namespace st::adapters::settings {

namespace {

using namespace st::domain;
namespace json = boost::json;

CloseAction parse_close_action(std::string_view v) {
    return v == "exit" ? CloseAction::Exit : CloseAction::Tray;
}

ThemeMode parse_theme(std::string_view v) {
    if (v == "light") return ThemeMode::Light;
    if (v == "dark") return ThemeMode::Dark;
    return ThemeMode::System;
}

AccentMode parse_accent(std::string_view v) {
    return v == "system" ? AccentMode::System : AccentMode::Brand;
}

MaterialMode parse_material(std::string_view v) {
    return v == "solid" ? MaterialMode::Solid : MaterialMode::Auto;
}

LocationMode parse_location_mode(std::string_view v) {
    return v == "customDirectory" ? LocationMode::CustomDirectory : LocationMode::ApplicationDirectory;
}

DeviceMode parse_device_mode(std::string_view v) {
    if (v == "gpu") return DeviceMode::Gpu;
    if (v == "cpu") return DeviceMode::Cpu;
    return DeviceMode::Automatic;
}

void migrate_v1_to_v2(json::object& root) {
    if (auto* winVal = root.if_contains("window"); winVal && winVal->is_object()) {
        auto& win = winVal->as_object();
        if (!win.contains("closeAction")) {
            bool closeToTray = true;
            if (auto* legacy = win.if_contains("closeToTray"); legacy && legacy->is_bool()) {
                closeToTray = legacy->as_bool();
            }
            win["closeAction"] = closeToTray ? "tray" : "exit";
        }
        win.erase("closeToTray");
    }
    root["schemaVersion"] = 2;
}

void migrate_v2_to_v3(json::object& root) {
    if (auto* winVal = root.if_contains("window"); winVal && winVal->is_object()) {
        auto& win = winVal->as_object();
        if (!win.contains("accent")) {
            win["accent"] = "brand";
        }
        if (!win.contains("material")) {
            win["material"] = "auto";
        }
    }
    root["schemaVersion"] = 3;
}

std::string read_str(const json::object& obj, std::string_view key, std::string_view fallback) {
    if (const auto* v = obj.if_contains(key); v && v->is_string()) {
        return std::string(v->as_string().c_str(), v->as_string().size());
    }
    return std::string(fallback);
}

bool read_bool(const json::object& obj, std::string_view key, bool fallback) {
    if (const auto* v = obj.if_contains(key); v && v->is_bool()) {
        return v->as_bool();
    }
    return fallback;
}

int read_int(const json::object& obj, std::string_view key, int fallback) {
    if (const auto* v = obj.if_contains(key)) {
        if (v->is_int64()) return static_cast<int>(v->as_int64());
        if (v->is_uint64()) return static_cast<int>(v->as_uint64());
    }
    return fallback;
}

std::vector<std::string> read_str_array(const json::object& obj, std::string_view key, std::vector<std::string> fallback) {
    if (const auto* v = obj.if_contains(key); v && v->is_array()) {
        std::vector<std::string> out;
        for (const auto& item : v->as_array()) {
            if (item.is_string()) {
                out.emplace_back(item.as_string().c_str(), item.as_string().size());
            }
        }
        return out;
    }
    return fallback;
}

Settings decode_settings(const json::object& root) {
    Settings s;
    if (const auto* winVal = root.if_contains("window"); winVal && winVal->is_object()) {
        const auto& w = winVal->as_object();
        s.window.closeAction = parse_close_action(read_str(w, "closeAction", "tray"));
        s.window.reduceMotion = read_bool(w, "reduceMotion", false);
        s.window.theme = parse_theme(read_str(w, "theme", "system"));
        s.window.accent = parse_accent(read_str(w, "accent", "brand"));
        s.window.material = parse_material(read_str(w, "material", "auto"));
    }
    if (const auto* stVal = root.if_contains("startup"); stVal && stVal->is_object()) {
        s.startup.enabled = read_bool(stVal->as_object(), "enabled", false);
    }
    if (const auto* mVal = root.if_contains("model"); mVal && mVal->is_object()) {
        const auto& m = mVal->as_object();
        s.model.locationMode = parse_location_mode(read_str(m, "locationMode", "applicationDirectory"));
        s.model.customDirectory = read_str(m, "customDirectory", "");
        s.model.fileName = read_str(m, "fileName", "Hy-MT3-1.8B-Q8_0.gguf");
        s.model.loadDelayMilliseconds = read_int(m, "loadDelayMilliseconds", 0);
        s.model.idleUnloadSeconds = read_int(m, "idleUnloadSeconds", 120);
        s.model.startupTimeoutSeconds = read_int(m, "startupTimeoutSeconds", 30);
        s.model.deviceMode = parse_device_mode(read_str(m, "deviceMode", "automatic"));
    }
    if (const auto* scVal = root.if_contains("screenshot"); scVal && scVal->is_object()) {
        const auto& sc = scVal->as_object();
        s.screenshot.hotkeyModifiers = read_str_array(sc, "hotkeyModifiers", {"control", "alt"});
        s.screenshot.hotkeyVirtualKey = read_str(sc, "hotkeyVirtualKey", "T");
        s.screenshot.ocrIdleSeconds = read_int(sc, "ocrIdleSeconds", 15);
        s.screenshot.preloadDuringRecognition = read_bool(sc, "preloadDuringRecognition", true);
    }
    if (const auto* selVal = root.if_contains("selection"); selVal && selVal->is_object()) {
        const auto& sel = selVal->as_object();
        s.selection.dragToTranslate = read_bool(sel, "dragToTranslate", false);
        s.selection.hoverToTranslate = read_bool(sel, "hoverToTranslate", false);
        s.selection.selectionDebounceMilliseconds = read_int(sel, "selectionDebounceMilliseconds", 120);
        s.selection.hoverDelayMilliseconds = read_int(sel, "hoverDelayMilliseconds", 550);
        s.selection.targetLanguage = read_str(sel, "targetLanguage", "简体中文");
        s.selection.excludedApplications = read_str_array(sel, "excludedApplications", {});
    }
    if (const auto* apiVal = root.if_contains("localApi"); apiVal && apiVal->is_object()) {
        const auto& api = apiVal->as_object();
        s.localApi.enabled = read_bool(api, "enabled", true);
        s.localApi.bindAddress = read_str(api, "bindAddress", "127.0.0.1");
        s.localApi.port = static_cast<uint16_t>(read_int(api, "port", 17863));
        s.localApi.maxQueuedApiRequests = read_int(api, "maxQueuedApiRequests", 12);
        s.localApi.requestsPerSecond = read_int(api, "requestsPerSecond", 5);
        s.localApi.burstRequests = read_int(api, "burstRequests", 8);
        s.localApi.allowedOrigins = read_str_array(api, "allowedOrigins", LocalApiSettings{}.allowedOrigins);
    }
    sanitize_settings(s);
    return s;
}

json::array to_json_array(const std::vector<std::string>& items) {
    json::array arr;
    for (const auto& item : items) {
        arr.emplace_back(item);
    }
    return arr;
}

json::object encode_settings(const Settings& s) {
    json::object root;
    root["schemaVersion"] = Settings::kCurrentSchemaVersion;

    root["window"] = json::object{
        {"closeAction", to_string(s.window.closeAction)},
        {"reduceMotion", s.window.reduceMotion},
        {"theme", to_string(s.window.theme)},
        {"accent", to_string(s.window.accent)},
        {"material", to_string(s.window.material)},
    };
    root["startup"] = json::object{
        {"enabled", s.startup.enabled},
    };
    root["model"] = json::object{
        {"locationMode", to_string(s.model.locationMode)},
        {"customDirectory", s.model.customDirectory},
        {"fileName", s.model.fileName},
        {"loadDelayMilliseconds", s.model.loadDelayMilliseconds},
        {"idleUnloadSeconds", s.model.idleUnloadSeconds},
        {"startupTimeoutSeconds", s.model.startupTimeoutSeconds},
        {"deviceMode", to_string(s.model.deviceMode)},
    };
    root["screenshot"] = json::object{
        {"hotkeyModifiers", to_json_array(s.screenshot.hotkeyModifiers)},
        {"hotkeyVirtualKey", s.screenshot.hotkeyVirtualKey},
        {"ocrIdleSeconds", s.screenshot.ocrIdleSeconds},
        {"preloadDuringRecognition", s.screenshot.preloadDuringRecognition},
    };
    root["selection"] = json::object{
        {"dragToTranslate", s.selection.dragToTranslate},
        {"hoverToTranslate", s.selection.hoverToTranslate},
        {"selectionDebounceMilliseconds", s.selection.selectionDebounceMilliseconds},
        {"hoverDelayMilliseconds", s.selection.hoverDelayMilliseconds},
        {"targetLanguage", s.selection.targetLanguage},
        {"excludedApplications", to_json_array(s.selection.excludedApplications)},
    };
    root["localApi"] = json::object{
        {"enabled", s.localApi.enabled},
        {"bindAddress", s.localApi.bindAddress},
        {"port", s.localApi.port},
        {"maxQueuedApiRequests", s.localApi.maxQueuedApiRequests},
        {"requestsPerSecond", s.localApi.requestsPerSecond},
        {"burstRequests", s.localApi.burstRequests},
        {"allowedOrigins", to_json_array(s.localApi.allowedOrigins)},
    };
    return root;
}

}  // namespace

JsonSettingsStore::JsonSettingsStore(std::filesystem::path filePath)
    : filePath_(std::move(filePath)) {}

std::filesystem::path JsonSettingsStore::default_settings_path() {
    PWSTR rawPath = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &rawPath)) && rawPath != nullptr) {
        base = rawPath;
        CoTaskMemFree(rawPath);
    } else {
        base = std::filesystem::temp_directory_path();
    }
    return base / L"ScreenTranslate" / L"settings.json";
}

Outcome<SettingsLoadResult> JsonSettingsStore::load() {
    std::error_code ec;
    protectNewerSchema_ = false;
    if (!std::filesystem::exists(filePath_, ec)) {
        SettingsLoadResult res;
        sanitize_settings(res.settings);
        return Outcome<SettingsLoadResult>::ok(std::move(res));
    }

    std::ifstream ifs(filePath_, std::ios::binary);
    if (!ifs.is_open()) {
        SettingsLoadResult fallback;
        fallback.fellBackToDefaults = true;
        fallback.fallbackReason = "unreadable";
        sanitize_settings(fallback.settings);
        return Outcome<SettingsLoadResult>::ok(std::move(fallback));
    }

    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string content = oss.str();

    auto makeBackup = [&]() -> std::string {
        std::filesystem::path bakPath = filePath_;
        bakPath += L".bak";
        std::error_code bec;
        std::filesystem::copy_file(filePath_, bakPath,
                                   std::filesystem::copy_options::overwrite_existing, bec);
        if (!bec) {
            const auto u8 = bakPath.u8string();
            return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
        }
        return {};
    };

    boost::system::error_code jec;
    json::value parsed = json::parse(content, jec);
    if (jec || !parsed.is_object()) {
        SettingsLoadResult fallback;
        fallback.fellBackToDefaults = true;
        fallback.fallbackReason = "corrupt_json";
        fallback.backupPath = makeBackup();
        sanitize_settings(fallback.settings);
        return Outcome<SettingsLoadResult>::ok(std::move(fallback));
    }

    json::object root = parsed.as_object();
    int schemaVersion = read_int(root, "schemaVersion", 1);
    SettingsLoadResult res;
    res.originalSchemaVersion = schemaVersion;

    if (schemaVersion > Settings::kCurrentSchemaVersion) {
        protectNewerSchema_ = true;
        res.fellBackToDefaults = true;
        res.fallbackReason = "unsupported_future_version";
        res.backupPath = makeBackup();
        sanitize_settings(res.settings);
        return Outcome<SettingsLoadResult>::ok(std::move(res));
    }

    if (schemaVersion < 1) {
        res.fellBackToDefaults = true;
        res.fallbackReason = "corrupt_json";
        res.backupPath = makeBackup();
        sanitize_settings(res.settings);
        return Outcome<SettingsLoadResult>::ok(std::move(res));
    }

    if (schemaVersion == 1) {
        migrate_v1_to_v2(root);
        schemaVersion = 2;
        res.migrated = true;
    }
    if (schemaVersion == 2) {
        migrate_v2_to_v3(root);
        res.migrated = true;
    }

    res.settings = decode_settings(root);
    return Outcome<SettingsLoadResult>::ok(std::move(res));
}

Outcome<void> JsonSettingsStore::save(const Settings& settings) {
    return save(settings, false);
}

Outcome<void> JsonSettingsStore::save(const Settings& settings, bool allowOverwriteFuture) {
    if (protectNewerSchema_ && !allowOverwriteFuture) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::SettingsWriteFailed,
            "settings.future_schema_protected",
            false,
            "检测到更新版本的配置文件，已保留原文件；请先确认重置或升级软件。"});
    }

    Settings clean = settings;
    sanitize_settings(clean);

    std::error_code ec;
    const auto parent = filePath_.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return Outcome<void>::fail(DomainError{
                ErrorCode::SettingsWriteFailed,
                "settings.create_dir",
                false,
                "Cannot create settings directory."});
        }
    }

    auto tempPath = filePath_;
    tempPath += L".tmp." + std::to_wstring(GetCurrentProcessId());

    const std::string serialized = json::serialize(encode_settings(clean));
    {
        std::ofstream ofs(tempPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Outcome<void>::fail(DomainError{
                ErrorCode::SettingsWriteFailed,
                "settings.open_temp",
                true,
                "Cannot write temporary settings file."});
        }
        ofs.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tempPath, ec);
            return Outcome<void>::fail(DomainError{
                ErrorCode::SettingsWriteFailed,
                "settings.flush_temp",
                true,
                "Failed to flush settings file."});
        }
    }

    if (!MoveFileExW(
            tempPath.c_str(),
            filePath_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tempPath, ec);
        return Outcome<void>::fail(DomainError{
            ErrorCode::SettingsWriteFailed,
            "settings.atomic_replace",
            true,
            "Failed to replace settings file."});
    }

    return Outcome<void>::ok();
}

}  // namespace st::adapters::settings
