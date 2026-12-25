#include "application/model_manager.hpp"
#include "domain/logger.hpp"
#include "translation/chunker.hpp"
#include "translation/prompt_builder.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace st::application {

using namespace st::domain;

namespace {

bool is_interactive_source(RequestSource src) noexcept {
    return src == RequestSource::MainWindow ||
           src == RequestSource::DragSelection ||
           src == RequestSource::ScreenshotOcr;
}

bool has_non_empty_payload(const TranslationPayload& payload) noexcept {
    if (const auto* text = std::get_if<std::string>(&payload)) {
        return !text->empty();
    }
    if (const auto* msgs = std::get_if<std::vector<ChatMessage>>(&payload)) {
        return !msgs->empty();
    }
    return false;
}

bool same_model_identity(const ModelSnapshot& a, const ModelSnapshot& b) noexcept {
    return a.locationMode == b.locationMode &&
           a.resolvedDirectory == b.resolvedDirectory &&
           a.fileName == b.fileName;
}

}  // namespace

ModelManager::ModelManager(
    std::shared_ptr<IInferenceBackend> backend,
    std::shared_ptr<IClock> clock,
    Settings settings,
    ModelSnapshot initialSnapshot,
    std::shared_ptr<ITokenCounter> tokenCounter)
    : backend_(std::move(backend)),
      clock_(std::move(clock)),
      tokenCounter_(std::move(tokenCounter)),
      settings_(std::move(settings)),
      activeSnapshot_(std::move(initialSnapshot)) {
    sanitize_settings(settings_);
    worker_ = std::jthread([this](std::stop_token st) { worker_loop(st); });
}

ModelManager::~ModelManager() {
    shutdown();
}

void ModelManager::set_state_listener(StateListener listener) {
    std::lock_guard lock(mutex_);
    stateListener_ = std::move(listener);
}

ModelManagerStatus ModelManager::build_status_locked() const {
    std::optional<int> idleRemaining;
    if (state_ == ModelState::Ready && !holdLoaded_ && preloadTokens_.empty() &&
        idleDeadline_ != SteadyTimePoint{}) {
        const auto now = clock_->now();
        if (idleDeadline_ > now) {
            idleRemaining = static_cast<int>(
                std::chrono::duration_cast<std::chrono::seconds>(idleDeadline_ - now).count());
        } else {
            idleRemaining = 0;
        }
    }
    std::optional<int64_t> loadElapsed;
    if (state_ == ModelState::Loading && loadStartedAt_ != SteadyTimePoint{}) {
        loadElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                          clock_->now() - loadStartedAt_)
                          .count();
    }
    const bool canRestore = lastSuccessfulSnapshot_.has_value() &&
                            !lastSuccessfulSnapshot_->fileName.empty() &&
                            !same_model_identity(*lastSuccessfulSnapshot_, activeSnapshot_);
    return ModelManagerStatus{
        state_,
        activeSnapshot_,
        holdLoaded_,
        pauseAutoLoad_,
        queue_.size(),
        activeLeaseCount_,
        lastError_,
        idleRemaining,
        loadElapsed,
        lastSuccessfulSnapshot_,
        canRestore,
        pendingSwitchSnapshot_.has_value(),
        pendingSwitchSnapshot_,
        drainForUnload_,
    };
}

ModelManagerStatus ModelManager::status() const {
    std::lock_guard lock(mutex_);
    return build_status_locked();
}

ModelState ModelManager::state() const {
    std::lock_guard lock(mutex_);
    return state_;
}

Outcome<void> ModelManager::load_now() {
    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return Outcome<void>::fail(DomainError{ErrorCode::Cancelled, "model.load", false, "Shutting down."});
    }
    if (state_ == ModelState::Ready || state_ == ModelState::Busy || state_ == ModelState::Loading) {
        return Outcome<void>::ok();
    }
    if (state_ == ModelState::Draining || state_ == ModelState::Stopping) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::Conflict, "model.load", true, "Model is currently stopping or draining."});
    }

    cancel_load_delay_timer_locked();
    cancel_idle_timer_locked();
    manualLoadRequested_ = true;
    lastError_ = DomainError{};
    loadStartedAt_ = clock_->now();
    state_ = ModelState::Loading;
    ++loadGeneration_;
    notify_state_locked();
    cv_.notify_all();
    return Outcome<void>::ok();
}

Outcome<void> ModelManager::unload_now(bool forceCancel) {
    bool shouldCancelStart = false;
    std::shared_ptr<IInferenceBackend> backendToCancel;
    {
        std::lock_guard lock(mutex_);
        holdLoaded_ = false;
        cancel_idle_timer_locked();

        if (state_ == ModelState::Unloaded) {
            cancel_load_delay_timer_locked();
            drainForUnload_ = false;
            if (backend_ && backend_->is_ready()) {
                state_ = ModelState::Stopping;
                notify_state_locked();
                cv_.notify_all();
            }
            return Outcome<void>::ok();
        }
        if (state_ == ModelState::Failed) {
            cancel_load_delay_timer_locked();
            drainForUnload_ = false;
            lastError_ = DomainError{};
            st::domain::log_audit("model", forceCancel ? "force_unload" : "manual_unload",
                                  "Unloading model from failed state");
            state_ = ModelState::Stopping;
            notify_state_locked();
            cv_.notify_all();
            return Outcome<void>::ok();
        }
        if (state_ == ModelState::Pending) {
            if (forceCancel || queue_.empty()) {
                cancel_load_delay_timer_locked();
                drainForUnload_ = false;
                if (forceCancel) {
                    st::domain::log_audit("model", "force_unload",
                                          "Force cancelling pending tasks and unloading model");
                    fail_all_queued_locked(DomainError{
                        ErrorCode::Cancelled, "model.unload", false, "Cancelled by user."});
                } else {
                    st::domain::log_audit("model", "manual_unload",
                                          "Unloading pending model with empty queue");
                }
                state_ = ModelState::Unloaded;
            } else {
                st::domain::log_audit("model", "manual_unload",
                                      "Draining pending tasks before unloading model");
                // Keep the load delay timer alive so queued tasks finish before unloading.
                drainForUnload_ = true;
            }
            notify_state_locked();
            cv_.notify_all();
            return Outcome<void>::ok();
        }

        cancel_load_delay_timer_locked();
        st::domain::log_audit("model", forceCancel ? "force_unload" : "manual_unload",
                              forceCancel ? "Force cancelling active tasks and unloading model"
                                          : "Unloading model");
        manualLoadRequested_ = false;

        if (state_ == ModelState::Loading) {
            if (forceCancel || queue_.empty()) {
                forceCancelRequested_ = true;
                drainForUnload_ = false;
                if (forceCancel) {
                    fail_all_queued_locked(DomainError{
                        ErrorCode::Cancelled, "model.unload", false, "Cancelled by user."});
                }
                ++loadGeneration_;
                state_ = ModelState::Stopping;
                shouldCancelStart = true;
                backendToCancel = backend_;
            } else {
                drainForUnload_ = true;
                state_ = ModelState::Draining;
            }
        } else {
            if (forceCancel) {
                forceCancelRequested_ = true;
                drainForUnload_ = false;
                if (activeStopSource_ != nullptr) {
                    activeStopSource_->request_stop();
                }
                fail_all_queued_locked(DomainError{
                    ErrorCode::Cancelled, "model.unload", false, "Cancelled by user."});
                if (state_ == ModelState::Draining && activeLeaseCount_ == 0) {
                    shouldCancelStart = true;
                    backendToCancel = backend_;
                }
            } else {
                drainForUnload_ = true;
            }

            if (state_ == ModelState::Ready) {
                state_ = ModelState::Stopping;
            } else if (state_ == ModelState::Busy || state_ == ModelState::Draining) {
                state_ = forceCancel ? ModelState::Stopping : ModelState::Draining;
            }
        }
        notify_state_locked();
        cv_.notify_all();
    }

    if (shouldCancelStart && backendToCancel) {
        backendToCancel->cancel_start();
    }
    return Outcome<void>::ok();
}

void ModelManager::unload_if_idle() {
    std::lock_guard lock(mutex_);
    if (shuttingDown_ || holdLoaded_ || !preloadTokens_.empty() || !queue_.empty() ||
        activeLeaseCount_ > 0 || pendingSwitchSnapshot_.has_value()) {
        return;
    }
    if (state_ == ModelState::Ready) {
        cancel_idle_timer_locked();
        st::domain::log_info("model", "hide_unload",
                             "Unloading idle model (window hidden to tray)");
        state_ = ModelState::Stopping;
        notify_state_locked();
        cv_.notify_all();
    } else if (state_ == ModelState::Failed) {
        cancel_load_delay_timer_locked();
        cancel_idle_timer_locked();
        drainForUnload_ = false;
        lastError_ = DomainError{};
        state_ = ModelState::Stopping;
        notify_state_locked();
        cv_.notify_all();
    }
}

void ModelManager::set_hold_loaded(bool hold) {
    std::lock_guard lock(mutex_);
    holdLoaded_ = hold;
    if (holdLoaded_) {
        cancel_idle_timer_locked();
    } else if (state_ == ModelState::Ready && queue_.empty() && activeLeaseCount_ == 0) {
        lastCompletedAt_ = clock_->now();
        schedule_idle_timer_locked();
    }
    notify_state_locked();
}

void ModelManager::set_pause_auto_load(bool paused) {
    std::lock_guard lock(mutex_);
    pauseAutoLoad_ = paused;
    notify_state_locked();
}

void ModelManager::update_settings(const Settings& settings) {
    std::lock_guard lock(mutex_);
    settings_ = settings;
    sanitize_settings(settings_);

    if (state_ == ModelState::Ready && !holdLoaded_ && preloadTokens_.empty() && queue_.empty() &&
        activeLeaseCount_ == 0) {
        const auto now = clock_->now();
        const auto newDeadline = lastCompletedAt_ + std::chrono::seconds(settings_.model.idleUnloadSeconds);
        cancel_idle_timer_locked();
        if (now >= newDeadline) {
            state_ = ModelState::Stopping;
            notify_state_locked();
            cv_.notify_all();
        } else {
            idleDeadline_ = newDeadline;
            const uint64_t tGen = ++idleTimerGeneration_;
            const uint64_t lGen = loadGeneration_;
            idleTimer_ = clock_->schedule_after(newDeadline - now, [this, tGen, lGen]() {
                std::lock_guard cbLock(mutex_);
                if (shuttingDown_ || tGen != idleTimerGeneration_ || lGen != loadGeneration_) {
                    return;
                }
                if (state_ != ModelState::Ready || !queue_.empty() || activeLeaseCount_ != 0 || holdLoaded_ ||
                    !preloadTokens_.empty()) {
                    return;
                }
                if (clock_->now() < idleDeadline_) {
                    return;
                }
                state_ = ModelState::Stopping;
                notify_state_locked();
                cv_.notify_all();
            });
        }
    }
}

Outcome<void> ModelManager::begin_model_switch(ModelSnapshot newSnapshot, bool loadImmediatelyAfter) {
    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return Outcome<void>::fail(DomainError{ErrorCode::Cancelled, "model.switch", false, "Shutting down."});
    }

    if ((state_ == ModelState::Unloaded || state_ == ModelState::Failed || state_ == ModelState::Pending) &&
        queue_.empty()) {
        cancel_load_delay_timer_locked();
        pendingSwitchSnapshot_.reset();
        pendingSwitchLoadAfter_ = false;
        drainForUnload_ = false;
        newSnapshot.configGeneration = activeSnapshot_.configGeneration + 1;
        activeSnapshot_ = std::move(newSnapshot);
        lastError_ = DomainError{};
        state_ = ModelState::Unloaded;
        if (loadImmediatelyAfter) {
            manualLoadRequested_ = true;
            loadStartedAt_ = clock_->now();
            state_ = ModelState::Loading;
            ++loadGeneration_;
        }
        notify_state_locked();
        cv_.notify_all();
        return Outcome<void>::ok();
    }

    // Do NOT bump configGeneration until the snapshot is actually committed into activeSnapshot_.
    pendingSwitchSnapshot_ = std::move(newSnapshot);
    pendingSwitchLoadAfter_ = loadImmediatelyAfter;
    cancel_idle_timer_locked();
    if (state_ == ModelState::Ready) {
        state_ = ModelState::Stopping;
    } else if (state_ == ModelState::Busy || state_ == ModelState::Loading) {
        state_ = ModelState::Draining;
    }
    // Note: in ModelState::Pending with non-empty queue_, keep loadDelayTimer_ alive so
    // queued tasks load on the original model, drain, and then switch to pendingSwitchSnapshot_.
    notify_state_locked();
    cv_.notify_all();
    return Outcome<void>::ok();
}

void ModelManager::cancel_pending_switch() {
    std::lock_guard lock(mutex_);
    pendingSwitchSnapshot_.reset();
    pendingSwitchLoadAfter_ = false;
    if (state_ == ModelState::Draining && !drainForUnload_ && !forceCancelRequested_) {
        if (activeLeaseCount_ > 0 || !queue_.empty()) {
            state_ = ModelState::Busy;
        } else if (backend_ && backend_->is_ready()) {
            state_ = ModelState::Ready;
            lastCompletedAt_ = clock_->now();
            schedule_idle_timer_locked();
        } else {
            state_ = ModelState::Unloaded;
        }
    }
    notify_state_locked();
    cv_.notify_all();
}

Outcome<void> ModelManager::restore_last_successful_model(bool loadImmediatelyAfter) {
    std::optional<ModelSnapshot> prev;
    {
        std::lock_guard lock(mutex_);
        prev = lastSuccessfulSnapshot_;
    }
    if (!prev.has_value() || prev->fileName.empty()) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::ModelNotFound, "model.restore", false,
            "No previous verified working model snapshot is available."});
    }
    return begin_model_switch(*prev, loadImmediatelyAfter);
}

Outcome<void> ModelManager::enqueue_translation(
    TranslationRequest request,
    std::shared_ptr<IResultSink> sink) {
    if (!has_non_empty_payload(request.payload)) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::InvalidArgument, "queue.validate", false, "Translation input is empty."});
    }

    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return Outcome<void>::fail(DomainError{ErrorCode::Cancelled, "queue.enqueue", false, "Shutting down."});
    }
    if (state_ == ModelState::Draining || state_ == ModelState::Stopping ||
        drainForUnload_ || pendingSwitchSnapshot_.has_value()) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::Conflict, "queue.enqueue", true, "Model is currently unloading or switching."});
    }
    if (pauseAutoLoad_ && (state_ == ModelState::Unloaded || state_ == ModelState::Pending)) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::ModelPaused, "queue.enqueue", true, "Auto-load is paused. Load model manually to continue."});
    }
    if (state_ == ModelState::Failed && hasFailedBefore_) {
        const auto cooldown = lastFailedAt_ + std::chrono::seconds(5);
        if (clock_->now() < cooldown) {
            return Outcome<void>::fail(lastError_.is_error()
                ? lastError_
                : DomainError{ErrorCode::ModelLoadFailed, "queue.cooldown", true, "Model failed recently."});
        }
        state_ = ModelState::Unloaded;
    }

    if (request.source == RequestSource::HoverSelection) {
        std::erase_if(queue_, [](const QueuedTask& t) {
            return t.request.source == RequestSource::HoverSelection;
        });
    }

    if (queue_.size() >= kMaxQueueSize) {
        return Outcome<void>::fail(DomainError{
            ErrorCode::QueueFull, "queue.capacity", true, "Too many queued translation requests."});
    }
    if (request.source == RequestSource::LocalApi) {
        const std::size_t maxApi = std::min<std::size_t>(
            kMaxQueueSize,
            static_cast<std::size_t>(std::max(1, settings_.localApi.maxQueuedApiRequests)));
        const std::size_t apiCount = static_cast<std::size_t>(std::count_if(
            queue_.begin(), queue_.end(), [](const QueuedTask& t) {
                return t.request.source == RequestSource::LocalApi;
            }));
        if (apiCount >= maxApi) {
            return Outcome<void>::fail(DomainError{
                ErrorCode::QueueFull, "queue.api_capacity", true, "Too many queued API requests."});
        }
    }

    if (request.modelSnapshot.fileName.empty()) {
        request.modelSnapshot = activeSnapshot_;
    }
    startedByPreload_ = false;

    QueuedTask task;
    task.request = std::move(request);
    task.sink = std::move(sink);
    task.request.stopToken = task.stopSource.get_token();

    if (task.sink) {
        task.sink->on_queued(task.request.requestId, task.request.generation);
    }

    queue_.push_back(std::move(task));
    cancel_idle_timer_locked();
    schedule_deadline_timer_locked();

    if (state_ == ModelState::Unloaded) {
        if (settings_.model.loadDelayMilliseconds > 0) {
            state_ = ModelState::Pending;
            schedule_load_delay_timer_locked();
        } else {
            loadStartedAt_ = clock_->now();
            state_ = ModelState::Loading;
            ++loadGeneration_;
        }
    }

    notify_state_locked();
    cv_.notify_all();
    return Outcome<void>::ok();
}

bool ModelManager::cancel_request(std::string_view requestId) {
    std::lock_guard lock(mutex_);
    if (activeRequestId_ == requestId && activeStopSource_ != nullptr) {
        activeStopSource_->request_stop();
        return true;
    }
    for (auto it = queue_.begin(); it != queue_.end(); ++it) {
        if (it->request.requestId == requestId) {
            it->cancelled = true;
            it->stopSource.request_stop();
            auto sink = std::move(it->sink);
            const uint64_t gen = it->request.generation;
            queue_.erase(it);
            if (sink) {
                sink->on_failed(requestId, gen, DomainError{
                    ErrorCode::Cancelled, "queue.cancel", false, "Translation cancelled."});
            }
            schedule_deadline_timer_locked();
            if (state_ == ModelState::Pending && queue_.empty() && !manualLoadRequested_) {
                cancel_load_delay_timer_locked();
                drainForUnload_ = false;
                if (pendingSwitchSnapshot_) {
                    auto nextSnap = std::move(*pendingSwitchSnapshot_);
                    pendingSwitchSnapshot_.reset();
                    const bool loadAfter = pendingSwitchLoadAfter_;
                    pendingSwitchLoadAfter_ = false;
                    nextSnap.configGeneration = activeSnapshot_.configGeneration + 1;
                    activeSnapshot_ = std::move(nextSnap);
                    lastError_ = DomainError{};
                    if (loadAfter && !shuttingDown_) {
                        manualLoadRequested_ = true;
                        loadStartedAt_ = clock_->now();
                        state_ = ModelState::Loading;
                        ++loadGeneration_;
                        cv_.notify_all();
                    } else {
                        state_ = ModelState::Unloaded;
                    }
                } else {
                    state_ = ModelState::Unloaded;
                }
            }
            notify_state_locked();
            return true;
        }
    }
    return false;
}

std::size_t ModelManager::cancel_requests_by_source(RequestSource source) {
    std::lock_guard lock(mutex_);
    std::size_t cancelledCount = 0;

    if (activeRequestSource_.has_value() && *activeRequestSource_ == source &&
        activeStopSource_ != nullptr) {
        activeStopSource_->request_stop();
        ++cancelledCount;
    }

    for (auto it = queue_.begin(); it != queue_.end();) {
        if (it->request.source == source) {
            it->cancelled = true;
            it->stopSource.request_stop();
            auto sink = std::move(it->sink);
            const std::string reqId = it->request.requestId;
            const uint64_t gen = it->request.generation;
            it = queue_.erase(it);
            ++cancelledCount;
            if (sink) {
                sink->on_failed(reqId, gen, DomainError{
                    ErrorCode::Cancelled, "queue.cancel_source", false, "Translation cancelled."});
            }
        } else {
            ++it;
        }
    }

    if (cancelledCount > 0) {
        schedule_deadline_timer_locked();
        if (state_ == ModelState::Pending && queue_.empty() && !manualLoadRequested_) {
            cancel_load_delay_timer_locked();
            drainForUnload_ = false;
            state_ = ModelState::Unloaded;
        }
        notify_state_locked();
        cv_.notify_all();
    }
    return cancelledCount;
}

Outcome<uint64_t> ModelManager::acquire_preload() {
    std::lock_guard lock(mutex_);
    if (shuttingDown_) {
        return Outcome<uint64_t>::fail(DomainError{ErrorCode::Cancelled, "preload.acquire", false, "Shutting down."});
    }
    if (state_ == ModelState::Draining || state_ == ModelState::Stopping) {
        return Outcome<uint64_t>::fail(DomainError{
            ErrorCode::Conflict, "preload.acquire", true, "Model is currently unloading or switching."});
    }
    if (pauseAutoLoad_ && (state_ == ModelState::Unloaded || state_ == ModelState::Pending)) {
        return Outcome<uint64_t>::fail(DomainError{
            ErrorCode::ModelPaused, "preload.acquire", true, "Auto-load is paused."});
    }
    if (state_ == ModelState::Failed) {
        if (hasFailedBefore_ && clock_->now() < lastFailedAt_ + std::chrono::seconds(5)) {
            return Outcome<uint64_t>::fail(lastError_);
        }
        state_ = ModelState::Unloaded;
    }

    const uint64_t token = nextPreloadToken_++;
    preloadTokens_.insert(token);
    cancel_idle_timer_locked();
    if (state_ == ModelState::Unloaded || state_ == ModelState::Pending) {
        cancel_load_delay_timer_locked();
        startedByPreload_ = queue_.empty() && !manualLoadRequested_;
        state_ = ModelState::Loading;
        ++loadGeneration_;
    }
    notify_state_locked();
    cv_.notify_all();
    return Outcome<uint64_t>::ok(token);
}

void ModelManager::release_preload(uint64_t token, bool consumed) {
    std::shared_ptr<IInferenceBackend> backendToCancel;
    {
        std::lock_guard lock(mutex_);
        if (preloadTokens_.erase(token) == 0 || !preloadTokens_.empty()) {
            return;
        }
        if (consumed) {
            startedByPreload_ = false;
        }
        const bool idle = queue_.empty() && activeLeaseCount_ == 0 && !manualLoadRequested_ && !holdLoaded_;
        if (!consumed && startedByPreload_ && idle &&
            (state_ == ModelState::Loading || state_ == ModelState::Ready)) {
            startedByPreload_ = false;
            if (state_ == ModelState::Loading) {
                ++loadGeneration_;
                backendToCancel = backend_;
            }
            state_ = ModelState::Stopping;
            notify_state_locked();
            cv_.notify_all();
        } else if (state_ == ModelState::Ready && idle) {
            schedule_idle_timer_locked();
        }
    }
    if (backendToCancel) {
        backendToCancel->cancel_start();
    }
}

void ModelManager::shutdown() {
    std::shared_ptr<IInferenceBackend> backendToCancel;
    {
        std::lock_guard lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        shuttingDown_ = true;
        holdLoaded_ = false;
        cancel_idle_timer_locked();
        cancel_load_delay_timer_locked();
        cancel_deadline_timer_locked();
        if (activeStopSource_ != nullptr) {
            activeStopSource_->request_stop();
        }
        backendToCancel = backend_;
        fail_all_queued_locked(DomainError{
            ErrorCode::Cancelled, "model.shutdown", false, "Application shutting down."});
    }
    if (backendToCancel) {
        backendToCancel->cancel_start();
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    if (backendToCancel) {
        backendToCancel->stop();
    }
}

void ModelManager::worker_loop(std::stop_token stopToken) {
    std::unique_lock lock(mutex_);
    while (!stopToken.stop_requested()) {
        cv_.wait(lock, [&] {
            return shuttingDown_ ||
                   stopToken.stop_requested() ||
                   state_ == ModelState::Loading ||
                   state_ == ModelState::Stopping ||
                   (state_ == ModelState::Draining && activeLeaseCount_ == 0) ||
                   ((state_ == ModelState::Ready || state_ == ModelState::Busy) && !queue_.empty());
        });

        if (shuttingDown_ || stopToken.stop_requested()) {
            break;
        }

        if (state_ == ModelState::Stopping ||
            (state_ == ModelState::Draining && queue_.empty() && activeLeaseCount_ == 0)) {
            finish_drain_or_stop_locked(lock);
            continue;
        }

        if (state_ == ModelState::Loading) {
            const uint64_t myLoadGen = loadGeneration_;
            const auto snap = activeSnapshot_;
            const auto devMode = settings_.model.deviceMode;
            const auto timeout = std::chrono::seconds(settings_.model.startupTimeoutSeconds);

            // Notify waiting tasks
            for (auto& q : queue_) {
                if (q.sink) {
                    q.sink->on_loading(q.request.requestId, q.request.generation);
                }
            }

            lock.unlock();
            Outcome<void> startRes = backend_
                ? backend_->start(snap, devMode, timeout)
                : Outcome<void>::fail(DomainError{
                      ErrorCode::ModelLoadFailed, "model.start", false, "No inference backend."});
            lock.lock();

            if (shuttingDown_ || myLoadGen != loadGeneration_) {
                if (backend_) {
                    lock.unlock();
                    backend_->stop();
                    lock.lock();
                }
                continue;
            }

            if (!startRes) {
                lastError_ = startRes.error();
                lastFailedAt_ = clock_->now();
                hasFailedBefore_ = true;
                manualLoadRequested_ = false;
                drainForUnload_ = false;
                forceCancelRequested_ = false;
                st::domain::log_error("model", "load_failed", lastError_.safeMessage,
                                      std::string(to_string(lastError_.code)));
                fail_all_queued_locked(lastError_);
                if (pendingSwitchSnapshot_) {
                    auto nextSnap = std::move(*pendingSwitchSnapshot_);
                    pendingSwitchSnapshot_.reset();
                    const bool loadAfter = pendingSwitchLoadAfter_;
                    pendingSwitchLoadAfter_ = false;
                    nextSnap.configGeneration = activeSnapshot_.configGeneration + 1;
                    activeSnapshot_ = std::move(nextSnap);
                    if (loadAfter && !shuttingDown_) {
                        manualLoadRequested_ = true;
                        loadStartedAt_ = clock_->now();
                        state_ = ModelState::Loading;
                        ++loadGeneration_;
                    } else {
                        state_ = ModelState::Unloaded;
                    }
                } else {
                    state_ = ModelState::Failed;
                }
                notify_state_locked();
                continue;
            }

            st::domain::log_info("model", "load_ready",
                                 "Model loaded: " + snap.fileName);

            const bool wasManual = manualLoadRequested_;
            manualLoadRequested_ = false;
            hasFailedBefore_ = false;
            lastError_ = DomainError{};
            lastSuccessfulSnapshot_ = snap;
            if (forceCancelRequested_) {
                state_ = ModelState::Stopping;
                notify_state_locked();
                continue;
            }

            if (drainForUnload_ || pendingSwitchSnapshot_.has_value()) {
                if (!queue_.empty()) {
                    state_ = ModelState::Draining;
                    notify_state_locked();
                } else {
                    state_ = ModelState::Stopping;
                    notify_state_locked();
                    continue;
                }
            } else if (queue_.empty()) {
                if (startedByPreload_ && !wasManual && preloadTokens_.empty() && !holdLoaded_) {
                    // Preload was revoked while the backend was starting: nobody needs this instance.
                    startedByPreload_ = false;
                    state_ = ModelState::Stopping;
                    notify_state_locked();
                    continue;
                }
                state_ = ModelState::Ready;
                lastCompletedAt_ = clock_->now();
                schedule_idle_timer_locked();
                notify_state_locked();
                continue;
            } else {
                state_ = ModelState::Busy;
                notify_state_locked();
            }
        }

        if (state_ == ModelState::Ready || state_ == ModelState::Busy || state_ == ModelState::Draining) {
            auto nextOpt = pop_next_task_locked();
            if (!nextOpt) {
                if (state_ == ModelState::Draining || drainForUnload_ ||
                    pendingSwitchSnapshot_.has_value() || forceCancelRequested_) {
                    finish_drain_or_stop_locked(lock);
                } else if (state_ == ModelState::Busy) {
                    state_ = ModelState::Ready;
                    lastCompletedAt_ = clock_->now();
                    schedule_idle_timer_locked();
                    notify_state_locked();
                }
                continue;
            }

            state_ = (state_ == ModelState::Draining || drainForUnload_ ||
                      pendingSwitchSnapshot_.has_value())
                         ? ModelState::Draining
                         : ModelState::Busy;
            ++activeLeaseCount_;
            activeRequestId_ = nextOpt->request.requestId;
            activeRequestSource_ = nextOpt->request.source;
            activeStopSource_ = &nextOpt->stopSource;
            notify_state_locked();

            auto req = nextOpt->request;
            auto sink = nextOpt->sink;

            lock.unlock();
            Outcome<TranslationResult> res = Outcome<TranslationResult>::fail(DomainError{
                ErrorCode::ModelLoadFailed, "model.translate", false, "No inference backend."});
            if (req.deadline != SteadyTimePoint{} && clock_->now() > req.deadline) {
                res = Outcome<TranslationResult>::fail(DomainError{
                    ErrorCode::Timeout, "queue.deadline", true,
                    "Translation request timed out before inference started."});
            } else if (backend_) {
                if (req.source == RequestSource::LocalApi) {
                    if (tokenCounter_) {
                        if (const auto* msgs = std::get_if<std::vector<ChatMessage>>(&req.payload)) {
                            const auto tokRes = tokenCounter_->count_tokens(*msgs);
                            if (tokRes.has_value()) {
                                const int promptTok = tokRes.value();
                                constexpr int kContextLimit = 4096;
                                constexpr int kSafetyMargin = 64;
                                if (promptTok + kSafetyMargin >= kContextLimit) {
                                    res = Outcome<TranslationResult>::fail(DomainError{
                                        ErrorCode::InvalidArgument, "api.token_budget", false,
                                        "Input exceeds 4096 token context budget; please shorten text."});
                                } else {
                                    const int availOut = kContextLimit - kSafetyMargin - promptTok;
                                    if (req.maxTokens.has_value() && *req.maxTokens > availOut) {
                                        res = Outcome<TranslationResult>::fail(DomainError{
                                            ErrorCode::InvalidArgument, "api.token_budget", false,
                                            "Requested max_tokens exceeds remaining 4096 context budget."});
                                    } else {
                                        req.maxTokens = std::min(req.maxTokens.value_or(2048), availOut);
                                        res = backend_->translate(req, [&](std::string_view delta) {
                                            if (sink) sink->on_delta(req.requestId, req.generation, delta);
                                        });
                                    }
                                }
                            } else {
                                res = backend_->translate(req, [&](std::string_view delta) {
                                    if (sink) sink->on_delta(req.requestId, req.generation, delta);
                                });
                            }
                        }
                    } else {
                        res = backend_->translate(req, [&](std::string_view delta) {
                            if (sink) sink->on_delta(req.requestId, req.generation, delta);
                        });
                    }
                } else if (!req.rawSourceText.empty()) {
                    st::translation::ChunkConfig chunkCfg{4096, 2048, 64};
                    chunkCfg.shouldCancel = [&]() -> bool {
                        return req.stopToken.stop_requested() ||
                               (req.deadline != SteadyTimePoint{} && clock_->now() > req.deadline);
                    };

                    // Fast short-text path: UTF-8 byte length upper-bounds BPE token count, so
                    // texts well inside the input budget skip /apply-template + /tokenize round-trips.
                    const bool canUseFastPath =
                        !req.forceSplitRetranslate &&
                        (req.rawSourceText.size() + 128 <=
                         static_cast<std::size_t>(chunkCfg.max_input_tokens()));

                    if (canUseFastPath) {
                        res = backend_->translate(req, [&](std::string_view delta) {
                            if (sink) sink->on_delta(req.requestId, req.generation, delta);
                        });
                        if (res.has_value()) {
                            auto& val = res.value();
                            TranslatedChunkRecord rec;
                            rec.leadingSeparator = "";
                            rec.sourceText = req.rawSourceText;
                            rec.translatedText = val.text;
                            rec.finishReason = val.finishReason.empty() ? "stop" : val.finishReason;
                            rec.splitDepth = 0;
                            val.chunks.push_back(std::move(rec));
                        }
                    } else {
                        st::translation::TokenCountFn countFn = [&](std::string_view candidate) -> Outcome<int> {
                            if (tokenCounter_) {
                                auto msgs = st::translation::build_desktop_messages(
                                    candidate, req.targetLanguage, req.sourceLanguage);
                                return tokenCounter_->count_tokens(msgs);
                            }
                            return Outcome<int>::ok(
                                st::translation::estimate_tokens_fallback(candidate) + 24);
                        };

                        if (req.forceSplitRetranslate && !req.priorChunks.empty()) {
                        // B14: selective retry of ONLY truncated / interrupted chunks.
                        std::vector<TranslatedChunkRecord> nextRecords;
                        std::vector<st::translation::TextChunk> outChunks;
                        std::vector<std::string> outParts;
                        TokenUsage totalUsage{};
                        TranslationTimings totalTimings{};
                        std::string overallFinish = "stop";
                        bool failed = false;

                        auto splitIntoTighterSubchunks = [&](std::string_view text,
                                                             std::vector<st::translation::TextChunk>& subOut) -> Outcome<void> {
                            auto halves = st::translation::split_truncated_chunk(text);
                            st::translation::ChunkConfig tighterCfg = chunkCfg;
                            const int halfBudget = std::max(128, chunkCfg.max_input_tokens() / 2);
                            tighterCfg.contextBudget = halfBudget + tighterCfg.reservedOutputTokens +
                                                       tighterCfg.safetyMarginTokens;
                            for (auto& h : halves) {
                                auto cr = st::translation::chunk_text(h.text, countFn, tighterCfg);
                                if (!cr.has_value()) {
                                    return Outcome<void>::fail(cr.error());
                                }
                                bool first = true;
                                for (auto& sub : cr.value()) {
                                    if (first) {
                                        sub.leadingSeparator = h.leadingSeparator + sub.leadingSeparator;
                                        first = false;
                                    }
                                    subOut.push_back(std::move(sub));
                                }
                            }
                            return Outcome<void>::ok();
                        };

                        for (std::size_t pi = 0; pi < req.priorChunks.size(); ++pi) {
                            const auto& prior = req.priorChunks[pi];
                            if (prior.finishReason == "stop") {
                                nextRecords.push_back(prior);
                                outChunks.push_back(st::translation::TextChunk{prior.leadingSeparator, prior.sourceText, false});
                                outParts.push_back(prior.translatedText);
                                if (sink) {
                                    if (pi > 0 && !prior.leadingSeparator.empty()) {
                                        sink->on_delta(req.requestId, req.generation, prior.leadingSeparator);
                                    }
                                    sink->on_delta(req.requestId, req.generation, prior.translatedText);
                                }
                                continue;
                            }

                            // Truncated or interrupted chunk -> check depth & minimum size
                            if (prior.splitDepth >= 4 || prior.sourceText.size() < 16) {
                                res = Outcome<TranslationResult>::fail(DomainError{
                                    ErrorCode::InvalidArgument, "translate.split_limit", false,
                                    "部分段落已拆分至最小粒度仍超长度上限，请手动分段翻译。"});
                                failed = true;
                                break;
                            }

                            std::vector<st::translation::TextChunk> subChunks;
                            auto splitRes = splitIntoTighterSubchunks(prior.sourceText, subChunks);
                            if (!splitRes.has_value()) {
                                res = Outcome<TranslationResult>::fail(splitRes.error());
                                failed = true;
                                break;
                            }

                            for (std::size_t si = 0; si < subChunks.size(); ++si) {
                                if (req.stopToken.stop_requested()) {
                                    res = Outcome<TranslationResult>::fail(DomainError{
                                        ErrorCode::Cancelled, "translate.chunk", false, "Translation cancelled."});
                                    failed = true;
                                    break;
                                }
                                if (req.deadline != SteadyTimePoint{} && clock_->now() > req.deadline) {
                                    res = Outcome<TranslationResult>::fail(DomainError{
                                        ErrorCode::Timeout, "queue.deadline", true,
                                        "Translation request timed out before chunk inference."});
                                    failed = true;
                                    break;
                                }
                                const std::string leadSep =
                                    (si == 0) ? (prior.leadingSeparator + subChunks[si].leadingSeparator)
                                              : subChunks[si].leadingSeparator;
                                if (sink && !(pi == 0 && si == 0) && !leadSep.empty()) {
                                    sink->on_delta(req.requestId, req.generation, leadSep);
                                }
                                TranslationRequest subReq = req;
                                subReq.priorChunks.clear();
                                subReq.forceSplitRetranslate = false;
                                subReq.payload = st::translation::build_desktop_messages(
                                    subChunks[si].text, req.targetLanguage, req.sourceLanguage);
                                subReq.rawSourceText = subChunks[si].text;
                                auto subRes = backend_->translate(subReq, [&](std::string_view delta) {
                                    if (sink) sink->on_delta(req.requestId, req.generation, delta);
                                });
                                if (!subRes.has_value()) {
                                    res = subRes;
                                    failed = true;
                                    break;
                                }
                                const auto& sr = subRes.value();
                                totalUsage.promptTokens += sr.usage.promptTokens;
                                totalUsage.completionTokens += sr.usage.completionTokens;
                                if (totalTimings.firstTokenMs <= 0.0 && sr.timings.firstTokenMs > 0.0) {
                                    totalTimings.firstTokenMs = sr.timings.firstTokenMs;
                                }
                                totalTimings.totalMs += sr.timings.totalMs;
                                if (sr.finishReason == "length") {
                                    overallFinish = "length";
                                } else if (sr.finishReason == "interrupted" && overallFinish == "stop") {
                                    overallFinish = "interrupted";
                                }
                                TranslatedChunkRecord rec;
                                rec.leadingSeparator = leadSep;
                                rec.sourceText = subChunks[si].text;
                                rec.translatedText = sr.text;
                                rec.finishReason = sr.finishReason.empty() ? "stop" : sr.finishReason;
                                rec.splitDepth = prior.splitDepth + 1;
                                outChunks.push_back(st::translation::TextChunk{leadSep, subChunks[si].text, true});
                                outParts.push_back(sr.text);
                                nextRecords.push_back(std::move(rec));
                            }
                            if (failed) break;
                        }

                        if (!failed) {
                            TranslationResult combined;
                            combined.requestId = req.requestId;
                            combined.text = st::translation::reassemble_chunks(outChunks, outParts);
                            combined.finishReason = overallFinish;
                            combined.usage = totalUsage;
                            combined.timings = totalTimings;
                            combined.chunks = std::move(nextRecords);
                            res = Outcome<TranslationResult>::ok(std::move(combined));
                        }
                    } else {
                        std::vector<st::translation::TextChunk> chunks;
                        bool chunkPlanFailed = false;
                        if (req.forceSplitRetranslate) {
                            auto halves = st::translation::split_truncated_chunk(req.rawSourceText);
                            for (auto& h : halves) {
                                auto cr = st::translation::chunk_text(h.text, countFn, chunkCfg);
                                if (!cr.has_value()) {
                                    res = Outcome<TranslationResult>::fail(cr.error());
                                    chunkPlanFailed = true;
                                    break;
                                }
                                bool first = true;
                                for (auto& sub : cr.value()) {
                                    if (first) {
                                        sub.leadingSeparator = h.leadingSeparator + sub.leadingSeparator;
                                        first = false;
                                    }
                                    chunks.push_back(std::move(sub));
                                }
                            }
                        } else {
                            auto chunkRes = st::translation::chunk_text(
                                req.rawSourceText, countFn, chunkCfg);
                            if (!chunkRes.has_value()) {
                                // Fail fast if tokenizer counting / chunking fails (never send un-chunked text).
                                res = Outcome<TranslationResult>::fail(chunkRes.error());
                                chunkPlanFailed = true;
                            } else {
                                chunks = std::move(chunkRes.value());
                            }
                        }

                        if (!chunkPlanFailed) {
                            if (chunks.size() <= 1) {
                                const std::string leadSep = chunks.empty() ? "" : chunks[0].leadingSeparator;
                                const std::string srcText = chunks.empty() ? req.rawSourceText : chunks[0].text;
                                res = backend_->translate(req, [&](std::string_view delta) {
                                    if (sink) sink->on_delta(req.requestId, req.generation, delta);
                                });
                                if (res.has_value()) {
                                    auto& val = res.value();
                                    TranslatedChunkRecord rec;
                                    rec.leadingSeparator = leadSep;
                                    rec.sourceText = srcText;
                                    rec.translatedText = val.text;
                                    rec.finishReason = val.finishReason.empty() ? "stop" : val.finishReason;
                                    rec.splitDepth = req.forceSplitRetranslate ? 1 : 0;
                                    val.chunks.push_back(std::move(rec));
                                }
                            } else {
                                std::vector<std::string> translatedParts;
                                std::vector<TranslatedChunkRecord> chunkRecords;
                                translatedParts.reserve(chunks.size());
                                chunkRecords.reserve(chunks.size());
                                TokenUsage totalUsage{};
                                TranslationTimings totalTimings{};
                                std::string overallFinish = "stop";
                                bool chunkFailed = false;

                                for (std::size_t ci = 0; ci < chunks.size(); ++ci) {
                                    if (req.stopToken.stop_requested()) {
                                        res = Outcome<TranslationResult>::fail(DomainError{
                                            ErrorCode::Cancelled, "translate.chunk", false, "Translation cancelled."});
                                        chunkFailed = true;
                                        break;
                                    }
                                    if (req.deadline != SteadyTimePoint{} && clock_->now() > req.deadline) {
                                        res = Outcome<TranslationResult>::fail(DomainError{
                                            ErrorCode::Timeout, "queue.deadline", true,
                                            "Translation request timed out before chunk inference."});
                                        chunkFailed = true;
                                        break;
                                    }
                                    if (ci > 0 && !chunks[ci].leadingSeparator.empty() && sink) {
                                        sink->on_delta(req.requestId, req.generation, chunks[ci].leadingSeparator);
                                    }
                                    TranslationRequest subReq = req;
                                    subReq.priorChunks.clear();
                                    subReq.forceSplitRetranslate = false;
                                    subReq.payload = st::translation::build_desktop_messages(
                                        chunks[ci].text, req.targetLanguage, req.sourceLanguage);
                                    subReq.rawSourceText = chunks[ci].text;
                                    auto subRes = backend_->translate(subReq, [&](std::string_view delta) {
                                        if (sink) sink->on_delta(req.requestId, req.generation, delta);
                                    });
                                    if (!subRes.has_value()) {
                                        res = subRes;
                                        chunkFailed = true;
                                        break;
                                    }
                                    const auto& sr = subRes.value();
                                    translatedParts.push_back(sr.text);
                                    totalUsage.promptTokens += sr.usage.promptTokens;
                                    totalUsage.completionTokens += sr.usage.completionTokens;
                                    if (totalTimings.firstTokenMs <= 0.0 && sr.timings.firstTokenMs > 0.0) {
                                        totalTimings.firstTokenMs = sr.timings.firstTokenMs;
                                    }
                                    totalTimings.totalMs += sr.timings.totalMs;
                                    if (sr.finishReason == "length") {
                                        overallFinish = "length";
                                    } else if (sr.finishReason == "interrupted" && overallFinish == "stop") {
                                        overallFinish = "interrupted";
                                    }
                                    TranslatedChunkRecord rec;
                                    rec.leadingSeparator = chunks[ci].leadingSeparator;
                                    rec.sourceText = chunks[ci].text;
                                    rec.translatedText = sr.text;
                                    rec.finishReason = sr.finishReason.empty() ? "stop" : sr.finishReason;
                                    rec.splitDepth = req.forceSplitRetranslate ? 1 : 0;
                                    chunkRecords.push_back(std::move(rec));
                                }

                                if (!chunkFailed) {
                                    TranslationResult combined;
                                    combined.requestId = req.requestId;
                                    combined.text = st::translation::reassemble_chunks(chunks, translatedParts);
                                    combined.finishReason = overallFinish;
                                    combined.usage = totalUsage;
                                    combined.timings = totalTimings;
                                    combined.chunks = std::move(chunkRecords);
                                    res = Outcome<TranslationResult>::ok(std::move(combined));
                                }
                            }
                        }
                    }
                    }
                } else {
                    res = backend_->translate(req, [&](std::string_view delta) {
                        if (sink) sink->on_delta(req.requestId, req.generation, delta);
                    });
                }
            }
            lock.lock();

            --activeLeaseCount_;
            activeRequestId_.clear();
            activeRequestSource_.reset();
            activeStopSource_ = nullptr;

            if (sink) {
                if (res) {
                    sink->on_done(req.requestId, req.generation, res.value());
                } else {
                    sink->on_failed(req.requestId, req.generation, res.error());
                }
            }

            if (queue_.empty()) {
                if (state_ == ModelState::Draining || forceCancelRequested_ ||
                    drainForUnload_ || pendingSwitchSnapshot_.has_value()) {
                    state_ = ModelState::Stopping;
                } else if (state_ == ModelState::Busy) {
                    state_ = ModelState::Ready;
                    lastCompletedAt_ = clock_->now();
                    schedule_idle_timer_locked();
                }
                notify_state_locked();
            }
        }
    }
}

std::optional<ModelManager::QueuedTask> ModelManager::pop_next_task_locked() {
    if (queue_.empty()) {
        return std::nullopt;
    }

    (void)expire_overdue_tasks_locked();
    if (queue_.empty()) {
        schedule_deadline_timer_locked();
        return std::nullopt;
    }

    auto find_first = [&](auto pred) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < queue_.size(); ++i) {
            if (pred(queue_[i].request.source)) {
                return i;
            }
        }
        return std::nullopt;
    };

    std::optional<std::size_t> chosen;
    if (consecutiveInteractive_ >= 3) {
        chosen = find_first([](RequestSource s) { return s == RequestSource::LocalApi; });
        if (chosen) {
            consecutiveInteractive_ = 0;
        }
    }
    if (!chosen) {
        chosen = find_first(is_interactive_source);
        if (chosen) {
            ++consecutiveInteractive_;
        }
    }
    if (!chosen) {
        chosen = find_first([](RequestSource s) { return s == RequestSource::LocalApi; });
        if (chosen) {
            consecutiveInteractive_ = 0;
        }
    }
    if (!chosen) {
        chosen = 0;
    }

    auto task = std::move(queue_[*chosen]);
    queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(*chosen));
    schedule_deadline_timer_locked();
    return task;
}

void ModelManager::schedule_idle_timer_locked() {
    cancel_idle_timer_locked();
    if (holdLoaded_ || shuttingDown_ || !preloadTokens_.empty()) {
        return;
    }
    const auto now = clock_->now();
    idleDeadline_ = lastCompletedAt_ + std::chrono::seconds(settings_.model.idleUnloadSeconds);
    if (idleDeadline_ <= now) {
        // Deadline already passed (e.g. a revoked preload kept the original deadline).
        if (state_ == ModelState::Ready && queue_.empty() && activeLeaseCount_ == 0) {
            state_ = ModelState::Stopping;
            notify_state_locked();
            cv_.notify_all();
        }
        return;
    }
    const auto delay = idleDeadline_ - now;
    const uint64_t tGen = ++idleTimerGeneration_;
    const uint64_t lGen = loadGeneration_;
    idleTimer_ = clock_->schedule_after(delay, [this, tGen, lGen]() {
        std::lock_guard cbLock(mutex_);
        if (shuttingDown_ || tGen != idleTimerGeneration_ || lGen != loadGeneration_) {
            return;
        }
        if (state_ != ModelState::Ready || !queue_.empty() || activeLeaseCount_ != 0 || holdLoaded_ ||
            !preloadTokens_.empty()) {
            return;
        }
        if (clock_->now() < idleDeadline_) {
            return;
        }
        st::domain::log_info("model", "idle_unload",
                             "Unloading model after idle timeout (" +
                                 std::to_string(settings_.model.idleUnloadSeconds) + "s)");
        state_ = ModelState::Stopping;
        notify_state_locked();
        cv_.notify_all();
    });
}

void ModelManager::cancel_idle_timer_locked() {
    ++idleTimerGeneration_;
    if (idleTimer_) {
        idleTimer_->cancel();
        idleTimer_.reset();
    }
}

void ModelManager::schedule_load_delay_timer_locked() {
    cancel_load_delay_timer_locked();
    const auto delay = std::chrono::milliseconds(settings_.model.loadDelayMilliseconds);
    const uint64_t dGen = ++loadDelayGeneration_;
    loadDelayTimer_ = clock_->schedule_after(delay, [this, dGen]() {
        std::lock_guard cbLock(mutex_);
        if (shuttingDown_ || dGen != loadDelayGeneration_ || state_ != ModelState::Pending) {
            return;
        }
        if (queue_.empty() && !manualLoadRequested_) {
            state_ = ModelState::Unloaded;
            notify_state_locked();
            return;
        }
        state_ = ModelState::Loading;
        ++loadGeneration_;
        notify_state_locked();
        cv_.notify_all();
    });
}

void ModelManager::cancel_load_delay_timer_locked() {
    ++loadDelayGeneration_;
    if (loadDelayTimer_) {
        loadDelayTimer_->cancel();
        loadDelayTimer_.reset();
    }
}

std::size_t ModelManager::expire_overdue_tasks_locked() {
    if (queue_.empty()) {
        return 0;
    }
    const auto now = clock_->now();
    std::size_t expiredCount = 0;
    for (auto it = queue_.begin(); it != queue_.end();) {
        if (it->request.deadline != SteadyTimePoint{} && now > it->request.deadline) {
            auto sink = std::move(it->sink);
            const std::string reqId = it->request.requestId;
            const uint64_t gen = it->request.generation;
            it = queue_.erase(it);
            ++expiredCount;
            if (sink) {
                sink->on_failed(reqId, gen, DomainError{
                    ErrorCode::Timeout, "queue.deadline", true,
                    "Translation request timed out in queue."});
            }
        } else {
            ++it;
        }
    }
    if (expiredCount > 0 && state_ == ModelState::Pending && queue_.empty() &&
        !manualLoadRequested_) {
        cancel_load_delay_timer_locked();
        drainForUnload_ = false;
        state_ = ModelState::Unloaded;
    }
    return expiredCount;
}

void ModelManager::schedule_deadline_timer_locked() {
    cancel_deadline_timer_locked();
    if (shuttingDown_ || queue_.empty()) {
        return;
    }

    std::optional<SteadyTimePoint> earliest;
    for (const auto& task : queue_) {
        if (task.request.deadline == SteadyTimePoint{}) {
            continue;
        }
        if (!earliest.has_value() || task.request.deadline < *earliest) {
            earliest = task.request.deadline;
        }
    }
    if (!earliest.has_value()) {
        return;
    }

    const auto now = clock_->now();
    if (*earliest <= now) {
        const std::size_t expired = expire_overdue_tasks_locked();
        if (expired > 0) {
            notify_state_locked();
            cv_.notify_all();
        }
        return;
    }

    const auto delay = *earliest - now;
    const uint64_t dGen = ++deadlineTimerGeneration_;
    deadlineTimer_ = clock_->schedule_after(delay, [this, dGen]() {
        std::lock_guard cbLock(mutex_);
        if (shuttingDown_ || dGen != deadlineTimerGeneration_) {
            return;
        }
        const std::size_t expired = expire_overdue_tasks_locked();
        schedule_deadline_timer_locked();
        if (expired > 0) {
            notify_state_locked();
            cv_.notify_all();
        }
    });
}

void ModelManager::cancel_deadline_timer_locked() {
    ++deadlineTimerGeneration_;
    if (deadlineTimer_) {
        deadlineTimer_->cancel();
        deadlineTimer_.reset();
    }
}

void ModelManager::notify_state_locked() {
    if (!stateListener_) {
        return;
    }
    stateListener_(build_status_locked());
}

void ModelManager::fail_all_queued_locked(const DomainError& err) {
    cancel_deadline_timer_locked();
    while (!queue_.empty()) {
        auto item = std::move(queue_.front());
        queue_.pop_front();
        if (item.sink) {
            item.sink->on_failed(item.request.requestId, item.request.generation, err);
        }
    }
}

void ModelManager::finish_drain_or_stop_locked(std::unique_lock<std::mutex>& lock) {
    cancel_idle_timer_locked();
    forceCancelRequested_ = false;
    drainForUnload_ = false;
    startedByPreload_ = false;
    lock.unlock();
    if (backend_) {
        backend_->stop();
    }
    lock.lock();

    state_ = ModelState::Unloaded;
    if (pendingSwitchSnapshot_) {
        auto nextSnap = std::move(*pendingSwitchSnapshot_);
        pendingSwitchSnapshot_.reset();
        const bool loadAfter = pendingSwitchLoadAfter_;
        pendingSwitchLoadAfter_ = false;
        nextSnap.configGeneration = activeSnapshot_.configGeneration + 1;
        activeSnapshot_ = std::move(nextSnap);
        lastError_ = DomainError{};
        if (loadAfter && !shuttingDown_) {
            manualLoadRequested_ = true;
            loadStartedAt_ = clock_->now();
            state_ = ModelState::Loading;
            ++loadGeneration_;
        }
    }
    if (state_ == ModelState::Unloaded && !queue_.empty()) {
        fail_all_queued_locked(DomainError{
            ErrorCode::Cancelled, "model.stop", false, "Model stopped before task execution."});
    }
    notify_state_locked();
}

}  // namespace st::application
