#pragma once

#include "domain/error.hpp"
#include "domain/selection.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace st::domain {

struct OcrLine {
    std::string text;
    PhysicalRect box;  // relative to the cropped region, physical pixels
    float confidence{0.0F};
    bool lowConfidence{false};
};

struct OcrResult {
    uint64_t generation{0};
    std::vector<OcrLine> lines;
    int elapsedMs{0};

    // Reading-order text; lines joined by '\n'.
    [[nodiscard]] std::string joined_text() const {
        std::string out;
        for (const auto& l : lines) {
            if (l.text.empty()) continue;
            if (!out.empty()) out.push_back('\n');
            out += l.text;
        }
        return out;
    }
};

// Cropped BGRA8 pixels handed over by the capture path (never persisted or sent to the translator).
struct CapturedRegion {
    uint32_t width{0};
    uint32_t height{0};
    uint32_t strideBytes{0};
    std::vector<uint8_t> bgra;
};

class ICaptureService {
public:
    virtual ~ICaptureService() = default;
    // Captures every monitor, returns after the overlay confirmed `region` (virtual-desktop physical px)
    // and releases full-screen resources.
    [[nodiscard]] virtual Outcome<CapturedRegion> capture_region(const PhysicalRect& region) = 0;
};

struct OcrRequest {
    uint64_t generation{0};
    const CapturedRegion* region{nullptr};
    std::stop_token stopToken;
};

class IOcrEngine {
public:
    virtual ~IOcrEngine() = default;
    // `onTextDetected(boxCount)` fires once after detection found trustworthy boxes, before recognition.
    [[nodiscard]] virtual Outcome<OcrResult> recognize(
        const OcrRequest& request,
        const std::function<void(std::size_t boxCount)>& onTextDetected) = 0;
    // Stops the worker process and releases IPC/shared memory (idempotent).
    virtual void shutdown() = 0;
};

}  // namespace st::domain
