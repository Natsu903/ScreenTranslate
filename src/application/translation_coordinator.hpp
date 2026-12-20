#pragma once

#include "application/model_manager.hpp"
#include "domain/translation.hpp"
#include "domain/translation_cache.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

namespace st::application {

class TranslationCoordinator {
public:
    TranslationCoordinator(
        std::shared_ptr<ModelManager> modelManager,
        std::shared_ptr<st::domain::IClock> clock,
        std::shared_ptr<st::domain::ITokenCounter> tokenCounter = nullptr);

    // Desktop submission: checks TranslationCache (never wakes model on hit),
    // deduplicates by requestId, wraps single user prompt, and coalesces deltas.
    [[nodiscard]] st::domain::Outcome<void> submit_desktop(
        std::string requestId,
        st::domain::RequestSource source,
        uint64_t generation,
        std::string sourceText,
        std::string targetLanguage,
        std::shared_ptr<st::domain::IResultSink> sink,
        st::domain::SteadyTimePoint deadline = {},
        bool splitRetranslate = false,
        std::string sourceLanguage = "自动检测",
        std::vector<st::domain::TranslatedChunkRecord> priorChunks = {});

    // External local API submission: bypasses desktop cache and prompt wrapping.
    [[nodiscard]] st::domain::Outcome<void> submit_api(
        st::domain::TranslationRequest request,
        std::shared_ptr<st::domain::IResultSink> sink);

    bool cancel(std::string_view requestId);
    std::size_t cancel_by_source(st::domain::RequestSource source);
    void clear_cache();
    [[nodiscard]] std::uint64_t content_generation() const;
    [[nodiscard]] std::size_t cache_size() const;

private:
    std::shared_ptr<ModelManager> modelManager_;
    std::shared_ptr<st::domain::IClock> clock_;
    std::shared_ptr<st::domain::ITokenCounter> tokenCounter_;

    mutable std::mutex mutex_;
    st::domain::TranslationCache cache_;
    std::uint64_t contentGeneration_{1};
    std::unordered_set<std::string> activeRequestIds_;
};

}  // namespace st::application
