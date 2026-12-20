#pragma once

#include "application/model_manager.hpp"
#include "domain/clock.hpp"
#include "domain/ocr.hpp"
#include "domain/settings.hpp"

#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <unordered_map>

namespace st::application {

struct OcrOutcome {
    st::domain::OcrResult result;
    bool stale{false};  // a newer generation was started; do not display
    // Non-zero when a model preload credential is still held; the caller must call
    // OcrManager::release_preload(token, consumed) after enqueuing (or abandoning) the translation.
    uint64_t preloadToken{0};
};

class OcrManager {
public:
    OcrManager(
        std::shared_ptr<st::domain::IOcrEngine> engine,
        std::shared_ptr<ModelManager> modelManager,
        std::shared_ptr<st::domain::IClock> clock,
        st::domain::Settings settings);

    ~OcrManager();

    OcrManager(const OcrManager&) = delete;
    OcrManager& operator=(const OcrManager&) = delete;

    void update_settings(const st::domain::Settings& settings);

    // Blocking; run on a worker thread. Implements §8.4: acquires a cancelable model preload credential
    // once text boxes are detected, and revokes it on empty result, error or cancellation.
    [[nodiscard]] st::domain::Outcome<OcrOutcome> recognize(
        uint64_t generation,
        const st::domain::CapturedRegion& region,
        std::stop_token stopToken);

    void release_preload(uint64_t token, bool consumed);

    // Starts a new generation, invalidating older ones.
    [[nodiscard]] uint64_t next_generation();

    // Recoverable power suspend/resume (does not permanently mark shuttingDown_).
    void suspend();
    void resume();

    void shutdown();

private:
    void on_job_finished_locked();
    void schedule_idle_shutdown_locked();
    void cancel_idle_timer_locked();

    std::shared_ptr<st::domain::IOcrEngine> engine_;
    std::shared_ptr<ModelManager> modelManager_;
    std::shared_ptr<st::domain::IClock> clock_;

    std::mutex mutex_;
    st::domain::Settings settings_;
    uint64_t latestGeneration_{0};
    uint64_t nextJobId_{1};
    int activeJobs_{0};
    bool suspended_{false};
    bool shuttingDown_{false};
    std::unordered_map<uint64_t, std::shared_ptr<std::stop_source>> activeStops_;
    uint64_t idleTimerGeneration_{0};
    std::shared_ptr<st::domain::ITimer> idleTimer_;
};

}  // namespace st::application
