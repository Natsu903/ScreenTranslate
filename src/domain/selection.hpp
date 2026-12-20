#pragma once

#include "domain/clock.hpp"
#include "domain/error.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace st::domain {

struct PhysicalPoint {
    int32_t x{0};
    int32_t y{0};
};

struct PhysicalRect {
    int32_t left{0};
    int32_t top{0};
    int32_t right{0};
    int32_t bottom{0};
};

enum class SelectionTriggerMode {
    Drag,
    Hover,
};

struct TextCaptureRequest {
    uint64_t generation{0};
    SelectionTriggerMode mode{SelectionTriggerMode::Drag};
    PhysicalPoint cursorPos;
    std::chrono::milliseconds timeout{300};
};

struct TextCaptureResult {
    uint64_t generation{0};
    SelectionTriggerMode mode{SelectionTriggerMode::Drag};
    std::string text;
    PhysicalRect anchorRect;
    std::string sourceAppName;
};

class ITextSource {
public:
    virtual ~ITextSource() = default;
    [[nodiscard]] virtual Outcome<TextCaptureResult> capture(const TextCaptureRequest& request) = 0;
};

struct CardPresentation {
    uint64_t generation{0};
    SelectionTriggerMode mode{SelectionTriggerMode::Drag};
    PhysicalRect anchorRect;
    std::string sourceText;
    std::string translatedText;
    bool loading{false};
    bool streaming{false};
    bool cacheHit{false};
    std::string errorSafeMessage;
};

class ISurfaceManager {
public:
    virtual ~ISurfaceManager() = default;
    virtual void show_or_update_card(const CardPresentation& card) = 0;
    virtual void dismiss_card(uint64_t generation) = 0;
    virtual void dismiss_all() = 0;
    virtual void release_idle_devices() = 0;
};

// §7.2 / §9.4 2-second duplicate selection suppression and generation tracking.
class SelectionDedupe {
public:
    static constexpr std::chrono::milliseconds kDefaultWindow{2000};

    explicit SelectionDedupe(std::chrono::milliseconds window = kDefaultWindow) noexcept
        : window_(window) {}

    [[nodiscard]] bool should_accept(
        std::string_view normalizedText,
        SelectionTriggerMode mode,
        SteadyTimePoint now) {
        if (normalizedText.empty()) {
            return false;
        }
        if (hasLast_ &&
            lastText_ == normalizedText &&
            lastMode_ == mode &&
            (now - lastAcceptedAt_) < window_) {
            return false;
        }
        hasLast_ = true;
        lastText_.assign(normalizedText);
        lastMode_ = mode;
        lastAcceptedAt_ = now;
        return true;
    }

    void reset() noexcept {
        hasLast_ = false;
        lastText_.clear();
        lastAcceptedAt_ = SteadyTimePoint{};
    }

private:
    std::chrono::milliseconds window_;
    bool hasLast_{false};
    std::string lastText_;
    SelectionTriggerMode lastMode_{SelectionTriggerMode::Drag};
    SteadyTimePoint lastAcceptedAt_{};
};

// §9.4 Auto-dismiss duration: clamp(6s + 40ms * chars, 6s, 20s).
[[nodiscard]] constexpr int compute_card_auto_dismiss_ms(std::size_t charCount) noexcept {
    const int raw = 6000 + 40 * static_cast<int>(std::min<std::size_t>(charCount, 1000));
    return std::clamp(raw, 6000, 20000);
}

}  // namespace st::domain
