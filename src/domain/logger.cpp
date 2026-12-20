#include "domain/logger.hpp"

#include <cctype>
#include <mutex>

namespace st::domain {

namespace {

std::mutex& LoggerRegistryMutex() {
    static std::mutex m;
    return m;
}

std::shared_ptr<ILogger>& GlobalLoggerSlot() {
    static std::shared_ptr<ILogger> instance;
    return instance;
}

bool StartsWithCaseInsensitive(std::string_view s, std::size_t pos, std::string_view prefix) {
    if (pos + prefix.size() > s.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto a = static_cast<unsigned char>(s[pos + i]);
        const auto b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

bool IsTokenChar(unsigned char ch) {
    return std::isalnum(ch) != 0 || ch == '-' || ch == '_' || ch == '.' || ch == '+';
}

bool IsWordBoundaryBefore(std::string_view s, std::size_t pos) {
    if (pos == 0) {
        return true;
    }
    const auto prev = static_cast<unsigned char>(s[pos - 1]);
    return std::isalnum(prev) == 0 && prev != '_' && prev != '-';
}

void Emit(LogLevel level, std::string_view category, std::string_view event,
          std::string_view message, std::string_view errorCode) {
    auto logger = get_global_logger();
    if (logger) {
        logger->log(level, category, event, message, errorCode);
    }
}

}  // namespace

std::string_view to_string(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Debug: return "debug";
        case LogLevel::Info: return "info";
        case LogLevel::Warn: return "warn";
        case LogLevel::Error: return "error";
        case LogLevel::Fatal: return "fatal";
        case LogLevel::Audit: return "audit";
    }
    return "info";
}

std::string_view to_upper_string(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO";
        case LogLevel::Warn: return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
        case LogLevel::Audit: return "AUDIT";
    }
    return "INFO";
}

std::string sanitize_log_text(std::string_view raw, std::size_t maxLen) {
    if (raw.empty() || maxLen == 0) {
        return {};
    }

    std::string normalized;
    normalized.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch == '\r' || ch == '\n' || ch == '\t' || (ch < 0x20) || ch == 0x7F) {
            normalized.push_back(' ');
        } else {
            normalized.push_back(static_cast<char>(ch));
        }
    }

    std::string redacted;
    redacted.reserve(normalized.size());
    std::size_t i = 0;
    while (i < normalized.size()) {
        if (IsWordBoundaryBefore(normalized, i) && StartsWithCaseInsensitive(normalized, i, "Bearer ")) {
            redacted.append("Bearer [REDACTED]");
            i += 7;
            while (i < normalized.size() && normalized[i] == ' ') {
                ++i;
            }
            while (i < normalized.size() && IsTokenChar(static_cast<unsigned char>(normalized[i]))) {
                ++i;
            }
            continue;
        }
        if (IsWordBoundaryBefore(normalized, i) && StartsWithCaseInsensitive(normalized, i, "st-")) {
            std::size_t j = i + 3;
            while (j < normalized.size() && IsTokenChar(static_cast<unsigned char>(normalized[j]))) {
                ++j;
            }
            // Only redact token-like st-<>=6 chars (avoid short English words or flags)
            if (j - (i + 3) >= 6) {
                redacted.append("[REDACTED]");
                i = j;
                continue;
            }
        }
        redacted.push_back(normalized[i]);
        ++i;
    }

    if (redacted.size() <= maxLen) {
        return redacted;
    }

    std::size_t cut = maxLen;
    while (cut > 0 && (static_cast<unsigned char>(redacted[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    redacted.resize(cut);
    return redacted;
}

void set_global_logger(std::shared_ptr<ILogger> logger) {
    std::lock_guard lock(LoggerRegistryMutex());
    GlobalLoggerSlot() = std::move(logger);
}

std::shared_ptr<ILogger> get_global_logger() {
    std::lock_guard lock(LoggerRegistryMutex());
    return GlobalLoggerSlot();
}

void log_debug(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode) {
    Emit(LogLevel::Debug, category, event, message, errorCode);
}

void log_info(std::string_view category, std::string_view event, std::string_view message,
              std::string_view errorCode) {
    Emit(LogLevel::Info, category, event, message, errorCode);
}

void log_warn(std::string_view category, std::string_view event, std::string_view message,
              std::string_view errorCode) {
    Emit(LogLevel::Warn, category, event, message, errorCode);
}

void log_error(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode) {
    Emit(LogLevel::Error, category, event, message, errorCode);
}

void log_fatal(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode) {
    Emit(LogLevel::Fatal, category, event, message, errorCode);
}

void log_audit(std::string_view category, std::string_view event, std::string_view message,
               std::string_view errorCode) {
    Emit(LogLevel::Audit, category, event, message, errorCode);
}

}  // namespace st::domain
