#pragma once

#include "domain/logger.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace st::adapters::logging {

class BufferedFileLogger final : public st::domain::ILogger {
public:
    using WallClock = std::function<std::chrono::system_clock::time_point()>;

    explicit BufferedFileLogger(
        std::filesystem::path logDir,
        std::string appChannelPrefix = "app",
        st::domain::LogRetentionPolicy policy = {},
        std::uint32_t pid = 0,
        WallClock wallClock = []() { return std::chrono::system_clock::now(); });

    ~BufferedFileLogger() override;

    BufferedFileLogger(const BufferedFileLogger&) = delete;
    BufferedFileLogger& operator=(const BufferedFileLogger&) = delete;

    void log(st::domain::LogLevel level, std::string_view category, std::string_view event,
             std::string_view message, std::string_view errorCode = {}) override;
    void flush() override;

    [[nodiscard]] std::vector<st::domain::LogRecord> recent_entries(
        std::optional<st::domain::LogLevel> filter = std::nullopt,
        std::size_t limit = 200) const override;

    [[nodiscard]] st::domain::LogCacheStats stats() const override;
    [[nodiscard]] std::string log_directory_utf8() const override;
    std::size_t cleanup_expired_logs() override;

private:
    static constexpr std::size_t kLevelCount = 6;
    static constexpr std::size_t kMaxRotatedSegments = 5;

    static std::size_t RingCapacityForLevel(st::domain::LogLevel level) noexcept;
    void FlushAppBufferLocked();
    void AppendLineToChannelLocked(const std::string& channelPrefix,
                                   const std::string& dateStr,
                                   const std::string& line,
                                   bool immediateFlush);
    void RotateChannelIfNeededLocked(const std::filesystem::path& activePath);
    std::size_t CleanupExpiredLogsLocked();
    void RefreshFileStatsLocked();

    std::filesystem::path logDir_;
    std::string appChannelPrefix_;
    st::domain::LogRetentionPolicy policy_;
    std::uint32_t pid_{0};
    WallClock wallClock_;

    mutable std::mutex mutex_;
    std::array<std::deque<st::domain::LogRecord>, kLevelCount> levelRings_;
    std::deque<st::domain::LogRecord> unifiedRing_;

    std::vector<std::string> pendingAppLines_;
    std::size_t pendingAppBytes_{0};
    std::string currentAppDate_;

    std::size_t totalFiles_{0};
    std::uint64_t totalBytes_{0};
    std::size_t lastCleanedFiles_{0};
    std::uint64_t lastCleanedBytes_{0};
};

}  // namespace st::adapters::logging
