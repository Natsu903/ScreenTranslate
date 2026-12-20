#include "translation/openai_protocol.hpp"

#include <boost/json.hpp>

#include <cmath>

namespace st::translation {

namespace {

namespace json = boost::json;
using namespace st::domain;

OpenAiError make_err(
    int status,
    std::string type,
    std::string param,
    std::string code,
    std::string message) {
    return OpenAiError{status, std::move(type), std::move(param), std::move(code), std::move(message)};
}

std::optional<double> read_number(const json::value& v) {
    if (v.is_double()) return v.as_double();
    if (v.is_int64()) return static_cast<double>(v.as_int64());
    if (v.is_uint64()) return static_cast<double>(v.as_uint64());
    return std::nullopt;
}

std::optional<int> read_positive_int(const json::value& v) {
    if (v.is_int64()) {
        const auto n = v.as_int64();
        if (n > 0 && n <= 1048576) return static_cast<int>(n);
    } else if (v.is_uint64()) {
        const auto n = v.as_uint64();
        if (n > 0 && n <= 1048576) return static_cast<int>(n);
    }
    return std::nullopt;
}

}  // namespace

OpenAiParseResult parse_and_validate_chat_request(
    std::string_view jsonBody,
    std::string_view expectedModelId) {
    boost::system::error_code ec;
    json::value parsed = json::parse(jsonBody, ec);
    if (ec || !parsed.is_object()) {
        return make_err(400, "invalid_request_error", "", "invalid_json", "Request body must be valid JSON object.");
    }
    const auto& obj = parsed.as_object();

    // Unsupported fields per §10.3
    for (std::string_view unsupported : {"tools", "tool_choice", "functions", "function_call", "audio"}) {
        if (const auto* uv = obj.if_contains(unsupported); uv && !uv->is_null()) {
            return make_err(
                400,
                "invalid_request_error",
                std::string(unsupported),
                "unsupported_parameter",
                "Unsupported parameter: " + std::string(unsupported));
        }
    }
    if (const auto* rf = obj.if_contains("response_format"); rf && !rf->is_null()) {
        bool validTextFormat = false;
        if (rf->is_object()) {
            if (const auto* t = rf->as_object().if_contains("type"); t && t->is_string() && t->as_string() == "text") {
                validTextFormat = true;
            }
        }
        if (!validTextFormat) {
            return make_err(
                400,
                "invalid_request_error",
                "response_format",
                "unsupported_parameter",
                "Only text response_format is supported.");
        }
    }
    if (const auto* nVal = obj.if_contains("n")) {
        auto nInt = read_positive_int(*nVal);
        if (!nInt || *nInt != 1) {
            return make_err(400, "invalid_request_error", "n", "unsupported_parameter", "Only n=1 is supported.");
        }
    }

    // Model check
    const auto* modelVal = obj.if_contains("model");
    if (!modelVal || !modelVal->is_string() || modelVal->as_string().empty()) {
        return make_err(400, "invalid_request_error", "model", "missing_model", "Field 'model' is required.");
    }
    std::string reqModel(modelVal->as_string().c_str(), modelVal->as_string().size());
    if (expectedModelId.empty()) {
        return make_err(503, "server_error", "model", "model_not_configured", "No valid local model is configured.");
    }
    if (reqModel != expectedModelId) {
        return make_err(404, "invalid_request_error", "model", "model_not_found", "Requested model is not active.");
    }

    // Messages (1..64)
    const auto* msgsVal = obj.if_contains("messages");
    if (!msgsVal || !msgsVal->is_array()) {
        return make_err(400, "invalid_request_error", "messages", "invalid_messages", "Field 'messages' must be an array.");
    }
    const auto& msgsArr = msgsVal->as_array();
    if (msgsArr.empty() || msgsArr.size() > 64) {
        return make_err(
            400,
            "invalid_request_error",
            "messages",
            "invalid_messages_count",
            "Field 'messages' must contain between 1 and 64 messages.");
    }

    OpenAiChatRequest req;
    req.model = std::move(reqModel);
    bool hasUserText = false;

    for (const auto& item : msgsArr) {
        if (!item.is_object()) {
            return make_err(400, "invalid_request_error", "messages", "invalid_message", "Each message must be an object.");
        }
        const auto& mObj = item.as_object();
        const auto* roleVal = mObj.if_contains("role");
        if (!roleVal || !roleVal->is_string()) {
            return make_err(400, "invalid_request_error", "messages", "invalid_role", "Message 'role' must be a string.");
        }
        std::string role(roleVal->as_string().c_str(), roleVal->as_string().size());
        if (role != "system" && role != "user" && role != "assistant") {
            return make_err(
                400,
                "invalid_request_error",
                "messages",
                "unsupported_role",
                "Message role must be system, user, or assistant.");
        }

        const auto* contentVal = mObj.if_contains("content");
        if (!contentVal) {
            return make_err(400, "invalid_request_error", "messages", "missing_content", "Message 'content' is required.");
        }
        std::string content;
        if (contentVal->is_string()) {
            content.assign(contentVal->as_string().c_str(), contentVal->as_string().size());
        } else if (contentVal->is_array()) {
            for (const auto& part : contentVal->as_array()) {
                if (!part.is_object()) {
                    return make_err(
                        400, "invalid_request_error", "messages", "invalid_content_part", "Content part must be an object.");
                }
                const auto& pObj = part.as_object();
                const auto* pType = pObj.if_contains("type");
                if (!pType || !pType->is_string() || pType->as_string() != "text") {
                    return make_err(
                        400,
                        "invalid_request_error",
                        "messages",
                        "unsupported_content_type",
                        "Only type='text' content parts are supported.");
                }
                const auto* pText = pObj.if_contains("text");
                if (!pText || !pText->is_string()) {
                    return make_err(
                        400, "invalid_request_error", "messages", "invalid_content_part", "Text content part missing 'text'.");
                }
                content.append(pText->as_string().c_str(), pText->as_string().size());
            }
        } else {
            return make_err(
                400,
                "invalid_request_error",
                "messages",
                "invalid_content",
                "Message 'content' must be a string or text-part array.");
        }

        if (role == "user" && !content.empty()) {
            hasUserText = true;
        }
        req.messages.push_back(ChatMessage{std::move(role), std::move(content)});
    }

    if (!hasUserText) {
        return make_err(
            400,
            "invalid_request_error",
            "messages",
            "empty_user_message",
            "At least one non-empty user message is required.");
    }

    if (const auto* streamVal = obj.if_contains("stream")) {
        if (!streamVal->is_bool()) {
            return make_err(400, "invalid_request_error", "stream", "invalid_type", "Field 'stream' must be boolean.");
        }
        req.stream = streamVal->as_bool();
    }
    if (const auto* soVal = obj.if_contains("stream_options")) {
        if (!soVal->is_object()) {
            return make_err(400, "invalid_request_error", "stream_options", "invalid_type", "Invalid stream_options.");
        }
        if (const auto* iu = soVal->as_object().if_contains("include_usage")) {
            if (!iu->is_bool()) {
                return make_err(400, "invalid_request_error", "stream_options.include_usage", "invalid_type", "Must be boolean.");
            }
            req.includeUsage = iu->as_bool();
        }
    }

    if (const auto* tempVal = obj.if_contains("temperature")) {
        auto t = read_number(*tempVal);
        if (!t || !std::isfinite(*t) || *t < 0.0 || *t > 2.0) {
            return make_err(
                400, "invalid_request_error", "temperature", "invalid_range", "Field 'temperature' must be in [0, 2].");
        }
        req.temperature = *t;
    }

    if (const auto* topPVal = obj.if_contains("top_p")) {
        auto p = read_number(*topPVal);
        if (!p || !std::isfinite(*p) || *p <= 0.0 || *p > 1.0) {
            return make_err(
                400, "invalid_request_error", "top_p", "invalid_range", "Field 'top_p' must be in (0, 1].");
        }
        req.topP = *p;
    }

    std::optional<int> maxTokens;
    std::optional<int> maxCompletionTokens;
    if (const auto* mt = obj.if_contains("max_tokens")) {
        maxTokens = read_positive_int(*mt);
        if (!maxTokens) {
            return make_err(
                400, "invalid_request_error", "max_tokens", "invalid_range", "Field 'max_tokens' must be a positive integer.");
        }
    }
    if (const auto* mct = obj.if_contains("max_completion_tokens")) {
        maxCompletionTokens = read_positive_int(*mct);
        if (!maxCompletionTokens) {
            return make_err(
                400,
                "invalid_request_error",
                "max_completion_tokens",
                "invalid_range",
                "Field 'max_completion_tokens' must be a positive integer.");
        }
    }
    if (maxTokens && maxCompletionTokens && *maxTokens != *maxCompletionTokens) {
        return make_err(
            400,
            "invalid_request_error",
            "max_completion_tokens",
            "conflicting_parameters",
            "max_tokens and max_completion_tokens cannot have different values.");
    }
    req.maxTokens = maxTokens ? maxTokens : maxCompletionTokens;

    return req;
}

std::string format_openai_error_json(const OpenAiError& err) {
    json::object errObj;
    errObj["message"] = err.message;
    errObj["type"] = err.type;
    if (err.param.empty()) {
        errObj["param"] = nullptr;
    } else {
        errObj["param"] = err.param;
    }
    if (err.code.empty()) {
        errObj["code"] = nullptr;
    } else {
        errObj["code"] = err.code;
    }
    return json::serialize(json::object{{"error", std::move(errObj)}});
}

std::string format_models_list_json(
    const std::optional<std::string>& activeModelId,
    int64_t createdEpochSec) {
    json::array data;
    if (activeModelId && !activeModelId->empty()) {
        data.push_back(json::object{
            {"id", *activeModelId},
            {"object", "model"},
            {"created", createdEpochSec},
            {"owned_by", "local"},
        });
    }
    return json::serialize(json::object{
        {"object", "list"},
        {"data", std::move(data)},
    });
}

std::string format_model_item_json(std::string_view modelId, int64_t createdEpochSec) {
    return json::serialize(json::object{
        {"id", modelId},
        {"object", "model"},
        {"created", createdEpochSec},
        {"owned_by", "local"},
    });
}

std::string format_chat_completion_json(
    std::string_view id,
    int64_t createdEpochSec,
    std::string_view model,
    const TranslationResult& result) {
    const int promptTok = result.usage.promptTokens;
    const int compTok = result.usage.completionTokens;
    return json::serialize(json::object{
        {"id", id},
        {"object", "chat.completion"},
        {"created", createdEpochSec},
        {"model", model},
        {"choices", json::array{
            json::object{
                {"index", 0},
                {"message", json::object{
                    {"role", "assistant"},
                    {"content", result.text},
                }},
                {"finish_reason", result.finishReason.empty() ? "stop" : result.finishReason},
            },
        }},
        {"usage", json::object{
            {"prompt_tokens", promptTok},
            {"completion_tokens", compTok},
            {"total_tokens", promptTok + compTok},
        }},
    });
}

std::string format_chat_completion_chunk_json(
    std::string_view id,
    int64_t createdEpochSec,
    std::string_view model,
    std::optional<std::string_view> deltaRole,
    std::optional<std::string_view> deltaContent,
    std::optional<std::string_view> finishReason,
    std::optional<TokenUsage> usage) {
    json::object root;
    root["id"] = id;
    root["object"] = "chat.completion.chunk";
    root["created"] = createdEpochSec;
    root["model"] = model;

    if (usage && !deltaRole && !deltaContent && !finishReason) {
        root["choices"] = json::array{};
        root["usage"] = json::object{
            {"prompt_tokens", usage->promptTokens},
            {"completion_tokens", usage->completionTokens},
            {"total_tokens", usage->promptTokens + usage->completionTokens},
        };
    } else {
        json::object delta;
        if (deltaRole) {
            delta["role"] = *deltaRole;
        }
        if (deltaContent) {
            delta["content"] = *deltaContent;
        }
        json::object choice;
        choice["index"] = 0;
        choice["delta"] = std::move(delta);
        if (finishReason) {
            choice["finish_reason"] = *finishReason;
        } else {
            choice["finish_reason"] = nullptr;
        }
        root["choices"] = json::array{std::move(choice)};
    }
    return json::serialize(root);
}

}  // namespace st::translation
