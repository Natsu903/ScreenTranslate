#include "application/translation_coordinator.hpp"

#include "translation/chunker.hpp"
#include "translation/prompt_builder.hpp"

#include <utility>

namespace st::application {

using namespace st::domain;

namespace {

class CoalescingResultSink final : public IResultSink {
public:
    CoalescingResultSink(
        std::shared_ptr<IResultSink> inner,
        std::shared_ptr<IClock> clock,
        std::function<void(const TranslationResult&)> onSuccess,
        std::function<void()> onCleanup)
        : inner_(std::move(inner)),
          clock_(std::move(clock)),
          onSuccess_(std::move(onSuccess)),
          onCleanup_(std::move(onCleanup)) {}

    void on_queued(std::string_view requestId, uint64_t generation) override {
        if (inner_) inner_->on_queued(requestId, generation);
    }

    void on_loading(std::string_view requestId, uint64_t generation) override {
        if (inner_) inner_->on_loading(requestId, generation);
    }

    void on_delta(std::string_view requestId, uint64_t generation, std::string_view delta) override {
        std::string toFlush;
        {
            std::lock_guard lock(mutex_);
            pendingDelta_.append(delta);
            const auto now = clock_->now();
            if (lastFlush_ == SteadyTimePoint{} ||
                (now - lastFlush_) >= std::chrono::milliseconds(20)) {
                toFlush = std::move(pendingDelta_);
                pendingDelta_.clear();
                lastFlush_ = now;
            }
        }
        if (!toFlush.empty() && inner_) {
            inner_->on_delta(requestId, generation, toFlush);
        }
    }

    void on_done(std::string_view requestId, uint64_t generation, const TranslationResult& result) override {
        std::string leftover;
        {
            std::lock_guard lock(mutex_);
            leftover = std::move(pendingDelta_);
            pendingDelta_.clear();
        }
        if (!leftover.empty() && inner_) {
            inner_->on_delta(requestId, generation, leftover);
        }
        if (onSuccess_) {
            onSuccess_(result);
        }
        if (inner_) {
            inner_->on_done(requestId, generation, result);
        }
        if (onCleanup_) {
            onCleanup_();
        }
    }

    void on_failed(std::string_view requestId, uint64_t generation, const DomainError& error) override {
        if (inner_) {
            inner_->on_failed(requestId, generation, error);
        }
        if (onCleanup_) {
            onCleanup_();
        }
    }

private:
    std::shared_ptr<IResultSink> inner_;
    std::shared_ptr<IClock> clock_;
    std::function<void(const TranslationResult&)> onSuccess_;
    std::function<void()> onCleanup_;
    std::mutex mutex_;
    std::string pendingDelta_;
    SteadyTimePoint lastFlush_{};
};

}  // namespace

TranslationCoordinator::TranslationCoordinator(
    std::shared_ptr<ModelManager> modelManager,
    std::shared_ptr<IClock> clock,
    std::shared_ptr<ITokenCounter> tokenCounter)
    : modelManager_(std::move(modelManager)),
      clock_(std::move(clock)),
      tokenCounter_(std::move(tokenCounter)) {}

Outcome<void> TranslationCoordinator::submit_desktop(
    std::string requestId,
    RequestSource source,
    uint64_t generation,
    std::string sourceText,
    std::string targetLanguage,
    std::shared_ptr<IResultSink> sink,
    SteadyTimePoint deadline,
    bool splitRetranslate,
    std::string sourceLanguage,
    std::vector<TranslatedChunkRecord> priorChunks) {
    if (requestId.empty() || sourceText.empty()) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::InvalidArgument, "coordinator.validate", false, "Empty requestId or source text."});
    }
    if (source == RequestSource::LocalApi) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::InvalidArgument, "coordinator.validate", false, "Use submit_api for LocalApi requests."});
    }

    const auto status = modelManager_->status();
    const std::string normalized = st::translation::normalize_source_for_cache(sourceText);
    const std::string srcLang = st::translation::normalize_source_language(sourceLanguage);
    const std::string target = st::translation::normalize_target_language(targetLanguage);
    const st::translation::SamplingParams sampling;

    TranslationCacheKey cacheKey{
        normalized,
        target,
        status.activeSnapshot.modelId,
        status.activeSnapshot.configGeneration,
        sampling.version,
        srcLang,
    };

    uint64_t submitContentGen = 0;
    {
        std::lock_guard lock(mutex_);
        if (activeRequestIds_.contains(requestId)) {
            return Outcome<void>::ok();
        }
        if (auto cached = cache_.find(cacheKey)) {
            if (sink) {
                TranslationResult res;
                res.requestId = requestId;
                res.text = std::move(*cached);
                res.finishReason = "cache_hit";
                res.fromCache = true;
                sink->on_done(requestId, generation, res);
            }
            return Outcome<void>::ok();
        }
        submitContentGen = contentGeneration_;
        activeRequestIds_.insert(requestId);
    }

    TranslationRequest req;
    req.requestId = requestId;
    req.source = source;
    req.generation = generation;
    req.modelSnapshot = status.activeSnapshot;
    req.payload = st::translation::build_desktop_messages(sourceText, target, srcLang);
    req.rawSourceText = sourceText;
    req.sourceLanguage = srcLang;
    req.targetLanguage = target;
    req.stream = true;
    req.forceSplitRetranslate = splitRetranslate;
    req.deadline = deadline;
    req.priorChunks = std::move(priorChunks);

    auto wrappedSink = std::make_shared<CoalescingResultSink>(
        std::move(sink),
        clock_,
        [this, cacheKey, submitContentGen](const TranslationResult& result) {
            if (result.finishReason == "stop" && !result.text.empty()) {
                std::lock_guard lock(mutex_);
                if (contentGeneration_ == submitContentGen) {
                    cache_.put(cacheKey, result.text);
                }
            }
        },
        [this, requestId]() {
            std::lock_guard lock(mutex_);
            activeRequestIds_.erase(requestId);
        });

    auto enqueueRes = modelManager_->enqueue_translation(std::move(req), std::move(wrappedSink));
    if (!enqueueRes) {
        std::lock_guard lock(mutex_);
        activeRequestIds_.erase(requestId);
    }
    return enqueueRes;
}

Outcome<void> TranslationCoordinator::submit_api(
    TranslationRequest request,
    std::shared_ptr<IResultSink> sink) {
    if (request.requestId.empty()) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::InvalidArgument, "coordinator.validate", false, "Empty requestId."});
    }
    {
        std::lock_guard lock(mutex_);
        if (activeRequestIds_.contains(request.requestId)) {
            return Outcome<void>::ok();
        }
        activeRequestIds_.insert(request.requestId);
    }

    const std::string reqId = request.requestId;
    auto wrappedSink = std::make_shared<CoalescingResultSink>(
        std::move(sink),
        clock_,
        nullptr,
        [this, reqId]() {
            std::lock_guard lock(mutex_);
            activeRequestIds_.erase(reqId);
        });

    auto enqueueRes = modelManager_->enqueue_translation(std::move(request), std::move(wrappedSink));
    if (!enqueueRes) {
        std::lock_guard lock(mutex_);
        activeRequestIds_.erase(reqId);
    }
    return enqueueRes;
}

bool TranslationCoordinator::cancel(std::string_view requestId) {
    return modelManager_->cancel_request(requestId);
}

std::size_t TranslationCoordinator::cancel_by_source(RequestSource source) {
    return modelManager_->cancel_requests_by_source(source);
}

void TranslationCoordinator::clear_cache() {
    std::lock_guard lock(mutex_);
    ++contentGeneration_;
    cache_.clear();
}

std::uint64_t TranslationCoordinator::content_generation() const {
    std::lock_guard lock(mutex_);
    return contentGeneration_;
}

std::size_t TranslationCoordinator::cache_size() const {
    std::lock_guard lock(mutex_);
    return cache_.size();
}

}  // namespace st::application
