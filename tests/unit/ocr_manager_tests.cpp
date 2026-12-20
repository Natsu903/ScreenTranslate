#include "application/ocr_manager.hpp"
#include "domain/clock.hpp"
#include "translation/fake_inference_backend.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <thread>

using namespace st::application;
using namespace st::domain;
using namespace st::translation;
using namespace std::chrono_literals;

namespace {

class FakeOcrEngine final : public IOcrEngine {
public:
    bool emitDetected{true};
    OcrResult nextResult;
    bool failOnRecognize{false};
    int recognizeCount{0};
    int shutdownCount{0};

    Outcome<OcrResult> recognize(
        const OcrRequest& request,
        const std::function<void(std::size_t)>& onTextDetected) override {
        ++recognizeCount;
        if (request.stopToken.stop_requested()) {
            return Outcome<OcrResult>::fail(DomainError{ErrorCode::Cancelled, "fake.ocr", false, "Cancelled."});
        }
        if (failOnRecognize) {
            if (emitDetected && onTextDetected) {
                onTextDetected(1);
            }
            return Outcome<OcrResult>::fail(DomainError{ErrorCode::OcrModelMissing, "fake.ocr", false, "Failed."});
        }
        if (emitDetected && onTextDetected) {
            onTextDetected(nextResult.lines.size());
        }
        OcrResult out = nextResult;
        out.generation = request.generation;
        return Outcome<OcrResult>::ok(std::move(out));
    }

    void shutdown() override { ++shutdownCount; }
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

TEST(OcrManagerTest, IdleTimerShutsDownEngineAfterConfiguredSeconds) {
    auto engine = std::make_shared<FakeOcrEngine>();
    engine->nextResult.lines.push_back(OcrLine{"Hello", {0, 0, 50, 20}, 0.95F, false});
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.screenshot.ocrIdleSeconds = 15;
    s.screenshot.preloadDuringRecognition = false;

    auto mgr = std::make_shared<ModelManager>(backend, clock, s, default_snap());
    OcrManager ocr(engine, mgr, clock, s);

    CapturedRegion reg{10, 10, 40, std::vector<uint8_t>(400, 0)};
    std::stop_source ss;
    auto out = ocr.recognize(ocr.next_generation(), reg, ss.get_token());
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(out.value().preloadToken, 0u);
    EXPECT_EQ(engine->shutdownCount, 0);

    clock->advance(14s);
    EXPECT_EQ(engine->shutdownCount, 0);
    clock->advance(2s);
    EXPECT_EQ(engine->shutdownCount, 1);
}

TEST(OcrManagerTest, PreloadTokenRevokedOnEmptyOrErrorAndStopsNewModel) {
    auto engine = std::make_shared<FakeOcrEngine>();
    engine->emitDetected = true;
    engine->failOnRecognize = true;

    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.screenshot.preloadDuringRecognition = true;

    auto mgr = std::make_shared<ModelManager>(backend, clock, s, default_snap());
    OcrManager ocr(engine, mgr, clock, s);

    CapturedRegion reg{10, 10, 40, std::vector<uint8_t>(400, 0)};
    std::stop_source ss;
    auto out = ocr.recognize(ocr.next_generation(), reg, ss.get_token());
    ASSERT_FALSE(out.has_value());

    // Since model was started only by preload and revoked, it must return to Unloaded.
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Unloaded; }));
}

TEST(OcrManagerTest, PreloadTokenConsumedKeepsModelAliveForTranslation) {
    auto engine = std::make_shared<FakeOcrEngine>();
    engine->nextResult.lines.push_back(OcrLine{"Save changes", {0, 0, 80, 20}, 0.98F, false});

    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.screenshot.preloadDuringRecognition = true;
    s.model.idleUnloadSeconds = 30;

    auto mgr = std::make_shared<ModelManager>(backend, clock, s, default_snap());
    OcrManager ocr(engine, mgr, clock, s);

    CapturedRegion reg{10, 10, 40, std::vector<uint8_t>(400, 0)};
    std::stop_source ss;
    auto out = ocr.recognize(ocr.next_generation(), reg, ss.get_token());
    ASSERT_TRUE(out.has_value());
    EXPECT_NE(out.value().preloadToken, 0u);
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Ready; }));

    // Even after 60s while preload token is held, model stays Ready
    clock->advance(60s);
    EXPECT_EQ(mgr->state(), ModelState::Ready);

    // Releasing as consumed starts normal idle timer
    ocr.release_preload(out.value().preloadToken, true);
    clock->advance(31s);
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Unloaded; }));
}

TEST(OcrManagerTest, T04_SuspendAndResumeIsRecoverableWhileShutdownIsPermanent) {
    auto engine = std::make_shared<FakeOcrEngine>();
    engine->nextResult.lines.push_back(OcrLine{"Hello world", {0, 0, 80, 20}, 0.95F, false});
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.screenshot.ocrIdleSeconds = 15;
    s.screenshot.preloadDuringRecognition = false;

    auto mgr = std::make_shared<ModelManager>(backend, clock, s, default_snap());
    OcrManager ocr(engine, mgr, clock, s);

    CapturedRegion reg{10, 10, 40, std::vector<uint8_t>(400, 0)};
    std::stop_source ss1;
    auto r1 = ocr.recognize(ocr.next_generation(), reg, ss1.get_token());
    ASSERT_TRUE(r1.has_value());
    EXPECT_EQ(engine->recognizeCount, 1);

    // Suspend terminates engine and rejects new recognize calls.
    ocr.suspend();
    EXPECT_GE(engine->shutdownCount, 1);
    std::stop_source ssSusp;
    auto rSusp = ocr.recognize(ocr.next_generation(), reg, ssSusp.get_token());
    ASSERT_FALSE(rSusp.has_value());
    EXPECT_EQ(rSusp.error().code, ErrorCode::Cancelled);

    // Repeated resume is idempotent and does not proactively start engine or model.
    ocr.resume();
    ocr.resume();
    EXPECT_EQ(engine->recognizeCount, 1);
    EXPECT_EQ(backend->start_count(), 0);

    // Same image recognizes cleanly after resume.
    std::stop_source ss2;
    auto r2 = ocr.recognize(ocr.next_generation(), reg, ss2.get_token());
    ASSERT_TRUE(r2.has_value());
    EXPECT_EQ(engine->recognizeCount, 2);

    // Permanent shutdown remains rejected even if resume() is called afterwards.
    ocr.shutdown();
    ocr.resume();
    std::stop_source ss3;
    auto r3 = ocr.recognize(ocr.next_generation(), reg, ss3.get_token());
    ASSERT_FALSE(r3.has_value());
    EXPECT_EQ(r3.error().code, ErrorCode::Cancelled);
}

namespace {

class BlockingOcrEngine final : public IOcrEngine {
public:
    std::mutex mutex;
    std::condition_variable cv;
    bool entered{false};
    bool release{false};
    int shutdownCount{0};

    Outcome<OcrResult> recognize(
        const OcrRequest& request,
        const std::function<void(std::size_t)>& onTextDetected) override {
        if (onTextDetected) {
            onTextDetected(1);
        }
        std::stop_callback wakeOnStop(request.stopToken, [this]() {
            {
                std::lock_guard lock(mutex);
            }
            cv.notify_all();
        });
        {
            std::unique_lock lock(mutex);
            entered = true;
            cv.notify_all();
            cv.wait(lock, [&] { return release || request.stopToken.stop_requested(); });
        }
        if (request.stopToken.stop_requested()) {
            return Outcome<OcrResult>::fail(DomainError{
                ErrorCode::Cancelled, "blocking.ocr", false, "Cancelled by suspend."});
        }
        OcrResult out;
        out.generation = request.generation;
        out.lines.push_back(OcrLine{"Text", {0, 0, 40, 20}, 0.9F, false});
        return Outcome<OcrResult>::ok(std::move(out));
    }

    void shutdown() override { ++shutdownCount; }
};

}  // namespace

TEST(OcrManagerTest, T04_SuspendDuringInFlightOcrCancelsJobAndRevokesPreloadOnce) {
    auto engine = std::make_shared<BlockingOcrEngine>();
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.screenshot.preloadDuringRecognition = true;

    auto mgr = std::make_shared<ModelManager>(backend, clock, s, default_snap());
    OcrManager ocr(engine, mgr, clock, s);

    CapturedRegion reg{10, 10, 40, std::vector<uint8_t>(400, 0)};
    std::stop_source ss;
    Outcome<OcrOutcome> jobRes = Outcome<OcrOutcome>::fail(DomainError{ErrorCode::None, "", false, ""});
    std::thread worker([&]() {
        jobRes = ocr.recognize(ocr.next_generation(), reg, ss.get_token());
    });

    {
        std::unique_lock lock(engine->mutex);
        ASSERT_TRUE(engine->cv.wait_for(lock, 2000ms, [&] { return engine->entered; }));
    }

    // Suspend while OCR is blocked after detecting text and acquiring preload.
    ocr.suspend();
    worker.join();

    ASSERT_FALSE(jobRes.has_value());
    EXPECT_EQ(jobRes.error().code, ErrorCode::Cancelled);
    EXPECT_GE(engine->shutdownCount, 1);

    // Preload token was revoked, so model returns to Unloaded.
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Unloaded; }));

    // Resume allows subsequent work cleanly.
    ocr.resume();
    EXPECT_EQ(mgr->state(), ModelState::Unloaded);
}
