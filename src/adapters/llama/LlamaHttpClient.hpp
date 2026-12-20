#pragma once

#include "domain/error.hpp"
#include "domain/translation.hpp"

#include <boost/json.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace st::adapters::llama {

struct HealthResponse {
    int httpStatus{0};
    std::string status;
};

/// HTTP/SSE client for llama-server loopback endpoints using Boost.Asio + Boost.Beast.
class LlamaHttpClient {
public:
    /// Returns the number of currently alive streaming sessions (for C10 leak regression checks).
    static std::size_t ActiveStreamSessionCount() noexcept;

    /// Picks an available ephemeral TCP port on 127.0.0.1.
    static std::uint16_t PickEphemeralLoopbackPort();

    /// GET /health with Bearer apiKey.
    static st::domain::Outcome<HealthResponse> GetHealth(
        std::uint16_t port,
        std::string_view apiKey,
        std::chrono::milliseconds timeout);

    /// GET /v1/models and checks that expectedModelId is listed.
    static st::domain::Outcome<void> VerifyModelLoaded(
        std::uint16_t port,
        std::string_view apiKey,
        std::string_view expectedModelId,
        std::chrono::milliseconds timeout);

    /// POST /apply-template with messages array; returns rendered prompt string.
    static st::domain::Outcome<std::string> ApplyTemplate(
        std::uint16_t port,
        std::string_view apiKey,
        const boost::json::array& messages,
        std::chrono::milliseconds timeout);

    /// POST /tokenize with prompt; returns token count.
    static st::domain::Outcome<int> TokenizeCount(
        std::uint16_t port,
        std::string_view apiKey,
        std::string_view prompt,
        std::chrono::milliseconds timeout);

    /// POST /v1/chat/completions (supports stream=true SSE and stream=false JSON).
    static st::domain::Outcome<st::domain::TranslationResult> ChatCompletions(
        std::uint16_t port,
        std::string_view apiKey,
        const boost::json::object& requestBody,
        std::string_view requestId,
        std::stop_token stopToken,
        st::domain::SteadyTimePoint deadline,
        std::function<void(std::string_view delta)> onDelta);
};

}  // namespace st::adapters::llama
