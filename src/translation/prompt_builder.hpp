#pragma once

#include "domain/translation.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace st::translation {

struct SamplingParams {
    double temperature{0.2};
    double topP{0.6};
    int topK{20};
    double repeatPenalty{1.05};
    int maxTokens{2048};
    uint32_t version{1};
};

// Normalizes source language labels ("" / "auto" -> "自动检测").
[[nodiscard]] std::string normalize_source_language(std::string_view sourceLanguage);

// Normalizes target language labels ("" / "auto" / "自动检测" -> "简体中文").
[[nodiscard]] std::string normalize_target_language(std::string_view targetLanguage);

// §6.2 Single user message wrapper for HY-MT3 desktop translation (no system message).
[[nodiscard]] std::string build_desktop_prompt(
    std::string_view sourceText,
    std::string_view targetLanguage,
    std::string_view sourceLanguage = "自动检测");

[[nodiscard]] std::vector<st::domain::ChatMessage> build_desktop_messages(
    std::string_view sourceText,
    std::string_view targetLanguage,
    std::string_view sourceLanguage = "自动检测");

// Normalizes CRLF -> LF and trims leading/trailing whitespace for cache key lookup.
[[nodiscard]] std::string normalize_source_for_cache(std::string_view text);

}  // namespace st::translation
