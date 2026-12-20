#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace st::domain {

enum class LogLevel : std::uint8_t {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
    Fatal = 4,
    Audit = 5,
};

[[nodiscard]] std::string_view to_string(LogLevel level) noexcept;
[[nodiscard]] std::string_view to_upper_string(LogLevel level) noexcept;

struct LogRecord {
    std::int64_t timestampEpochMs{0};
    std::string isoTimestamp;
    LogLevel level{LogLevel::Info};
    std::uint32_t pid{0};
    std::uint32_t tid{0};
    std::string category;
    std::string event;
    std::string errorCode;
    std::string message;
};

struct LogRetentionPolicy {
    int appLogMaxAgeDays{7};
    int errorLogMaxAgeDays{30};
    int auditLogMaxAgeDays{30};
    std::size_t maxFileBytes{4 * 1024 * 1024};
    std::size_t maxTotalBytes{32 * 1024 * 1024};
    std::size_t flushThresholdEntries{32};
    std::size_t flushThresholdBytes{8192};
};

struct LogCacheStats {
    std::size_t totalFiles{0};
    std::uint64_t totalBytes{0};
    std::size_t debugCount{0};
    std::size_t infoCount{0};
    std::size_t warnCount{0};
    std::size_t errorCount{0};
    std::size_t fatalCount{0};
    std::size_t auditCount{0};
    std::size_t lastCleanedFiles{0};
    std::uint64_t lastCleanedBytes{0};
};

/// Sanitizes log text: replaces control chars/newlines with spaces, redacts accidental
/// Bearer or st-* API keys, and truncates safely on a UTF-8 boundary.
[[nodiscard]] std::string sanitize_log_text(std::string_view raw, std::size_t maxLen = 512);

class ILogger {
public:
    virtual ~ILogger() = default;

    virtual void log(LogLevel level, std::string_view category, std::string_view event,
                     std::string_view message, std::string_view errorCode = {}) = 0;
    virtual void flush() = 0;
    [[nodiscard]] virtual std::vector<LogRecord> recent_entries(
        std::optional<LogLevel> filter = std::nullopt, std::size_t limit = 200) const = 0;
    [[nodiscard]] virtual LogCacheStats stats() const = 0;
    [[nodiscard]] virtual std::string log_directory_utf8() const = 0;
    virtual std::size_t cleanup_expired_logs() = 0;
};

void set_global_logger(std::shared_ptr<ILogger> logger);
[[nodiscard]] std::shared_ptr<ILogger> get_global_logger();

void log_debug(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode = {});
void log_info(std::string_view category, std::string_view event, std::string_view message,
              std::string_view errorCode = {});
void log_warn(std::string_view category, std::string_view event, std::string_view message,
              std::string_view errorCode = {});
void log_error(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode = {});
void log_fatal(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode = {});
void log_audit(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode = {});

}  // namespace st::domain
