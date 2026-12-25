#pragma once

#include "domain/clock.hpp"
#include "domain/diagnostics.hpp"
#include "domain/error.hpp"
#include "domain/model.hpp"
#include "domain/settings.hpp"
#include "domain/translation.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>

namespace st::application {

struct ModelManagerStatus {
    st::domain::ModelState state{st::domain::ModelState::Unloaded};
    st::domain::ModelSnapshot activeSnapshot;
    bool holdLoaded{false};
    bool pauseAutoLoad{false};
    std::size_t queuedCount{0};
    std::size_t activeCount{0};
    st::domain::DomainError lastError;
    std::optional<int> idleRemainingSeconds;
    std::optional<int64_t> loadElapsedMs;
    std::optional<st::domain::ModelSnapshot> lastSuccessfulSnapshot;
    bool canRestorePreviousModel{false};
    bool hasPendingSwitch{false};
    std::optional<st::domain::ModelSnapshot> pendingSwitchSnapshot;
    bool drainForUnload{false};
};

class ModelManager {
public:
    static constexpr std::size_t kMaxQueueSize = 16;
    static constexpr std::size_t kMaxApiQueueSize = 12;

    using StateListener = std::function<void(const ModelManagerStatus&)>;

    ModelManager(
        std::shared_ptr<st::domain::IInferenceBackend> backend,
        std::shared_ptr<st::domain::IClock> clock,
        st::domain::Settings settings,
        st::domain::ModelSnapshot initialSnapshot = {},
        std::shared_ptr<st::domain::ITokenCounter> tokenCounter = nullptr);

    ~ModelManager();

    ModelManager(const ModelManager&) = delete;
    ModelManager& operator=(const ModelManager&) = delete;

    void set_state_listener(StateListener listener);

    [[nodiscard]] ModelManagerStatus status() const;
    [[nodiscard]] st::domain::ModelState state() const;

    // Manual controls (§5.2)
    [[nodiscard]] st::domain::Outcome<void> load_now();
    [[nodiscard]] st::domain::Outcome<void> unload_now(bool forceCancel = false);
    void unload_if_idle();
    void set_hold_loaded(bool hold);
    void set_pause_auto_load(bool paused);

    // Settings & safe model switching (§3.3, §5.3 #6)
    void update_settings(const st::domain::Settings& settings);
    [[nodiscard]] st::domain::Outcome<void> begin_model_switch(
        st::domain::ModelSnapshot newSnapshot,
        bool loadImmediatelyAfter = false);
    void cancel_pending_switch();
    [[nodiscard]] st::domain::Outcome<void> restore_last_successful_model(
        bool loadImmediatelyAfter = false);

    // Task submission & cancellation
    [[nodiscard]] st::domain::Outcome<void> enqueue_translation(
        st::domain::TranslationRequest request,
        std::shared_ptr<st::domain::IResultSink> sink);

    bool cancel_request(std::string_view requestId);
    std::size_t cancel_requests_by_source(st::domain::RequestSource source);

    // §8.4 cancelable preload credential (OCR text-detected -> start model in parallel).
    // Bypasses loadDelayMilliseconds and suspends the idle timer while held.
    [[nodiscard]] st::domain::Outcome<uint64_t> acquire_preload();
    // consumed=true: the credential was handed to a real translation (enqueue it first).
    // consumed=false: revoke; an instance started only for this credential is stopped,
    // an existing instance keeps its original idle deadline.
    void release_preload(uint64_t token, bool consumed);

    void shutdown();

private:
    struct QueuedTask {
        st::domain::TranslationRequest request;
        std::shared_ptr<st::domain::IResultSink> sink;
        std::stop_source stopSource;
        bool cancelled{false};
    };

    void worker_loop(std::stop_token stopToken);
    std::optional<QueuedTask> pop_next_task_locked();
    void schedule_idle_timer_locked();
    void cancel_idle_timer_locked();
    void schedule_load_delay_timer_locked();
    void cancel_load_delay_timer_locked();
    void schedule_deadline_timer_locked();
    void cancel_deadline_timer_locked();
    std::size_t expire_overdue_tasks_locked();
    [[nodiscard]] ModelManagerStatus build_status_locked() const;
    void notify_state_locked();
    void fail_all_queued_locked(const st::domain::DomainError& err);
    void finish_drain_or_stop_locked(std::unique_lock<std::mutex>& lock);

    std::shared_ptr<st::domain::IInferenceBackend> backend_;
    std::shared_ptr<st::domain::IClock> clock_;
    std::shared_ptr<st::domain::ITokenCounter> tokenCounter_;
    st::domain::Settings settings_;
    st::domain::ModelSnapshot activeSnapshot_;
    std::optional<st::domain::ModelSnapshot> lastSuccessfulSnapshot_;
    std::optional<st::domain::ModelSnapshot> pendingSwitchSnapshot_;
    bool pendingSwitchLoadAfter_{false};

    mutable std::mutex mutex_;
    std::condition_variable cv_;

    st::domain::ModelState state_{st::domain::ModelState::Unloaded};
    st::domain::DomainError lastError_;
    bool holdLoaded_{false};
    bool pauseAutoLoad_{false};
    bool manualLoadRequested_{false};
    bool forceCancelRequested_{false};
    bool drainForUnload_{false};
    bool shuttingDown_{false};
    std::set<uint64_t> preloadTokens_;
    uint64_t nextPreloadToken_{1};
    bool startedByPreload_{false};

    uint64_t loadGeneration_{0};
    uint64_t idleTimerGeneration_{0};
    uint64_t loadDelayGeneration_{0};
    uint64_t deadlineTimerGeneration_{0};
    std::shared_ptr<st::domain::ITimer> idleTimer_;
    std::shared_ptr<st::domain::ITimer> loadDelayTimer_;
    std::shared_ptr<st::domain::ITimer> deadlineTimer_;

    st::domain::SteadyTimePoint loadStartedAt_{};
    st::domain::SteadyTimePoint lastCompletedAt_{};
    st::domain::SteadyTimePoint idleDeadline_{};
    st::domain::SteadyTimePoint lastFailedAt_{};
    bool hasFailedBefore_{false};

    std::deque<QueuedTask> queue_;
    std::size_t activeLeaseCount_{0};
    std::string activeRequestId_;
    std::optional<st::domain::RequestSource> activeRequestSource_;
    std::stop_source* activeStopSource_{nullptr};
    int consecutiveInteractive_{0};

    StateListener stateListener_;
    std::jthread worker_;
};

}  // namespace st::application
