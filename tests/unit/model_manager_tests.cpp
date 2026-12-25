#include "application/model_manager.hpp"
#include "application/translation_coordinator.hpp"
#include "translation/fake_inference_backend.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace st::application;
using namespace st::domain;
using namespace st::translation;
using namespace std::chrono_literals;

namespace {

class RecordingSink final : public IResultSink {
public:
    void on_queued(std::string_view /*requestId*/, uint64_t /*generation*/) override {
        std::lock_guard lock(m_);
        queued = true;
    }
    void on_loading(std::string_view /*requestId*/, uint64_t /*generation*/) override {
        std::lock_guard lock(m_);
        loading = true;
    }
    void on_delta(std::string_view /*requestId*/, uint64_t /*generation*/, std::string_view delta) override {
        std::lock_guard lock(m_);
        streamed.append(delta);
    }
    void on_done(std::string_view /*requestId*/, uint64_t /*generation*/, const TranslationResult& result) override {
        {
            std::lock_guard lock(m_);
            done = true;
            finalResult = result;
        }
        cv_.notify_all();
    }
    void on_failed(std::string_view /*requestId*/, uint64_t /*generation*/, const DomainError& error) override {
        {
            std::lock_guard lock(m_);
            failed = true;
            lastError = error;
        }
        cv_.notify_all();
    }

    bool wait_terminal(std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock lock(m_);
        return cv_.wait_for(lock, timeout, [&] { return done || failed; });
    }

    std::mutex m_;
    std::condition_variable cv_;
    bool queued{false};
    bool loading{false};
    bool done{false};
    bool failed{false};
    std::string streamed;
    TranslationResult finalResult;
    DomainError lastError;
};

template <typename Pred>
bool wait_until(Pred&& pred, std::chrono::milliseconds timeout = 2000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return pred();
}

ModelSnapshot default_snap() {
    return ModelSnapshot{
        LocationMode::ApplicationDirectory,
        "models",
        "Hy-MT3-1.8B-Q8_0.gguf",
        true,
        "Hy-MT3-1.8B-Q8_0",
        1};
}

}  // namespace

TEST(ModelManagerTest, StartsUnloadedAndManualLoadTransitionsToReady) {
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    ModelManager mgr(backend, clock, s, default_snap());

    EXPECT_EQ(mgr.state(), ModelState::Unloaded);
    EXPECT_EQ(backend->start_count(), 0);

    ASSERT_TRUE(mgr.load_now().has_value());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Ready; }));
    EXPECT_EQ(backend->start_count(), 1);
}

TEST(ModelManagerTest, IdleTimerUnloadsAndNextRequestReloads) {
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.idleUnloadSeconds = 120;
    ModelManager mgr(backend, clock, s, default_snap());

    auto sink1 = std::make_shared<RecordingSink>();
    TranslationRequest req1;
    req1.requestId = "r1";
    req1.payload = std::string("Hello");
    ASSERT_TRUE(mgr.enqueue_translation(req1, sink1).has_value());
    ASSERT_TRUE(sink1->wait_terminal());
    EXPECT_TRUE(sink1->done);
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Ready; }));
    EXPECT_EQ(backend->start_count(), 1);

    clock->advance(119s);
    EXPECT_EQ(mgr.state(), ModelState::Ready);

    clock->advance(2s);
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
    EXPECT_EQ(backend->stop_count(), 1);

    auto sink2 = std::make_shared<RecordingSink>();
    TranslationRequest req2;
    req2.requestId = "r2";
    req2.payload = std::string("World");
    ASSERT_TRUE(mgr.enqueue_translation(req2, sink2).has_value());
    ASSERT_TRUE(sink2->wait_terminal());
    EXPECT_EQ(backend->start_count(), 2);
}

TEST(ModelManagerTest, HoldLoadedAndPauseAutoLoadBehavePerSpec) {
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.idleUnloadSeconds = 10;
    ModelManager mgr(backend, clock, s, default_snap());

    mgr.set_pause_auto_load(true);
    auto sinkPaused = std::make_shared<RecordingSink>();
    TranslationRequest req;
    req.requestId = "r-paused";
    req.payload = std::string("Test");
    auto pausedRes = mgr.enqueue_translation(req, sinkPaused);
    ASSERT_FALSE(pausedRes.has_value());
    EXPECT_EQ(pausedRes.error().code, ErrorCode::ModelPaused);
    EXPECT_EQ(backend->start_count(), 0);

    mgr.set_hold_loaded(true);
    ASSERT_TRUE(mgr.load_now().has_value());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Ready; }));

    clock->advance(60s);
    EXPECT_EQ(mgr.state(), ModelState::Ready);

    ASSERT_TRUE(mgr.unload_now().has_value());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
}

TEST(ModelManagerTest, LoadDelayPendingCancelsCleanlyWithoutStarting) {
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.loadDelayMilliseconds = 500;
    ModelManager mgr(backend, clock, s, default_snap());

    auto sink = std::make_shared<RecordingSink>();
    TranslationRequest req;
    req.requestId = "r-delay";
    req.payload = std::string("Delayed");
    ASSERT_TRUE(mgr.enqueue_translation(req, sink).has_value());
    EXPECT_EQ(mgr.state(), ModelState::Pending);
    EXPECT_EQ(backend->start_count(), 0);

    EXPECT_TRUE(mgr.cancel_request("r-delay"));
    EXPECT_EQ(mgr.state(), ModelState::Unloaded);

    clock->advance(1000ms);
    EXPECT_EQ(backend->start_count(), 0);
}

TEST(ModelManagerTest, EnforcesQueueCapacityLimits) {
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.loadDelayMilliseconds = 1000;  // Keep tasks queued in Pending
    ModelManager mgr(backend, clock, s, default_snap());

    for (int i = 0; i < 12; ++i) {
        TranslationRequest apiReq;
        apiReq.requestId = "api-" + std::to_string(i);
        apiReq.source = RequestSource::LocalApi;
        apiReq.payload = std::string("Hi");
        ASSERT_TRUE(mgr.enqueue_translation(apiReq, nullptr).has_value());
    }

    TranslationRequest apiOverflow;
    apiOverflow.requestId = "api-12";
    apiOverflow.source = RequestSource::LocalApi;
    apiOverflow.payload = std::string("Hi");
    auto apiErr = mgr.enqueue_translation(apiOverflow, nullptr);
    ASSERT_FALSE(apiErr.has_value());
    EXPECT_EQ(apiErr.error().code, ErrorCode::QueueFull);

    // Interactive tasks can still fill remaining 4 slots up to 16
    for (int i = 0; i < 4; ++i) {
        TranslationRequest uiReq;
        uiReq.requestId = "ui-" + std::to_string(i);
        uiReq.source = RequestSource::MainWindow;
        uiReq.payload = std::string("Hi");
        ASSERT_TRUE(mgr.enqueue_translation(uiReq, nullptr).has_value());
    }

    TranslationRequest totalOverflow;
    totalOverflow.requestId = "ui-4";
    totalOverflow.source = RequestSource::MainWindow;
    totalOverflow.payload = std::string("Hi");
    auto totalErr = mgr.enqueue_translation(totalOverflow, nullptr);
    ASSERT_FALSE(totalErr.has_value());
    EXPECT_EQ(totalErr.error().code, ErrorCode::QueueFull);
}

TEST(TranslationCoordinatorTest, DesktopCacheHitDoesNotWakeUnloadedModel) {
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.idleUnloadSeconds = 10;
    auto mgr = std::make_shared<ModelManager>(backend, clock, s, default_snap());
    TranslationCoordinator coord(mgr, clock);

    auto sink1 = std::make_shared<RecordingSink>();
    ASSERT_TRUE(coord.submit_desktop("d1", RequestSource::DragSelection, 1, "Save changes", "简体中文", sink1).has_value());
    ASSERT_TRUE(sink1->wait_terminal());
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Ready; }));
    EXPECT_EQ(backend->start_count(), 1);
    EXPECT_EQ(coord.cache_size(), 1u);

    // Let model idle-unload
    clock->advance(15s);
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Unloaded; }));

    // Cache hit should succeed immediately without starting backend again
    auto sink2 = std::make_shared<RecordingSink>();
    ASSERT_TRUE(coord.submit_desktop("d2", RequestSource::HoverSelection, 2, "  Save changes  ", "简体中文", sink2).has_value());
    EXPECT_TRUE(sink2->done);
    EXPECT_EQ(sink2->finalResult.finishReason, "cache_hit");
    EXPECT_EQ(sink2->finalResult.text, sink1->finalResult.text);
    EXPECT_EQ(backend->start_count(), 1);
    EXPECT_EQ(mgr->state(), ModelState::Unloaded);

    coord.clear_cache();
    EXPECT_EQ(coord.cache_size(), 0u);
}

namespace {

class ControllableBackend final : public IInferenceBackend {
public:
    std::atomic<int> startCount{0};
    std::atomic<int> cancelStartCount{0};
    std::atomic<int> stopCount{0};
    std::atomic<bool> ready{false};
    std::atomic<bool> failNextStart{false};
    std::string failStartFileName;
    std::vector<std::string> translatedIds;
    std::vector<std::string> translatedModels;
    std::mutex mutex;
    std::condition_variable cv;

    // Optional gate to block a specific requestId on its first delta
    std::string blockRequestId;
    bool requestBlocked{false};
    bool releaseBlocked{false};

    // Optional gate to block start()
    bool blockStart{false};
    bool startEntered{false};
    bool releaseStart{false};
    bool startCancelled{false};

    Outcome<void> start(const ModelSnapshot& snapshot, DeviceMode, std::chrono::milliseconds) override {
        startCount.fetch_add(1, std::memory_order_relaxed);
        {
            std::unique_lock lock(mutex);
            if (blockStart) {
                startEntered = true;
                cv.notify_all();
                cv.wait(lock, [&] { return releaseStart || startCancelled; });
                if (startCancelled) {
                    return Outcome<void>::fail(DomainError{
                        ErrorCode::Cancelled, "ctrl.start", false, "Cancelled."});
                }
            }
            if (failNextStart.exchange(false) ||
                (!failStartFileName.empty() && snapshot.fileName == failStartFileName)) {
                return Outcome<void>::fail(DomainError{
                    ErrorCode::ModelLoadFailed, "ctrl.start", true, "Simulated load failure."});
            }
            activeModel_ = snapshot.fileName;
        }
        ready.store(true, std::memory_order_release);
        return Outcome<void>::ok();
    }

    void cancel_start() noexcept override {
        cancelStartCount.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock(mutex);
            startCancelled = true;
        }
        cv.notify_all();
    }

    void stop() override {
        stopCount.fetch_add(1, std::memory_order_relaxed);
        ready.store(false, std::memory_order_release);
    }

    [[nodiscard]] bool is_ready() const noexcept override {
        return ready.load(std::memory_order_acquire);
    }

    Outcome<TranslationResult> translate(
        const TranslationRequest& request,
        std::function<void(std::string_view delta)> onDelta) override {
        std::string modelName;
        {
            std::lock_guard lock(mutex);
            modelName = activeModel_;
            translatedIds.push_back(request.requestId);
            translatedModels.push_back(modelName);
        }
        if (onDelta) {
            onDelta("part1:");
        }
        {
            std::unique_lock lock(mutex);
            if (request.requestId == blockRequestId) {
                requestBlocked = true;
                cv.notify_all();
                cv.wait(lock, [&] { return releaseBlocked || request.stopToken.stop_requested(); });
            }
        }
        if (request.stopToken.stop_requested()) {
            return Outcome<TranslationResult>::fail(DomainError{
                ErrorCode::Cancelled, "ctrl.translate", false, "Cancelled."});
        }
        TranslationResult res;
        res.requestId = request.requestId;
        res.text = "ok:" + request.requestId + "@" + modelName;
        res.finishReason = "stop";
        return Outcome<TranslationResult>::ok(std::move(res));
    }

    bool wait_start_entered(std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return startEntered; });
    }

    bool wait_request_blocked(std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return requestBlocked; });
    }

    void release_blocked_request() {
        {
            std::lock_guard lock(mutex);
            releaseBlocked = true;
        }
        cv.notify_all();
    }

private:
    std::string activeModel_;
};

}  // namespace

TEST(ModelManagerTest, T01_DrainingCompletesAcceptedQueuedTasksWithoutDeadlock) {
    auto backend = std::make_shared<ControllableBackend>();
    backend->blockRequestId = "A";
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.idleUnloadSeconds = 60;
    ModelManager mgr(backend, clock, s, default_snap());

    auto sinkA = std::make_shared<RecordingSink>();
    TranslationRequest reqA;
    reqA.requestId = "A";
    reqA.payload = std::string("alpha");
    ASSERT_TRUE(mgr.enqueue_translation(reqA, sinkA).has_value());
    ASSERT_TRUE(backend->wait_request_blocked());

    auto sinkB = std::make_shared<RecordingSink>();
    TranslationRequest reqB;
    reqB.requestId = "B";
    reqB.payload = std::string("beta");
    ASSERT_TRUE(mgr.enqueue_translation(reqB, sinkB).has_value());

    // Non-model setting update must not trigger drain or cancel queued tasks.
    s.model.idleUnloadSeconds = 120;
    mgr.update_settings(s);
    EXPECT_EQ(mgr.state(), ModelState::Busy);

    // Request model switch while A is active and B is queued -> Draining.
    ModelSnapshot snapC = default_snap();
    snapC.fileName = "model-C.gguf";
    snapC.modelId = "model-C";
    ASSERT_TRUE(mgr.begin_model_switch(snapC, false).has_value());
    EXPECT_EQ(mgr.state(), ModelState::Draining);
    EXPECT_TRUE(mgr.status().hasPendingSwitch);

    // New requests are rejected with Conflict while draining.
    TranslationRequest reqNew;
    reqNew.requestId = "rejected";
    reqNew.payload = std::string("nope");
    auto rej = mgr.enqueue_translation(reqNew, nullptr);
    ASSERT_FALSE(rej.has_value());
    EXPECT_EQ(rej.error().code, ErrorCode::Conflict);

    backend->release_blocked_request();

    ASSERT_TRUE(sinkA->wait_terminal());
    ASSERT_TRUE(sinkB->wait_terminal());
    EXPECT_TRUE(sinkA->done);
    EXPECT_TRUE(sinkB->done);
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
    EXPECT_EQ(mgr.status().queuedCount, 0u);
    EXPECT_EQ(mgr.status().activeSnapshot.fileName, "model-C.gguf");
    EXPECT_EQ(mgr.status().activeSnapshot.configGeneration, 2u);
}

TEST(ModelManagerTest, T02_PendingHandlesSettingsUpdateAndModelSwitchWithoutOrphans) {
    // (a) Non-model settings update during Pending lets task complete after loadDelay.
    {
        auto backend = std::make_shared<ControllableBackend>();
        auto clock = std::make_shared<FakeClock>();
        Settings s;
        s.model.loadDelayMilliseconds = 300;
        ModelManager mgr(backend, clock, s, default_snap());

        auto sink = std::make_shared<RecordingSink>();
        TranslationRequest req;
        req.requestId = "p1";
        req.payload = std::string("hello");
        ASSERT_TRUE(mgr.enqueue_translation(req, sink).has_value());
        EXPECT_EQ(mgr.state(), ModelState::Pending);

        s.window.reduceMotion = true;
        mgr.update_settings(s);
        clock->advance(10s);
        ASSERT_TRUE(sink->wait_terminal());
        EXPECT_TRUE(sink->done);
        EXPECT_EQ(mgr.status().queuedCount, 0u);
    }

    // (b) Model switch during Pending drains queued task on old model and switches cleanly.
    {
        auto backend = std::make_shared<ControllableBackend>();
        auto clock = std::make_shared<FakeClock>();
        Settings s;
        s.model.loadDelayMilliseconds = 300;
        ModelManager mgr(backend, clock, s, default_snap());

        auto sink = std::make_shared<RecordingSink>();
        TranslationRequest req;
        req.requestId = "p2";
        req.payload = std::string("world");
        ASSERT_TRUE(mgr.enqueue_translation(req, sink).has_value());
        EXPECT_EQ(mgr.state(), ModelState::Pending);

        ModelSnapshot nextSnap = default_snap();
        nextSnap.fileName = "model-next.gguf";
        nextSnap.modelId = "model-next";
        ASSERT_TRUE(mgr.begin_model_switch(nextSnap, false).has_value());
        EXPECT_TRUE(mgr.status().hasPendingSwitch);

        // New requests rejected while switch is pending.
        TranslationRequest reqBlocked;
        reqBlocked.requestId = "p-rej";
        reqBlocked.payload = std::string("blocked");
        auto rej = mgr.enqueue_translation(reqBlocked, nullptr);
        ASSERT_FALSE(rej.has_value());
        EXPECT_EQ(rej.error().code, ErrorCode::Conflict);

        clock->advance(10s);
        ASSERT_TRUE(sink->wait_terminal());
        EXPECT_TRUE(sink->done);
        ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
        EXPECT_EQ(mgr.status().queuedCount, 0u);
        EXPECT_EQ(mgr.status().activeSnapshot.fileName, "model-next.gguf");
        EXPECT_EQ(mgr.status().activeSnapshot.configGeneration, 2u);
    }
}

TEST(ModelManagerTest, T03_CancelPendingSwitchAndRestoreLastSuccessfulModel) {
    auto backend = std::make_shared<ControllableBackend>();
    backend->blockRequestId = "A";
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.idleUnloadSeconds = 60;
    ModelManager mgr(backend, clock, s, default_snap());

    auto sinkA = std::make_shared<RecordingSink>();
    TranslationRequest reqA;
    reqA.requestId = "A";
    reqA.payload = std::string("first");
    ASSERT_TRUE(mgr.enqueue_translation(reqA, sinkA).has_value());
    ASSERT_TRUE(backend->wait_request_blocked());

    auto sinkB = std::make_shared<RecordingSink>();
    TranslationRequest reqB;
    reqB.requestId = "B";
    reqB.payload = std::string("second");
    ASSERT_TRUE(mgr.enqueue_translation(reqB, sinkB).has_value());

    ModelSnapshot snapC = default_snap();
    snapC.fileName = "broken-C.gguf";
    snapC.modelId = "broken-C";
    ASSERT_TRUE(mgr.begin_model_switch(snapC, true).has_value());
    EXPECT_EQ(mgr.state(), ModelState::Draining);
    EXPECT_EQ(mgr.status().activeSnapshot.configGeneration, 1u);

    // (b) Cancel switch: generation & active model preserved, A & B complete on original model.
    mgr.cancel_pending_switch();
    EXPECT_FALSE(mgr.status().hasPendingSwitch);
    EXPECT_EQ(mgr.state(), ModelState::Busy);
    EXPECT_EQ(mgr.status().activeSnapshot.configGeneration, 1u);

    backend->release_blocked_request();
    ASSERT_TRUE(sinkA->wait_terminal());
    ASSERT_TRUE(sinkB->wait_terminal());
    EXPECT_TRUE(sinkA->done);
    EXPECT_TRUE(sinkB->done);
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Ready; }));
    EXPECT_EQ(mgr.status().activeSnapshot.fileName, default_snap().fileName);

    // (c) Switch to failing model C -> restore_last_successful_model restores original.
    backend->failStartFileName = "broken-C.gguf";
    ASSERT_TRUE(mgr.begin_model_switch(snapC, true).has_value());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Failed; }));
    EXPECT_TRUE(mgr.status().canRestorePreviousModel);

    // Same fileName in a different directory must still be considered distinct.
    ModelSnapshot sameNameDiffDir = default_snap();
    sameNameDiffDir.resolvedDirectory = "other_models";
    ASSERT_TRUE(mgr.begin_model_switch(sameNameDiffDir, false).has_value());
    EXPECT_TRUE(mgr.status().canRestorePreviousModel);

    ASSERT_TRUE(mgr.restore_last_successful_model(true).has_value());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Ready; }));
    EXPECT_EQ(mgr.status().activeSnapshot.fileName, default_snap().fileName);
    EXPECT_EQ(mgr.status().activeSnapshot.resolvedDirectory, default_snap().resolvedDirectory);
}

TEST(ModelManagerTest, T17_MiddleOfQueueDeadlineExpiryFailsWithoutRunningBackend) {
    auto backend = std::make_shared<ControllableBackend>();
    backend->blockRequestId = "t1";
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    ModelManager mgr(backend, clock, s, default_snap());

    const auto now = clock->now();
    auto sink1 = std::make_shared<RecordingSink>();
    TranslationRequest r1;
    r1.requestId = "t1";
    r1.source = RequestSource::MainWindow;
    r1.payload = std::string("one");
    r1.deadline = now + 30s;
    ASSERT_TRUE(mgr.enqueue_translation(r1, sink1).has_value());
    ASSERT_TRUE(backend->wait_request_blocked());

    auto sink2 = std::make_shared<RecordingSink>();
    TranslationRequest r2;
    r2.requestId = "t2-expiring";
    r2.source = RequestSource::MainWindow;
    r2.payload = std::string("two");
    r2.deadline = now + 5s;
    ASSERT_TRUE(mgr.enqueue_translation(r2, sink2).has_value());

    auto sink3 = std::make_shared<RecordingSink>();
    TranslationRequest r3;
    r3.requestId = "t3";
    r3.source = RequestSource::MainWindow;
    r3.payload = std::string("three");
    r3.deadline = now + 30s;
    ASSERT_TRUE(mgr.enqueue_translation(r3, sink3).has_value());

    // Advance past t2's deadline while t1 is still blocked.
    clock->advance(6s);
    ASSERT_TRUE(sink2->wait_terminal());
    EXPECT_TRUE(sink2->failed);
    EXPECT_EQ(sink2->lastError.code, ErrorCode::Timeout);

    backend->release_blocked_request();
    ASSERT_TRUE(sink1->wait_terminal());
    ASSERT_TRUE(sink3->wait_terminal());
    EXPECT_TRUE(sink1->done);
    EXPECT_TRUE(sink3->done);

    std::lock_guard lock(backend->mutex);
    EXPECT_EQ(std::find(backend->translatedIds.begin(), backend->translatedIds.end(), "t2-expiring"),
              backend->translatedIds.end());
}

TEST(ModelManagerTest, T13_B14_SelectiveRetryOnlyTruncatedChunkAndNoBadCache) {
    class SelectiveBackend final : public IInferenceBackend {
    public:
        Outcome<void> start(const ModelSnapshot&, DeviceMode, std::chrono::milliseconds) override {
            ready = true;
            return Outcome<void>::ok();
        }
        void stop() override { ready = false; }
        bool is_ready() const noexcept override { return ready; }

        Outcome<TranslationResult> translate(const TranslationRequest& req,
                                             std::function<void(std::string_view)> onDelta) override {
            std::lock_guard lock(mu);
            calls.push_back(req.rawSourceText);
            TranslationResult res;
            res.requestId = req.requestId;
            res.text = "TR(" + req.rawSourceText + ")";
            res.finishReason = "stop";
            if (onDelta) onDelta(res.text);
            return Outcome<TranslationResult>::ok(res);
        }

        std::mutex mu;
        bool ready{false};
        std::vector<std::string> calls;
    };

    auto backend = std::make_shared<SelectiveBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    auto mgr = std::make_shared<ModelManager>(backend, clock, s, default_snap());
    TranslationCoordinator coord(mgr, clock);

    // 5-chunk prior state where ONLY chunk #2 (index 1) was truncated ("length").
    std::vector<TranslatedChunkRecord> prior = {
        {"", "Chunk one sentence here.", "T1", "stop", 0},
        {"\n\n", "Chunk two is long enough to be split cleanly into two parts.", "T2-partial", "length", 0},
        {"\n\n", "Chunk three sentence here.", "T3", "stop", 0},
        {"\n\n", "Chunk four sentence here.", "T4", "stop", 0},
        {"\n\n", "Chunk five sentence here.", "T5", "stop", 0},
    };
    const std::string fullSource =
        prior[0].sourceText + prior[1].leadingSeparator + prior[1].sourceText +
        prior[2].leadingSeparator + prior[2].sourceText + prior[3].leadingSeparator +
        prior[3].sourceText + prior[4].leadingSeparator + prior[4].sourceText;

    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(coord.submit_desktop(
        "t13-retry", RequestSource::MainWindow, 1, fullSource, "简体中文", sink,
        {}, true, "自动检测", prior).has_value());
    ASSERT_TRUE(sink->wait_terminal());
    ASSERT_TRUE(sink->done);
    EXPECT_EQ(sink->finalResult.finishReason, "stop");

    {
        std::lock_guard lock(backend->mu);
        // Only split sub-chunks of chunk #2 should have been sent to the backend.
        ASSERT_EQ(backend->calls.size(), 2u);
        for (const auto& callText : backend->calls) {
            EXPECT_EQ(callText.find("Chunk one"), std::string::npos);
            EXPECT_EQ(callText.find("Chunk three"), std::string::npos);
            EXPECT_EQ(callText.find("Chunk four"), std::string::npos);
            EXPECT_EQ(callText.find("Chunk five"), std::string::npos);
        }
    }
    EXPECT_NE(sink->finalResult.text.find("T1"), std::string::npos);
    EXPECT_NE(sink->finalResult.text.find("T3"), std::string::npos);
    EXPECT_NE(sink->finalResult.text.find("T5"), std::string::npos);
    // Completed "stop" result IS cached
    EXPECT_EQ(coord.cache_size(), 1u);

    // B17: Verify "interrupted" result is NEVER cached
    class InterruptedBackend final : public IInferenceBackend {
    public:
        Outcome<void> start(const ModelSnapshot&, DeviceMode, std::chrono::milliseconds) override {
            ready = true;
            return Outcome<void>::ok();
        }
        void stop() override { ready = false; }
        bool is_ready() const noexcept override { return ready; }
        Outcome<TranslationResult> translate(const TranslationRequest& req,
                                             std::function<void(std::string_view)>) override {
            TranslationResult res;
            res.requestId = req.requestId;
            res.text = "partial-text";
            res.finishReason = "interrupted";
            return Outcome<TranslationResult>::ok(res);
        }
        bool ready{false};
    };
    auto intBackend = std::make_shared<InterruptedBackend>();
    auto mgr2 = std::make_shared<ModelManager>(intBackend, clock, s, default_snap());
    TranslationCoordinator coord2(mgr2, clock);
    auto sink2 = std::make_shared<RecordingSink>();
    ASSERT_TRUE(coord2.submit_desktop(
        "b17-int", RequestSource::MainWindow, 1, "Interrupted test", "简体中文", sink2).has_value());
    ASSERT_TRUE(sink2->wait_terminal());
    ASSERT_TRUE(sink2->done);
    EXPECT_EQ(sink2->finalResult.finishReason, "interrupted");
    EXPECT_EQ(coord2.cache_size(), 0u);
}

TEST(ModelManagerTest, UnloadDuringLoadingCancelsStartImmediatelyAndStopsBackend) {
    // (a) forceCancel = true with a queued task cancels start() and fails the queued task immediately.
    {
        auto backend = std::make_shared<ControllableBackend>();
        backend->blockStart = true;
        auto clock = std::make_shared<FakeClock>();
        Settings s;
        ModelManager mgr(backend, clock, s, default_snap());

        auto sink = std::make_shared<RecordingSink>();
        TranslationRequest req;
        req.requestId = "load-force";
        req.payload = std::string("hello");
        ASSERT_TRUE(mgr.enqueue_translation(req, sink).has_value());
        ASSERT_TRUE(backend->wait_start_entered());

        ASSERT_TRUE(mgr.unload_now(true).has_value());
        ASSERT_TRUE(sink->wait_terminal());
        EXPECT_TRUE(sink->failed);
        EXPECT_EQ(sink->lastError.code, ErrorCode::Cancelled);
        ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
        EXPECT_EQ(backend->cancelStartCount.load(), 1);
        EXPECT_GE(backend->stopCount.load(), 1);
        EXPECT_FALSE(backend->is_ready());
    }

    // (b) forceCancel = false with an empty queue cancels start() immediately and stops backend.
    {
        auto backend = std::make_shared<ControllableBackend>();
        backend->blockStart = true;
        auto clock = std::make_shared<FakeClock>();
        Settings s;
        ModelManager mgr(backend, clock, s, default_snap());

        ASSERT_TRUE(mgr.load_now().has_value());
        ASSERT_TRUE(backend->wait_start_entered());

        ASSERT_TRUE(mgr.unload_now(false).has_value());
        ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
        EXPECT_EQ(backend->cancelStartCount.load(), 1);
        EXPECT_GE(backend->stopCount.load(), 1);
        EXPECT_FALSE(backend->is_ready());
    }
}

TEST(ModelManagerTest, UnloadFromFailedStateStillCallsBackendStopBeforeUnloaded) {
    auto backend = std::make_shared<ControllableBackend>();
    backend->failNextStart.store(true);
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    ModelManager mgr(backend, clock, s, default_snap());

    ASSERT_TRUE(mgr.load_now().has_value());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Failed; }));
    EXPECT_EQ(backend->stopCount.load(), 0);

    ASSERT_TRUE(mgr.unload_now(false).has_value());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
    EXPECT_GE(backend->stopCount.load(), 1);
    EXPECT_FALSE(mgr.status().lastError.is_error());
}

TEST(ModelManagerTest, UnloadIfIdleUnloadsReadyModelRespectingHoldLoadedAndBusyTasks) {
    auto backend = std::make_shared<ControllableBackend>();
    backend->blockRequestId = "busy-req";
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.idleUnloadSeconds = 120;
    ModelManager mgr(backend, clock, s, default_snap());

    // Busy task protects against unload_if_idle().
    auto sink = std::make_shared<RecordingSink>();
    TranslationRequest req;
    req.requestId = "busy-req";
    req.payload = std::string("translate me");
    ASSERT_TRUE(mgr.enqueue_translation(req, sink).has_value());
    ASSERT_TRUE(backend->wait_request_blocked());

    mgr.unload_if_idle();
    EXPECT_EQ(mgr.state(), ModelState::Busy);
    EXPECT_EQ(backend->stopCount.load(), 0);

    backend->release_blocked_request();
    ASSERT_TRUE(sink->wait_terminal());
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Ready; }));

    // holdLoaded protects against unload_if_idle().
    mgr.set_hold_loaded(true);
    mgr.unload_if_idle();
    EXPECT_EQ(mgr.state(), ModelState::Ready);
    EXPECT_EQ(backend->stopCount.load(), 0);

    // Once holdLoaded is cleared and idle, unload_if_idle() stops the backend cleanly.
    mgr.set_hold_loaded(false);
    mgr.unload_if_idle();
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
    EXPECT_GE(backend->stopCount.load(), 1);
}

TEST(ModelManagerTest, RevokingPreloadDuringLoadingCancelsStartAndReturnsToUnloaded) {
    auto backend = std::make_shared<ControllableBackend>();
    backend->blockStart = true;
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    ModelManager mgr(backend, clock, s, default_snap());

    auto tok = mgr.acquire_preload();
    ASSERT_TRUE(tok.has_value());
    ASSERT_TRUE(backend->wait_start_entered());

    mgr.release_preload(tok.value(), false);
    ASSERT_TRUE(wait_until([&] { return mgr.state() == ModelState::Unloaded; }));
    EXPECT_EQ(backend->cancelStartCount.load(), 1);
    EXPECT_GE(backend->stopCount.load(), 1);
    EXPECT_FALSE(backend->is_ready());
}
