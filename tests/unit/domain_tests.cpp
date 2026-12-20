#include "domain/clock.hpp"
#include "domain/diagnostics.hpp"
#include "domain/settings.hpp"
#include "domain/translation_cache.hpp"
#include "translation/fake_inference_backend.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using namespace st::domain;
using namespace std::chrono_literals;

TEST(FakeClockTest, FiresTimersInOrderAndRespectsCancel) {
    FakeClock clock;
    std::string order;

    auto t1 = clock.schedule_after(100ms, [&] { order += "A"; });
    auto t2 = clock.schedule_after(50ms, [&] { order += "B"; });
    auto t3 = clock.schedule_after(75ms, [&] { order += "C"; });
    t3->cancel();

    EXPECT_EQ(clock.pending_timer_count(), 2u);
    clock.advance(49ms);
    EXPECT_EQ(order, "");
    clock.advance(1ms);
    EXPECT_EQ(order, "B");
    clock.advance(50ms);
    EXPECT_EQ(order, "BA");
    EXPECT_EQ(clock.pending_timer_count(), 0u);
    EXPECT_FALSE(t1->is_active());
    EXPECT_FALSE(t2->is_active());
}

TEST(TranslationCacheTest, EnforcesEntryLimitAndLruOrder) {
    TranslationCache cache(3, 1024);
    TranslationCacheKey k1{"one", "zh", "m1", 1, 1};
    TranslationCacheKey k2{"two", "zh", "m1", 1, 1};
    TranslationCacheKey k3{"three", "zh", "m1", 1, 1};
    TranslationCacheKey k4{"four", "zh", "m1", 1, 1};

    cache.put(k1, "1");
    cache.put(k2, "2");
    cache.put(k3, "3");
    // Touch k1 so k2 becomes LRU
    ASSERT_EQ(cache.find(k1), "1");
    cache.put(k4, "4");

    EXPECT_EQ(cache.size(), 3u);
    EXPECT_EQ(cache.find(k1), "1");
    EXPECT_FALSE(cache.find(k2).has_value());
    EXPECT_EQ(cache.find(k3), "3");
    EXPECT_EQ(cache.find(k4), "4");
}

TEST(TranslationCacheTest, EnforcesOneMibByteCap) {
    TranslationCache cache;  // default 256 / 1 MiB
    std::string bigValue(600 * 1024, 'x');
    TranslationCacheKey k1{"a", "zh", "m", 1, 1};
    TranslationCacheKey k2{"b", "zh", "m", 1, 1};

    cache.put(k1, bigValue);
    EXPECT_EQ(cache.size(), 1u);
    cache.put(k2, bigValue);
    EXPECT_EQ(cache.size(), 1u);
    EXPECT_FALSE(cache.find(k1).has_value());
    EXPECT_TRUE(cache.find(k2).has_value());
    EXPECT_LE(cache.total_bytes(), TranslationCache::kMaxTotalBytes);
}

TEST(DiagnosticsRingBufferTest, WrapsAroundInChronologicalOrder) {
    DiagnosticsRingBuffer buf(3);
    buf.push(DiagnosticEntry{1, DiagnosticLevel::Info, "s1", ErrorCode::None, "m1"});
    buf.push(DiagnosticEntry{2, DiagnosticLevel::Warning, "s2", ErrorCode::Timeout, "m2"});
    buf.push(DiagnosticEntry{3, DiagnosticLevel::Error, "s3", ErrorCode::ModelNotFound, "m3"});
    buf.push(DiagnosticEntry{4, DiagnosticLevel::Info, "s4", ErrorCode::None, "m4"});

    EXPECT_EQ(buf.size(), 3u);
    auto snap = buf.snapshot();
    ASSERT_EQ(snap.size(), 3u);
    EXPECT_EQ(snap[0].safeMessage, "m2");
    EXPECT_EQ(snap[1].safeMessage, "m3");
    EXPECT_EQ(snap[2].safeMessage, "m4");
}

TEST(SettingsSanitizeTest, ClampsTimingsAndRejectsUnsafeLeafFilenames) {
    Settings s;
    s.model.loadDelayMilliseconds = -10;
    s.model.idleUnloadSeconds = 99999;
    s.model.startupTimeoutSeconds = 1;
    s.screenshot.ocrIdleSeconds = -5;
    s.selection.selectionDebounceMilliseconds = 10;
    s.selection.hoverDelayMilliseconds = 5000;
    s.model.fileName = "../evil.gguf";

    sanitize_settings(s);

    EXPECT_EQ(s.model.loadDelayMilliseconds, 0);
    EXPECT_EQ(s.model.idleUnloadSeconds, 3600);
    EXPECT_EQ(s.model.startupTimeoutSeconds, 5);
    EXPECT_EQ(s.screenshot.ocrIdleSeconds, 0);
    EXPECT_EQ(s.selection.selectionDebounceMilliseconds, 50);
    EXPECT_EQ(s.selection.hoverDelayMilliseconds, 2000);
    EXPECT_TRUE(s.model.fileName.empty());
    EXPECT_TRUE(is_safe_leaf_filename("Hy-MT3-1.8B-Q8_0.gguf"));
    EXPECT_FALSE(is_safe_leaf_filename("sub/model.gguf"));
}

TEST(FakeInferenceBackendTest, StreamsAndRespectsCancellation) {
    st::translation::FakeInferenceBackend backend;
    ModelSnapshot snap{LocationMode::ApplicationDirectory, "models", "Hy-MT3-1.8B-Q8_0.gguf", true, "hy-mt3-1.8b", 1};

    ASSERT_TRUE(backend.start(snap, DeviceMode::Automatic, 1000ms).has_value());
    EXPECT_TRUE(backend.is_ready());

    TranslationRequest req;
    req.requestId = "req-1";
    req.modelSnapshot = snap;
    req.payload = std::string("Hello");
    req.stream = true;

    std::string streamed;
    auto res = backend.translate(req, [&](std::string_view delta) { streamed.append(delta); });
    ASSERT_TRUE(res.has_value());
    EXPECT_EQ(streamed, res.value().text);

    std::stop_source ss;
    ss.request_stop();
    req.stopToken = ss.get_token();
    auto cancelled = backend.translate(req, nullptr);
    ASSERT_FALSE(cancelled.has_value());
    EXPECT_EQ(cancelled.error().code, ErrorCode::Cancelled);

    backend.stop();
    EXPECT_FALSE(backend.is_ready());
}

TEST(SystemClockTest, CancelsTimersAndReleasesCallbacksWithoutThreadExplosion) {
    // T18 (Timer): create & immediately cancel 32 and 200 2s timers, verify weak_ptr expiration,
    // verify active timer fires, and verify destructor prevents late callbacks.
    std::vector<std::weak_ptr<int>> weakRefs;
    weakRefs.reserve(232);
    std::atomic<int> cancelledFired{0};
    std::atomic<int> activeFired{0};

    {
        SystemClock clock;
        for (int batch : {32, 200}) {
            for (int i = 0; i < batch; ++i) {
                auto payload = std::make_shared<int>(i);
                weakRefs.push_back(payload);
                auto timer = clock.schedule_after(2s, [payload, &cancelledFired]() {
                    cancelledFired.fetch_add(1, std::memory_order_relaxed);
                });
                ASSERT_TRUE(timer->is_active());
                timer->cancel();
                // Repeated cancel must be safe and idempotent.
                timer->cancel();
                EXPECT_FALSE(timer->is_active());
            }
        }

        for (const auto& w : weakRefs) {
            EXPECT_TRUE(w.expired()) << "Cancelled timer callback must release captures immediately";
        }

        auto activeTimer = clock.schedule_after(30ms, [&activeFired]() {
            activeFired.fetch_add(1, std::memory_order_relaxed);
        });
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (activeFired.load(std::memory_order_acquire) == 0 &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(5ms);
        }
        EXPECT_EQ(activeFired.load(std::memory_order_acquire), 1);
        EXPECT_FALSE(activeTimer->is_active());

        // Schedule a long timer right before clock destruction; destructor must cancel it cleanly.
        (void)clock.schedule_after(5s, [&cancelledFired]() {
            cancelledFired.fetch_add(1, std::memory_order_relaxed);
        });
    }

    EXPECT_EQ(cancelledFired.load(std::memory_order_acquire), 0);
}

TEST(SystemClockTest, CallbackCanScheduleAndCancelWithoutDeadlock) {
    SystemClock clock;
    std::atomic<bool> innerFired{false};
    std::shared_ptr<ITimer> selfTimer;
    selfTimer = clock.schedule_after(10ms, [&]() {
        if (selfTimer) {
            selfTimer->cancel();
        }
        auto inner = clock.schedule_after(10ms, [&]() {
            innerFired.store(true, std::memory_order_release);
        });
        (void)inner;
    });

    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!innerFired.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_TRUE(innerFired.load(std::memory_order_acquire));
}
