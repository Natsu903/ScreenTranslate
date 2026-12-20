#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "SelectionMonitor.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace st::platform::windows {

struct ExtractedTextResult {
    SelectionGestureKind kind{SelectionGestureKind::Drag};
    std::uint64_t generation{0};
    HWND sourceHwnd{nullptr};
    std::string textUtf8;
    RECT anchorRectPx{};
    bool tooLongForCard{false};
    bool truncatedAtLimit{false};
};

struct UiaTextSourceConfig {
    std::vector<std::string> excludedApplications;
    std::string targetLanguage{"简体中文"};
    std::uint64_t modelConfigGeneration{0};
};

/// Dedicated COM MTA UI Automation worker thread for drag & hover text extraction (§7.2).
class UiaTextSource {
public:
    static constexpr int kTimeoutMs = 450;
    static constexpr std::size_t kMaxCardTextChars = 65536;

    using ResultCallback = std::function<void(const ExtractedTextResult&)>;
    using UnsupportedCallback =
        std::function<void(SelectionGestureKind, std::uint64_t, HWND sourceHwnd, bool wasIBeamCursor)>;

    UiaTextSource() = default;
    ~UiaTextSource();

    UiaTextSource(const UiaTextSource&) = delete;
    UiaTextSource& operator=(const UiaTextSource&) = delete;

    void Start(ResultCallback onExtracted, UnsupportedCallback onUnsupported = nullptr);
    void Stop();

    void UpdateConfig(const UiaTextSourceConfig& config);
    void SubmitGesture(const SelectionGestureEvent& ev);
    void InvalidateGeneration(std::uint64_t minValidGeneration);
    void NotifyCursorMoved(POINT pt);
    void ClearDedupe();

private:
    struct PendingJob {
        SelectionGestureEvent ev;
    };

    void WorkerMain(std::stop_token stopToken);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<PendingJob> queue_;
    UiaTextSourceConfig config_;
    ResultCallback onExtracted_;
    UnsupportedCallback onUnsupported_;

    std::atomic<std::uint64_t> minValidGeneration_{0};
    std::atomic<bool> running_{false};
    std::jthread worker_;

    // Deduplication state (2s window + hover leave-word guard)
    HWND lastDedupeHwnd_{nullptr};
    std::string lastDedupeText_;
    std::string lastDedupeLang_;
    std::uint64_t lastDedupeModelGen_{0};
    std::chrono::steady_clock::time_point lastDedupeTime_{};
    RECT lastHoverWordRect_{};
    bool waitingHoverLeaveWord_{false};
};

}  // namespace st::platform::windows
