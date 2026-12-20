#pragma once

#include "domain/translation.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace st::translation {

struct OpenAiChatRequest {
    std::string model;
    std::vector<st::domain::ChatMessage> messages;
    bool stream{false};
    bool includeUsage{false};
    std::optional<double> temperature;
    std::optional<double> topP;
    std::optional<int> maxTokens;
};

struct OpenAiError {
    int httpStatus{400};
    std::string type{"invalid_request_error"};
    std::string param;
    std::string code;
    std::string message;
};

using OpenAiParseResult = std::variant<OpenAiChatRequest, OpenAiError>;

// §10.3 Strict validation & normalization for POST /v1/chat/completions.
[[nodiscard]] OpenAiParseResult parse_and_validate_chat_request(
    std::string_view jsonBody,
    std::string_view expectedModelId);

[[nodiscard]] std::string format_openai_error_json(const OpenAiError& err);

[[nodiscard]] std::string format_models_list_json(
    const std::optional<std::string>& activeModelId,
    int64_t createdEpochSec = 1797379200);

[[nodiscard]] std::string format_model_item_json(
    std::string_view modelId,
    int64_t createdEpochSec = 1797379200);

[[nodiscard]] std::string format_chat_completion_json(
    std::string_view id,
    int64_t createdEpochSec,
    std::string_view model,
    const st::domain::TranslationResult& result);

[[nodiscard]] std::string format_chat_completion_chunk_json(
    std::string_view id,
    int64_t createdEpochSec,
    std::string_view model,
    std::optional<std::string_view> deltaRole,
    std::optional<std::string_view> deltaContent,
    std::optional<std::string_view> finishReason,
    std::optional<st::domain::TokenUsage> usage = std::nullopt);

}  // namespace st::translation
