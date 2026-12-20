#include "application/ocr_manager.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <vector>

namespace st::application {

using namespace st::domain;

namespace {

struct JobRegistrationGuard {
    std::mutex& mutex;
    std::unordered_map<uint64_t, std::shared_ptr<std::stop_source>>& activeStops;
    uint64_t jobId{0};
    int& activeJobs;
    std::function<void()> onFinishedLocked;

    ~JobRegistrationGuard() {
        std::lock_guard lock(mutex);
        activeStops.erase(jobId);
        --activeJobs;
        if (onFinishedLocked) {
            onFinishedLocked();
        }
    }
};

}  // namespace

OcrManager::OcrManager(
    std::shared_ptr<IOcrEngine> engine,
    std::shared_ptr<ModelManager> modelManager,
    std::shared_ptr<IClock> clock,
    Settings settings)
    : engine_(std::move(engine)),
      modelManager_(std::move(modelManager)),
      clock_(std::move(clock)),
      settings_(std::move(settings)) {
    sanitize_settings(settings_);
}

OcrManager::~OcrManager() {
    shutdown();
}

void OcrManager::update_settings(const Settings& settings) {
    std::lock_guard lock(mutex_);
    settings_ = settings;
    sanitize_settings(settings_);
}

uint64_t OcrManager::next_generation() {
    std::lock_guard lock(mutex_);
    return ++latestGeneration_;
}

Outcome<OcrOutcome> OcrManager::recognize(
    uint64_t generation,
    const CapturedRegion& region,
    std::stop_token stopToken) {
    bool preloadEnabled = false;
    uint64_t jobId = 0;
    auto jobStop = std::make_shared<std::stop_source>();
    {
        std::lock_guard lock(mutex_);
        if (shuttingDown_) {
            return Outcome<OcrOutcome>::fail(DomainError{ErrorCode::Cancelled, "ocr.run", false, "Shutting down."});
        }
        if (suspended_) {
            return Outcome<OcrOutcome>::fail(DomainError{ErrorCode::Cancelled, "ocr.run", true, "OCR suspended."});
        }
        // A running job keeps the worker alive; no idle shutdown while jobs are active.
        jobId = nextJobId_++;
        activeStops_.emplace(jobId, jobStop);
        ++activeJobs_;
        cancel_idle_timer_locked();
        latestGeneration_ = std::max(latestGeneration_, generation);
        preloadEnabled = settings_.screenshot.preloadDuringRecognition;
    }

    JobRegistrationGuard guard{mutex_, activeStops_, jobId, activeJobs_, [this]() {
        on_job_finished_locked();
    }};

    std::stop_callback callerStopForward(stopToken, [jobStop]() {
        jobStop->request_stop();
    });
    const std::stop_token effectiveStop = jobStop->get_token();

    std::atomic<uint64_t> token{0};
    auto revoke = [&]() {
        const uint64_t t = token.exchange(0, std::memory_order_acq_rel);
        if (t != 0 && modelManager_) {
            modelManager_->release_preload(t, false);
        }
    };

    const auto onDetected = [&](std::size_t boxCount) {
        if (!preloadEnabled || boxCount == 0 || token.load(std::memory_order_acquire) != 0 ||
            effectiveStop.stop_requested() || !modelManager_) {
            return;
        }
        if (auto acquired = modelManager_->acquire_preload()) {
            const uint64_t acquiredToken = acquired.value();
            uint64_t expected = 0;
            if (!token.compare_exchange_strong(expected, acquiredToken, std::memory_order_acq_rel)) {
                modelManager_->release_preload(acquiredToken, false);
                return;
            }
            if (effectiveStop.stop_requested()) {
                revoke();
            }
        }
        // Paused / failed model: OCR text is still delivered, translation reports the model error.
    };

    OcrRequest req;
    req.generation = generation;
    req.region = &region;
    req.stopToken = effectiveStop;
    Outcome<OcrResult> res = engine_
        ? engine_->recognize(req, onDetected)
        : Outcome<OcrResult>::fail(DomainError{ErrorCode::OcrModelMissing, "ocr.run", false, "No OCR engine."});

    if (!res) {
        revoke();
        return Outcome<OcrOutcome>::fail(res.error());
    }
    if (effectiveStop.stop_requested()) {
        revoke();
        return Outcome<OcrOutcome>::fail(DomainError{ErrorCode::Cancelled, "ocr.run", false, "OCR cancelled."});
    }

    OcrOutcome out;
    out.result = std::move(res).value();
    if (out.result.joined_text().empty()) {
        // Boxes detected but no usable text: revoke immediately so a model started only for this stops.
        revoke();
    }
    {
        std::lock_guard lock(mutex_);
        out.stale = suspended_ || shuttingDown_ || generation < latestGeneration_;
    }
    if (out.stale) {
        revoke();
    }
    out.preloadToken = token.exchange(0, std::memory_order_acq_rel);
    return Outcome<OcrOutcome>::ok(std::move(out));
}

void OcrManager::release_preload(uint64_t token, bool consumed) {
    if (token != 0 && modelManager_) {
        modelManager_->release_preload(token, consumed);
    }
}

void OcrManager::suspend() {
    std::vector<std::shared_ptr<std::stop_source>> toStop;
    {
        std::lock_guard lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        suspended_ = true;
        ++latestGeneration_;
        cancel_idle_timer_locked();
        toStop.reserve(activeStops_.size());
        for (const auto& [_, src] : activeStops_) {
            if (src) {
                toStop.push_back(src);
            }
        }
    }
    for (const auto& src : toStop) {
        src->request_stop();
    }
    if (engine_) {
        engine_->shutdown();
    }
}

void OcrManager::resume() {
    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return;
    }
    suspended_ = false;
}

void OcrManager::shutdown() {
    std::vector<std::shared_ptr<std::stop_source>> toStop;
    {
        std::lock_guard lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        shuttingDown_ = true;
        cancel_idle_timer_locked();
        toStop.reserve(activeStops_.size());
        for (const auto& [_, src] : activeStops_) {
            if (src) {
                toStop.push_back(src);
            }
        }
    }
    for (const auto& src : toStop) {
        src->request_stop();
    }
    if (engine_) {
        engine_->shutdown();
    }
}

void OcrManager::on_job_finished_locked() {
    if (activeJobs_ > 0 || shuttingDown_ || suspended_) {
        return;
    }
    const int idleSeconds = settings_.screenshot.ocrIdleSeconds;
    if (idleSeconds <= 0) {
        // 0 means release immediately (engine call outside of timer machinery; engine is idempotent).
        cancel_idle_timer_locked();
        if (engine_) {
            engine_->shutdown();
        }
        return;
    }
    schedule_idle_shutdown_locked();
}

void OcrManager::schedule_idle_shutdown_locked() {
    cancel_idle_timer_locked();
    const uint64_t gen = ++idleTimerGeneration_;
    idleTimer_ = clock_->schedule_after(std::chrono::seconds(settings_.screenshot.ocrIdleSeconds), [this, gen]() {
        {
            std::lock_guard lock(mutex_);
            if (shuttingDown_ || suspended_ || gen != idleTimerGeneration_ || activeJobs_ != 0) {
                return;
            }
        }
        if (engine_) {
            engine_->shutdown();
        }
    });
}

void OcrManager::cancel_idle_timer_locked() {
    ++idleTimerGeneration_;
    if (idleTimer_) {
        idleTimer_->cancel();
        idleTimer_.reset();
    }
}

}  // namespace st::application
