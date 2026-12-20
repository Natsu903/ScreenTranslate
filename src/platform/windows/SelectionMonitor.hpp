#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace st::platform::windows {

enum class SelectionGestureKind {
    Drag,
    Hover,
};

struct SelectionGestureEvent {
    SelectionGestureKind kind{SelectionGestureKind::Drag};
    std::uint64_t generation{0};
    POINT downPoint{};
    POINT upPoint{};
    HWND targetRootHwnd{nullptr};
    bool wasIBeamCursor{false};
};

struct SelectionMonitorConfig {
    bool dragEnabled{false};
    bool hoverEnabled{false};
    bool watchOutsideClick{false};
    int selectionDebounceMs{120};
    int hoverDelayMs{550};
};

struct SelectionMonitorCallbacks {
    std::function<void(const SelectionGestureEvent& ev)> onGestureTriggered;
    std::function<void(POINT cursorScreenPt)> onCursorMoved;
    std::function<void(POINT screenPt)> onOutsideClick;
    std::function<void()> onHoverCancelled;
};

/// Dedicated input thread registering Raw Input mouse (RIDEV_INPUTSINK, mouse-only)
/// only when dragToTranslate or hoverToTranslate is enabled (§7.2).
class SelectionMonitor {
public:
    SelectionMonitor() = default;
    ~SelectionMonitor();

    SelectionMonitor(const SelectionMonitor&) = delete;
    SelectionMonitor& operator=(const SelectionMonitor&) = delete;

    void Configure(const SelectionMonitorConfig& config, SelectionMonitorCallbacks callbacks);
    void Stop();

    /// Increments the gesture generation to invalidate any in-flight selection/hover.
    std::uint64_t InvalidateGeneration();
    std::uint64_t generation() const noexcept { return generation_.load(); }
    bool is_running() const noexcept { return running_.load(); }

private:
    void InputThreadMain(std::stop_token stopToken);
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void HandleRawMouse(const RAWMOUSE& mouse);

    mutable std::mutex mutex_;
    SelectionMonitorConfig config_;
    SelectionMonitorCallbacks callbacks_;

    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> generation_{0};

    HWND hwnd_{nullptr};
    DWORD threadId_{0};
    std::jthread thread_;

    // Input-thread-only state
    bool leftDown_{false};
    bool downWasIBeam_{false};
    POINT downPt_{};
    POINT pendingDragUpPt_{};
    std::uint64_t pendingDragGen_{0};
    HWND pendingDragRootHwnd_{nullptr};
    POINT hoverAnchor_{};
    bool hasHoverAnchor_{false};
};

}  // namespace st::platform::windows
