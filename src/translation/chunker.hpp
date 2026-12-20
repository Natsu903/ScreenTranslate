#pragma once

#include "domain/error.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace st::translation {

struct ChunkConfig {
    int contextBudget{4096};
    int reservedOutputTokens{2048};
    int safetyMarginTokens{64};
    std::function<bool()> shouldCancel{};

    [[nodiscard]] constexpr int max_input_tokens() const noexcept {
        const int budget = contextBudget - reservedOutputTokens - safetyMarginTokens;
        return budget > 0 ? budget : 1;
    }
};

struct TextChunk {
    std::string leadingSeparator;
    std::string text;
    bool wasBisected{false};
};

using TokenCountFn = std::function<st::domain::Outcome<int>(std::string_view)>;

// §6.3 Splits text by paragraph -> sentence -> UTF-8 codepoint boundary bisection,
// preserving blank lines, order, and placeholders (%%, {{name}}, %s).
[[nodiscard]] st::domain::Outcome<std::vector<TextChunk>> chunk_text(
    std::string_view text,
    const TokenCountFn& countTokens,
    const ChunkConfig& config = {});

// Splits a single truncated chunk in half at a sentence or UTF-8 codepoint boundary.
[[nodiscard]] std::vector<TextChunk> split_truncated_chunk(std::string_view chunkText);

// Reassembles translated chunks using original leading separators.
[[nodiscard]] std::string reassemble_chunks(
    const std::vector<TextChunk>& chunks,
    const std::vector<std::string>& translatedParts);

// Estimates token count heuristically when no live tokenizer is available.
[[nodiscard]] int estimate_tokens_fallback(std::string_view text) noexcept;

}  // namespace st::translation
