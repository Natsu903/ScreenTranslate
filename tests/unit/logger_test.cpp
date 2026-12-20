#include <gtest/gtest.h>

#include "adapters/logging/BufferedFileLogger.hpp"
#include "domain/logger.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

using st::adapters::logging::BufferedFileLogger;
using st::domain::LogLevel;
using st::domain::LogRetentionPolicy;

struct TempLogDir {
    std::filesystem::path path;
    explicit TempLogDir(const std::string& name) {
        path = std::filesystem::temp_directory_path() / ("st_logger_test_" + name);
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~TempLogDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::string ReadWholeFile(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

std::chrono::system_clock::time_point FixedTime2026_12_17() {
    std::tm tm{};
    tm.tm_year = 2026 - 1900;
    tm.tm_mon = 12 - 1;
    tm.tm_mday = 17;
    tm.tm_hour = 12;
#ifdef _WIN32
    const std::time_t t = _mkgmtime(&tm);
#else
    const std::time_t t = timegm(&tm);
#endif
    return std::chrono::system_clock::from_time_t(t);
}

TEST(LoggerTest, LevelSegregatedCachePreservesHighSeverity) {
    TempLogDir dir("segregated");
    BufferedFileLogger logger(dir.path, "app", LogRetentionPolicy{}, 1234, FixedTime2026_12_17);

    logger.log(LogLevel::Error, "capture", "err1", "Sample error 1", "capture_failed");
    logger.log(LogLevel::Fatal, "crash", "fat1", "Sample fatal 1", "unhandled_seh");
    logger.log(LogLevel::Audit, "security", "aud1", "Sample audit 1");

    for (int i = 0; i < 300; ++i) {
        logger.log(LogLevel::Debug, "noise", "dbg", "Debug flood " + std::to_string(i));
        logger.log(LogLevel::Info, "noise", "inf", "Info flood " + std::to_string(i));
    }

    const auto errs = logger.recent_entries(LogLevel::Error, 50);
    const auto fats = logger.recent_entries(LogLevel::Fatal, 50);
    const auto auds = logger.recent_entries(LogLevel::Audit, 50);
    ASSERT_EQ(errs.size(), 1u);
    ASSERT_EQ(fats.size(), 1u);
    ASSERT_EQ(auds.size(), 1u);
    EXPECT_EQ(errs[0].event, "err1");
    EXPECT_EQ(fats[0].event, "fat1");
    EXPECT_EQ(auds[0].event, "aud1");
}

TEST(LoggerTest, TieredFilesAndImmediateFlush) {
    TempLogDir dir("tiered");
    LogRetentionPolicy policy;
    policy.flushThresholdEntries = 100;
    policy.flushThresholdBytes = 1024 * 1024;

    BufferedFileLogger logger(dir.path, "app", policy, 42, FixedTime2026_12_17);
    logger.log(LogLevel::Debug, "ui", "dbg_only", "Buffered debug");

    // Debug is buffered in memory until threshold or flush()
    EXPECT_FALSE(std::filesystem::exists(dir.path / "app-2026-12-17.log"));

    logger.log(LogLevel::Error, "llama", "spawn_fail", "Immediate error", "model_load_failed");
    logger.log(LogLevel::Audit, "security", "key_rotated", "Immediate audit");

    EXPECT_TRUE(std::filesystem::exists(dir.path / "app-2026-12-17.log"));
    EXPECT_TRUE(std::filesystem::exists(dir.path / "error-2026-12-17.log"));
    EXPECT_TRUE(std::filesystem::exists(dir.path / "audit-2026-12-17.log"));

    const auto errContent = ReadWholeFile(dir.path / "error-2026-12-17.log");
    const auto audContent = ReadWholeFile(dir.path / "audit-2026-12-17.log");
    EXPECT_NE(errContent.find("Immediate error"), std::string::npos);
    EXPECT_NE(audContent.find("Immediate audit"), std::string::npos);
    EXPECT_EQ(audContent.find("Immediate error"), std::string::npos);
}

TEST(LoggerTest, SizeRotationCreatesNumberedSegments) {
    TempLogDir dir("rotation");
    LogRetentionPolicy policy;
    policy.maxFileBytes = 400;
    policy.flushThresholdEntries = 1;

    BufferedFileLogger logger(dir.path, "app", policy, 99, FixedTime2026_12_17);
    for (int i = 0; i < 20; ++i) {
        logger.log(LogLevel::Info, "perf", "tick",
                   "Rotation test payload message number " + std::to_string(i));
    }
    logger.flush();

    EXPECT_TRUE(std::filesystem::exists(dir.path / "app-2026-12-17.log"));
    EXPECT_TRUE(std::filesystem::exists(dir.path / "app-2026-12-17.1.log"));
}

TEST(LoggerTest, AutoCleanupByAgeAndTotalQuota) {
    TempLogDir dir("cleanup");
    {
        std::ofstream(dir.path / "app-2020-01-01.log") << "old app";
        std::ofstream(dir.path / "ocr-worker-2020-01-01.log") << "old ocr";
        std::ofstream(dir.path / "error-2020-01-01.log") << "old error";
        std::ofstream(dir.path / "audit-2020-01-01.log") << "old audit";
        // Within 30d error/audit retention, outside 7d app retention
        std::ofstream(dir.path / "app-2026-12-05.log") << "12d old app";
        std::ofstream(dir.path / "error-2026-12-05.log") << "12d old error";
        std::ofstream(dir.path / "audit-2026-12-05.log") << "12d old audit";
    }

    LogRetentionPolicy policy;
    policy.appLogMaxAgeDays = 7;
    policy.errorLogMaxAgeDays = 30;
    policy.auditLogMaxAgeDays = 30;

    BufferedFileLogger logger(dir.path, "app", policy, 1, FixedTime2026_12_17);
    EXPECT_FALSE(std::filesystem::exists(dir.path / "app-2020-01-01.log"));
    EXPECT_FALSE(std::filesystem::exists(dir.path / "ocr-worker-2020-01-01.log"));
    EXPECT_FALSE(std::filesystem::exists(dir.path / "error-2020-01-01.log"));
    EXPECT_FALSE(std::filesystem::exists(dir.path / "audit-2020-01-01.log"));
    EXPECT_FALSE(std::filesystem::exists(dir.path / "app-2026-12-05.log"));
    EXPECT_TRUE(std::filesystem::exists(dir.path / "error-2026-12-05.log"));
    EXPECT_TRUE(std::filesystem::exists(dir.path / "audit-2026-12-05.log"));

    // Now test total byte quota eviction (evicts error before audit)
    {
        std::ofstream(dir.path / "app-2026-12-16.log") << std::string(600, 'a');
        std::ofstream(dir.path / "error-2026-12-15.log") << std::string(600, 'e');
        std::ofstream(dir.path / "audit-2026-12-15.log") << std::string(400, 'u');
    }
    LogRetentionPolicy tightPolicy = policy;
    tightPolicy.maxTotalBytes = 500;
    BufferedFileLogger quotaLogger(dir.path, "app", tightPolicy, 1, FixedTime2026_12_17);
    EXPECT_FALSE(std::filesystem::exists(dir.path / "app-2026-12-16.log"));
    EXPECT_FALSE(std::filesystem::exists(dir.path / "error-2026-12-15.log"));
    EXPECT_TRUE(std::filesystem::exists(dir.path / "audit-2026-12-15.log"));
}

TEST(LoggerTest, SanitizerRedactsSecretsAndStripsNewlines) {
    const std::string raw =
        "Auth failed\r\nheader=Bearer secretToken123456\tkey=st-abcdef1234567890 ok";
    const std::string clean = st::domain::sanitize_log_text(raw);
    EXPECT_EQ(clean.find('\r'), std::string::npos);
    EXPECT_EQ(clean.find('\n'), std::string::npos);
    EXPECT_EQ(clean.find("secretToken123456"), std::string::npos);
    EXPECT_EQ(clean.find("st-abcdef1234567890"), std::string::npos);
    EXPECT_NE(clean.find("[REDACTED]"), std::string::npos);
}

}  // namespace
