#include "adapters/settings/dpapi_secret_store.hpp"
#include "adapters/settings/json_settings_store.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

using namespace st::adapters::settings;
using namespace st::domain;

namespace {

std::filesystem::path make_temp_dir(std::string_view suffix) {
    auto dir = std::filesystem::temp_directory_path() / ("st_unit_" + std::string(suffix));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

}  // namespace

TEST(JsonSettingsStoreTest, ReturnsDefaultsWhenFileMissing) {
    auto dir = make_temp_dir("missing");
    JsonSettingsStore store(dir / "settings.json");

    auto res = store.load();
    ASSERT_TRUE(res.has_value());
    EXPECT_FALSE(res.value().migrated);
    EXPECT_FALSE(res.value().fellBackToDefaults);
    EXPECT_EQ(res.value().settings.schemaVersion, 3);
    EXPECT_EQ(res.value().settings.window.closeAction, CloseAction::Tray);
    EXPECT_EQ(res.value().settings.model.fileName, "Hy-MT3-1.8B-Q8_0.gguf");
    EXPECT_TRUE(res.value().settings.localApi.enabled);
    EXPECT_NE(std::find(res.value().settings.localApi.allowedOrigins.begin(),
                        res.value().settings.localApi.allowedOrigins.end(),
                        "chrome-extension://amkbmndfnliijdhojkpoglbnaaahippg"),
              res.value().settings.localApi.allowedOrigins.end());
    std::filesystem::remove_all(dir);
}

TEST(JsonSettingsStoreTest, MigratesV1ToV3) {
    auto dir = make_temp_dir("migrate_v1");
    auto path = dir / "settings.json";
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs << R"({"schemaVersion":1,"window":{"closeToTray":false,"theme":"dark"}})";
    }

    JsonSettingsStore store(path);
    auto res = store.load();
    ASSERT_TRUE(res.has_value());
    EXPECT_TRUE(res.value().migrated);
    EXPECT_EQ(res.value().originalSchemaVersion, 1);
    EXPECT_EQ(res.value().settings.schemaVersion, 3);
    EXPECT_EQ(res.value().settings.window.closeAction, CloseAction::Exit);
    EXPECT_EQ(res.value().settings.window.theme, ThemeMode::Dark);
    EXPECT_EQ(res.value().settings.window.accent, AccentMode::Brand);
    EXPECT_EQ(res.value().settings.window.material, MaterialMode::Auto);
    std::filesystem::remove_all(dir);
}

TEST(JsonSettingsStoreTest, SaveAndReloadRoundTrip) {
    auto dir = make_temp_dir("roundtrip");
    auto path = dir / "settings.json";
    JsonSettingsStore store(path);

    Settings s;
    s.window.closeAction = CloseAction::Exit;
    s.window.theme = ThemeMode::Dark;
    s.model.locationMode = LocationMode::CustomDirectory;
    s.model.customDirectory = R"(E:\ai项目\translate\models)";
    s.model.idleUnloadSeconds = 300;
    s.localApi.enabled = true;
    s.localApi.port = 18080;

    ASSERT_TRUE(store.save(s).has_value());

    auto loaded = store.load();
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded.value().settings.window.closeAction, CloseAction::Exit);
    EXPECT_EQ(loaded.value().settings.window.theme, ThemeMode::Dark);
    EXPECT_EQ(loaded.value().settings.model.locationMode, LocationMode::CustomDirectory);
    EXPECT_EQ(loaded.value().settings.model.customDirectory, R"(E:\ai项目\translate\models)");
    EXPECT_EQ(loaded.value().settings.model.idleUnloadSeconds, 300);
    EXPECT_TRUE(loaded.value().settings.localApi.enabled);
    EXPECT_EQ(loaded.value().settings.localApi.port, 18080);
    std::filesystem::remove_all(dir);
}

TEST(JsonSettingsStoreTest, CorruptFileFallsBackWithoutOverwriting) {
    auto dir = make_temp_dir("corrupt");
    auto path = dir / "settings.json";
    const std::string badJson = "{not valid json";
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs << badJson;
    }

    JsonSettingsStore store(path);
    auto res = store.load();
    ASSERT_TRUE(res.has_value());
    EXPECT_TRUE(res.value().fellBackToDefaults);
    EXPECT_EQ(res.value().fallbackReason, "corrupt_json");
    EXPECT_FALSE(res.value().backupPath.empty());
    EXPECT_TRUE(std::filesystem::exists(dir / "settings.json.bak"));
    EXPECT_EQ(res.value().settings.schemaVersion, 3);

    std::string preserved;
    {
        std::ifstream ifs(path, std::ios::binary);
        preserved.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    }
    EXPECT_EQ(preserved, badJson);
    std::filesystem::remove_all(dir);
}

TEST(JsonSettingsStoreTest, T10_FutureSchemaVersionProtectsFileFromOverwrite) {
    auto dir = make_temp_dir("future_schema");
    auto path = dir / "settings.json";
    const std::string futureJson = R"({"schemaVersion":99,"window":{"theme":"dark"}})";
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs << futureJson;
    }

    JsonSettingsStore store(path);
    auto res = store.load();
    ASSERT_TRUE(res.has_value());
    EXPECT_TRUE(res.value().fellBackToDefaults);
    EXPECT_EQ(res.value().fallbackReason, "unsupported_future_version");
    EXPECT_TRUE(store.is_future_schema_protected());
    EXPECT_TRUE(std::filesystem::exists(dir / "settings.json.bak"));

    Settings s;
    EXPECT_FALSE(store.save(s).has_value());

    std::string preserved;
    {
        std::ifstream ifs(path, std::ios::binary);
        preserved.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    }
    EXPECT_EQ(preserved, futureJson);
    std::filesystem::remove_all(dir);
}

TEST(DpapiSecretStoreTest, ProtectsAndUnprotectsRoundTrip) {
    auto dir = make_temp_dir("dpapi");
    auto secretPath = dir / "api_key.dpapi";
    const std::string secret = "sk-local-test-secret-123456";

    ASSERT_TRUE(DpapiSecretStore::save_secret_file(secretPath, secret).has_value());
    auto loaded = DpapiSecretStore::load_secret_file(secretPath);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded.value(), secret);
    std::filesystem::remove_all(dir);
}
