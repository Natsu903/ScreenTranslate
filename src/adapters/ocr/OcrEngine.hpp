#pragma once

#include "adapters/ocr/OcrIpcProtocol.hpp"
#include "domain/error.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace st::adapters::ocr {

struct OcrEngineConfig {
    std::filesystem::path detModelPath;
    std::filesystem::path recModelPath;
    std::filesystem::path dictPath;  // Optional; if empty, reads embedded "character" metadata
    int intraOpNumThreads{3};
    int detMaxSideLen{960};
    float detThresh{0.30f};
    float detBoxThresh{0.60f};
    float detUnclipRatio{1.50f};
    float lowConfidenceThreshold{ipc::kDefaultLowConfidenceThreshold};
};

struct OcrEngineResult {
    std::vector<ipc::OcrLine> lines;
    uint64_t elapsedMs{0};
    uint32_t detectedBoxes{0};
};

class OcrEngine {
public:
    OcrEngine();
    ~OcrEngine();

    OcrEngine(const OcrEngine&) = delete;
    OcrEngine& operator=(const OcrEngine&) = delete;

    [[nodiscard]] domain::Outcome<void> init(const OcrEngineConfig& config);
    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] std::string model_label() const;
    [[nodiscard]] uint64_t init_ms() const noexcept;

    [[nodiscard]] domain::Outcome<OcrEngineResult> recognize_bgra(
        const uint8_t* bgra,
        uint32_t width,
        uint32_t height,
        uint32_t strideBytes,
        const std::function<void(uint32_t boxCount)>& onTextDetected = {},
        const std::atomic<bool>* cancelFlag = nullptr,
        uint32_t timeoutMs = 15000);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace st::adapters::ocr
