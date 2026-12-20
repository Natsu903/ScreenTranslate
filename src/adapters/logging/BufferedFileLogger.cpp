#include "adapters/logging/BufferedFileLogger.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>

namespace st::adapters::logging {

namespace {

constexpr std::size_t kUnifiedRingCapacity = 256;

struct ParsedDate {
    int year{0};
    int month{0};
    int day{0};
    bool valid{false};
};

std::tm ToUtcTm(std::time_t t) noexcept {
    std::tm out{};
#ifdef _WIN32
    ::gmtime_s(&out, &t);
#else
    ::gmtime_r(&t, &out);
#endif
    return out;
}

std::string FormatDateYmd(const std::tm& tmUtc) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday);
    return std::string(buf);
}

std::string FormatIsoUtc(std::chrono::system_clock::time_point tp, std::string& outDateYmd) {
    const auto msTotal =
        std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
    const auto sec = static_cast<std::time_t>(msTotal / 1000);
    auto msPart = static_cast<int>(msTotal % 1000);
    if (msPart < 0) {
        msPart += 1000;
    }
    const std::tm tmUtc = ToUtcTm(sec);
    outDateYmd = FormatDateYmd(tmUtc);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                  tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
                  tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec, msPart);
    return std::string(buf);
}

ParsedDate ParseDatePrefix(std::string_view s) noexcept {
    if (s.size() < 10 || s[4] != '-' || s[7] != '-') {
        return {};
    }
    auto parseDigits = [&](std::size_t off, std::size_t len, int& out) -> bool {
        int val = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const char c = s[off + i];
            if (c < '0' || c > '9') {
                return false;
            }
            val = val * 10 + (c - '0');
        }
        out = val;
        return true;
    };
    ParsedDate d;
    if (!parseDigits(0, 4, d.year) || !parseDigits(5, 2, d.month) ||
        !parseDigits(8, 2, d.day)) {
        return {};
    }
    if (d.month < 1 || d.month > 12 || d.day < 1 || d.day > 31) {
        return {};
    }
    d.valid = true;
    return d;
}

// Howard Hinnant civil-from-days / days-from-civil algorithm
std::int64_t DaysFromCivil(int y, unsigned m, unsigned d) noexcept {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

enum class ChannelKind : int {
    App = 0,
    Error = 1,
    Audit = 2,
};

struct CandidateLogFile {
    std::filesystem::path path;
    ChannelKind channel{ChannelKind::App};
    std::string dateStr;
    std::int64_t ageDays{0};
    std::uint64_t sizeBytes{0};
    bool isActiveToday{false};
};

bool IdentifyChannel(std::string_view fileName, std::string_view appPrefix,
                     ChannelKind& outChannel, std::string_view& outRestAfterDash) {
    auto checkPrefix = [&](std::string_view pfx, ChannelKind kind) -> bool {
        if (fileName.size() > pfx.size() + 1 &&
            fileName.rfind(pfx, 0) == 0 &&
            fileName[pfx.size()] == '-') {
            outChannel = kind;
            outRestAfterDash = fileName.substr(pfx.size() + 1);
            return true;
        }
        return false;
    };
    if (checkPrefix(appPrefix, ChannelKind::App)) return true;
    if (checkPrefix("app", ChannelKind::App)) return true;
    if (checkPrefix("ocr-worker", ChannelKind::App)) return true;
    if (checkPrefix("error", ChannelKind::Error)) return true;
    if (checkPrefix("audit", ChannelKind::Audit)) return true;
    return false;
}

std::uint32_t CurrentThreadIdU32() noexcept {
    const auto h = std::hash<std::thread::id>{}(std::this_thread::get_id());
    return static_cast<std::uint32_t>(h & 0xFFFFFFFFu);
}

std::string FormatLine(const st::domain::LogRecord& rec) {
    std::ostringstream oss;
    oss << rec.isoTimestamp << " [" << st::domain::to_upper_string(rec.level) << "]"
        << " [" << rec.category << "]"
        << " [" << rec.event << "]"
        << " [pid=" << rec.pid << " tid=" << rec.tid << "]";
    if (!rec.errorCode.empty()) {
        oss << " [code=" << rec.errorCode << "]";
    }
    oss << " " << rec.message << "\n";
    return oss.str();
}

}  // namespace

BufferedFileLogger::BufferedFileLogger(std::filesystem::path logDir,
                                       std::string appChannelPrefix,
                                       st::domain::LogRetentionPolicy policy,
                                       std::uint32_t pid,
                                       WallClock wallClock)
    : logDir_(std::move(logDir)),
      appChannelPrefix_(appChannelPrefix.empty() ? "app" : std::move(appChannelPrefix)),
      policy_(policy),
      pid_(pid),
      wallClock_(std::move(wallClock)) {
    std::error_code ec;
    std::filesystem::create_directories(logDir_, ec);
    CleanupExpiredLogsLocked();
}

BufferedFileLogger::~BufferedFileLogger() {
    try {
        flush();
    } catch (...) {
    }
}

std::size_t BufferedFileLogger::RingCapacityForLevel(st::domain::LogLevel level) noexcept {
    switch (level) {
        case st::domain::LogLevel::Debug: return 128;
        case st::domain::LogLevel::Info: return 128;
        case st::domain::LogLevel::Warn: return 128;
        case st::domain::LogLevel::Error: return 256;
        case st::domain::LogLevel::Fatal: return 64;
        case st::domain::LogLevel::Audit: return 256;
    }
    return 128;
}

void BufferedFileLogger::log(st::domain::LogLevel level, std::string_view category,
                             std::string_view event, std::string_view message,
                             std::string_view errorCode) {
    const auto now = wallClock_();
    std::string dateStr;
    const std::string iso = FormatIsoUtc(now, dateStr);
    const auto epochMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();

    st::domain::LogRecord rec;
    rec.timestampEpochMs = epochMs;
    rec.isoTimestamp = iso;
    rec.level = level;
    rec.pid = pid_;
    rec.tid = CurrentThreadIdU32();
    rec.category = st::domain::sanitize_log_text(category, 64);
    rec.event = st::domain::sanitize_log_text(event, 96);
    rec.errorCode = st::domain::sanitize_log_text(errorCode, 64);
    rec.message = st::domain::sanitize_log_text(message, 512);

    const std::string formatted = FormatLine(rec);

    std::lock_guard lock(mutex_);

    const auto lvlIdx = static_cast<std::size_t>(level);
    auto& lvlRing = levelRings_[lvlIdx];
    const std::size_t cap = RingCapacityForLevel(level);
    if (lvlRing.size() >= cap) {
        lvlRing.pop_front();
    }
    lvlRing.push_back(rec);

    if (unifiedRing_.size() >= kUnifiedRingCapacity) {
        unifiedRing_.pop_front();
    }
    unifiedRing_.push_back(rec);

    // Date rollover: flush prior day buffer and clean expired logs
    if (!currentAppDate_.empty() && currentAppDate_ != dateStr) {
        FlushAppBufferLocked();
        CleanupExpiredLogsLocked();
    }
    currentAppDate_ = dateStr;

    pendingAppLines_.push_back(formatted);
    pendingAppBytes_ += formatted.size();

    const bool immediate = (level == st::domain::LogLevel::Warn ||
                            level == st::domain::LogLevel::Error ||
                            level == st::domain::LogLevel::Fatal ||
                            level == st::domain::LogLevel::Audit);

    if (immediate ||
        pendingAppLines_.size() >= policy_.flushThresholdEntries ||
        pendingAppBytes_ >= policy_.flushThresholdBytes) {
        FlushAppBufferLocked();
    }

    if (level == st::domain::LogLevel::Warn ||
        level == st::domain::LogLevel::Error ||
        level == st::domain::LogLevel::Fatal) {
        const bool flushErr = (level == st::domain::LogLevel::Error ||
                               level == st::domain::LogLevel::Fatal);
        AppendLineToChannelLocked("error", dateStr, formatted, flushErr);
    }

    if (level == st::domain::LogLevel::Audit) {
        AppendLineToChannelLocked("audit", dateStr, formatted, true);
    }
}

void BufferedFileLogger::flush() {
    std::lock_guard lock(mutex_);
    FlushAppBufferLocked();
}

void BufferedFileLogger::FlushAppBufferLocked() {
    if (pendingAppLines_.empty()) {
        return;
    }
    std::string dateStr = currentAppDate_;
    if (dateStr.empty()) {
        FormatIsoUtc(wallClock_(), dateStr);
    }
    std::string combined;
    combined.reserve(pendingAppBytes_);
    for (const auto& line : pendingAppLines_) {
        combined.append(line);
    }
    pendingAppLines_.clear();
    pendingAppBytes_ = 0;

    AppendLineToChannelLocked(appChannelPrefix_, dateStr, combined, true);
}

void BufferedFileLogger::AppendLineToChannelLocked(const std::string& channelPrefix,
                                                   const std::string& dateStr,
                                                   const std::string& content,
                                                   bool immediateFlush) {
    std::error_code ec;
    std::filesystem::create_directories(logDir_, ec);
    const auto activePath = logDir_ / (channelPrefix + "-" + dateStr + ".log");
    RotateChannelIfNeededLocked(activePath);

    std::ofstream out(activePath, std::ios::binary | std::ios::app);
    if (!out.is_open()) {
        return;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (immediateFlush) {
        out.flush();
    }
    RefreshFileStatsLocked();
}

void BufferedFileLogger::RotateChannelIfNeededLocked(const std::filesystem::path& activePath) {
    std::error_code ec;
    if (!std::filesystem::exists(activePath, ec)) {
        return;
    }
    const auto sz = std::filesystem::file_size(activePath, ec);
    if (ec || sz < policy_.maxFileBytes) {
        return;
    }

    const std::string stem = activePath.stem().string();
    const auto parent = activePath.parent_path();

    // Remove oldest segment if present
    const auto oldest = parent / (stem + "." + std::to_string(kMaxRotatedSegments) + ".log");
    std::filesystem::remove(oldest, ec);

    for (std::size_t idx = kMaxRotatedSegments; idx > 1; --idx) {
        const auto src = parent / (stem + "." + std::to_string(idx - 1) + ".log");
        const auto dst = parent / (stem + "." + std::to_string(idx) + ".log");
        if (std::filesystem::exists(src, ec)) {
            std::filesystem::rename(src, dst, ec);
        }
    }

    const auto firstRot = parent / (stem + ".1.log");
    std::filesystem::rename(activePath, firstRot, ec);

    CleanupExpiredLogsLocked();
}

std::size_t BufferedFileLogger::cleanup_expired_logs() {
    std::lock_guard lock(mutex_);
    FlushAppBufferLocked();
    return CleanupExpiredLogsLocked();
}

std::size_t BufferedFileLogger::CleanupExpiredLogsLocked() {
    std::error_code ec;
    if (!std::filesystem::exists(logDir_, ec)) {
        totalFiles_ = 0;
        totalBytes_ = 0;
        return 0;
    }

    const auto now = wallClock_();
    std::string todayStr;
    FormatIsoUtc(now, todayStr);
    const ParsedDate todayParsed = ParseDatePrefix(todayStr);
    const std::int64_t todayDays =
        todayParsed.valid ? DaysFromCivil(todayParsed.year,
                                          static_cast<unsigned>(todayParsed.month),
                                          static_cast<unsigned>(todayParsed.day))
                          : 0;

    std::vector<CandidateLogFile> kept;
    std::size_t deletedFiles = 0;
    std::uint64_t deletedBytes = 0;

    for (const auto& entry : std::filesystem::directory_iterator(logDir_, ec)) {
        if (ec || !entry.is_regular_file(ec)) {
            continue;
        }
        const auto p = entry.path();
        if (p.extension() != ".log") {
            continue;
        }
        const std::string fname = p.filename().string();
        ChannelKind channel{};
        std::string_view rest;
        if (!IdentifyChannel(fname, appChannelPrefix_, channel, rest)) {
            continue;
        }

        const auto sz = entry.file_size(ec);
        const std::uint64_t fileBytes = ec ? 0 : static_cast<std::uint64_t>(sz);

        const ParsedDate pd = ParseDatePrefix(rest);
        std::int64_t ageDays = 0;
        std::string dateStr;
        if (pd.valid && todayParsed.valid) {
            dateStr = std::string(rest.substr(0, 10));
            const std::int64_t fileDays = DaysFromCivil(
                pd.year, static_cast<unsigned>(pd.month), static_cast<unsigned>(pd.day));
            ageDays = std::max<std::int64_t>(0, todayDays - fileDays);
        } else {
            const auto ftime = entry.last_write_time(ec);
            if (!ec) {
                const auto fnow = std::filesystem::file_time_type::clock::now();
                const auto diff = std::chrono::duration_cast<std::chrono::hours>(fnow - ftime).count();
                ageDays = std::max<std::int64_t>(0, diff / 24);
            }
        }

        const bool isTodayActive =
            (!dateStr.empty() && dateStr == todayStr && rest.size() == 14);  // YYYY-MM-DD.log

        int maxAgeDays = policy_.appLogMaxAgeDays;
        if (channel == ChannelKind::Error) {
            maxAgeDays = policy_.errorLogMaxAgeDays;
        } else if (channel == ChannelKind::Audit) {
            maxAgeDays = policy_.auditLogMaxAgeDays;
        }

        if (!isTodayActive && ageDays > maxAgeDays) {
            if (std::filesystem::remove(p, ec) && !ec) {
                ++deletedFiles;
                deletedBytes += fileBytes;
                continue;
            }
        }

        CandidateLogFile cand;
        cand.path = p;
        cand.channel = channel;
        cand.dateStr = dateStr;
        cand.ageDays = ageDays;
        cand.sizeBytes = fileBytes;
        cand.isActiveToday = isTodayActive;
        kept.push_back(std::move(cand));
    }

    // Enforce total directory byte quota (evict oldest inactive app -> error -> audit)
    std::uint64_t sumBytes = 0;
    for (const auto& c : kept) {
        sumBytes += c.sizeBytes;
    }

    if (sumBytes > policy_.maxTotalBytes) {
        std::sort(kept.begin(), kept.end(), [](const CandidateLogFile& a, const CandidateLogFile& b) {
            if (a.isActiveToday != b.isActiveToday) {
                return !a.isActiveToday;
            }
            if (a.channel != b.channel) {
                return static_cast<int>(a.channel) < static_cast<int>(b.channel);
            }
            if (a.ageDays != b.ageDays) {
                return a.ageDays > b.ageDays;
            }
            return a.path.filename().string() < b.path.filename().string();
        });

        for (auto it = kept.begin(); it != kept.end() && sumBytes > policy_.maxTotalBytes;) {
            if (it->isActiveToday) {
                ++it;
                continue;
            }
            if (std::filesystem::remove(it->path, ec) && !ec) {
                sumBytes -= it->sizeBytes;
                ++deletedFiles;
                deletedBytes += it->sizeBytes;
                it = kept.erase(it);
            } else {
                ++it;
            }
        }
    }

    totalFiles_ = kept.size();
    totalBytes_ = sumBytes;
    if (deletedFiles > 0) {
        lastCleanedFiles_ += deletedFiles;
        lastCleanedBytes_ += deletedBytes;
    }
    return deletedFiles;
}

void BufferedFileLogger::RefreshFileStatsLocked() {
    std::error_code ec;
    std::size_t count = 0;
    std::uint64_t bytes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(logDir_, ec)) {
        if (ec || !entry.is_regular_file(ec)) {
            continue;
        }
        if (entry.path().extension() == ".log") {
            ++count;
            const auto sz = entry.file_size(ec);
            if (!ec) {
                bytes += static_cast<std::uint64_t>(sz);
            }
        }
    }
    totalFiles_ = count;
    totalBytes_ = bytes;
}

std::vector<st::domain::LogRecord> BufferedFileLogger::recent_entries(
    std::optional<st::domain::LogLevel> filter, std::size_t limit) const {
    std::lock_guard lock(mutex_);
    const auto& src = filter.has_value()
                          ? levelRings_[static_cast<std::size_t>(*filter)]
                          : unifiedRing_;
    if (src.empty() || limit == 0) {
        return {};
    }
    const std::size_t n = std::min(limit, src.size());
    const std::size_t start = src.size() - n;
    std::vector<st::domain::LogRecord> out;
    out.reserve(n);
    for (std::size_t i = start; i < src.size(); ++i) {
        out.push_back(src[i]);
    }
    return out;
}

st::domain::LogCacheStats BufferedFileLogger::stats() const {
    std::lock_guard lock(mutex_);
    st::domain::LogCacheStats s;
    s.totalFiles = totalFiles_;
    s.totalBytes = totalBytes_;
    s.debugCount = levelRings_[static_cast<std::size_t>(st::domain::LogLevel::Debug)].size();
    s.infoCount = levelRings_[static_cast<std::size_t>(st::domain::LogLevel::Info)].size();
    s.warnCount = levelRings_[static_cast<std::size_t>(st::domain::LogLevel::Warn)].size();
    s.errorCount = levelRings_[static_cast<std::size_t>(st::domain::LogLevel::Error)].size();
    s.fatalCount = levelRings_[static_cast<std::size_t>(st::domain::LogLevel::Fatal)].size();
    s.auditCount = levelRings_[static_cast<std::size_t>(st::domain::LogLevel::Audit)].size();
    s.lastCleanedFiles = lastCleanedFiles_;
    s.lastCleanedBytes = lastCleanedBytes_;
    return s;
}

std::string BufferedFileLogger::log_directory_utf8() const {
    const auto u8 = logDir_.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

}  // namespace st::adapters::logging
