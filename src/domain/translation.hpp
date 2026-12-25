#pragma once

#include "domain/clock.hpp"
#include "domain/error.hpp"
#include "domain/model.hpp"
#include "domain/settings.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace st::domain {

enum class RequestSource {
    MainWindow,
    DragSelection,
    HoverSelection,
    ScreenshotOcr,
    LocalApi,
};

struct ChatMessage {
    std::string role;
    std::string content;
};

using TranslationPayload = std::variant<std::string, std::vector<ChatMessage>>;

struct TranslatedChunkRecord {
    std::string leadingSeparator;
    std::string sourceText;
    std::string translatedText;
    std::string finishReason{"stop"};
    int splitDepth{0};
};

struct TranslationRequest {
    std::string requestId;
    RequestSource source{RequestSource::MainWindow};
    uint64_t generation{0};
    ModelSnapshot modelSnapshot;
    TranslationPayload payload;
    std::string rawSourceText;
    std::string targetLanguage{"简体中文"};
    bool stream{true};
    std::optional<double> temperature;
    std::optional<double> topP;
    std::optional<int> maxTokens;
    bool forceSplitRetranslate{false};
    SteadyTimePoint deadline{};
    std::stop_token stopToken;
    std::string sourceLanguage{"自动检测"};
    std::vector<TranslatedChunkRecord> priorChunks;
};

struct TokenUsage {
    int promptTokens{0};
    int completionTokens{0};
};

struct TranslationTimings {
    double firstTokenMs{0.0};
    double totalMs{0.0};
};

struct TranslationResult {
    std::string requestId;
    std::string text;
    std::string finishReason{"stop"};
    TokenUsage usage;
    TranslationTimings timings;
    bool fromCache{false};
    std::vector<TranslatedChunkRecord> chunks;
};

class ITokenCounter {
public:
    virtual ~ITokenCounter() = default;
    [[nodiscard]] virtual Outcome<int> count_tokens(const std::vector<ChatMessage>& messages) = 0;
};

class IInferenceBackend {
public:
    virtual ~IInferenceBackend() = default;

    [[nodiscard]] virtual Outcome<void> start(
        const ModelSnapshot& snapshot,
        DeviceMode deviceMode,
        std::chrono::milliseconds timeout) = 0;

    /// Requests immediate cancellation of any in-progress start() attempt (non-blocking, thread-safe).
    virtual void cancel_start() noexcept {}

    virtual void stop() = 0;
    [[nodiscard]] virtual bool is_ready() const noexcept = 0;

    [[nodiscard]] virtual Outcome<TranslationResult> translate(
        const TranslationRequest& request,
        std::function<void(std::string_view delta)> onDelta) = 0;
};

class IResultSink {
public:
    virtual ~IResultSink() = default;
    virtual void on_queued(std::string_view requestId, uint64_t generation) = 0;
    virtual void on_loading(std::string_view requestId, uint64_t generation) = 0;
    virtual void on_delta(std::string_view requestId, uint64_t generation, std::string_view delta) = 0;
    virtual void on_done(std::string_view requestId, uint64_t generation, const TranslationResult& result) = 0;
    virtual void on_failed(std::string_view requestId, uint64_t generation, const DomainError& error) = 0;
};

}  // namespace st::domain
