#include "application/model_manager.hpp"
#include "application/translation_coordinator.hpp"
#include "domain/clock.hpp"
#include "domain/selection.hpp"
#include "translation/fake_inference_backend.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

using namespace st::application;
using namespace st::domain;
using namespace st::translation;
using namespace std::chrono_literals;

namespace {

class SyncSink final : public IResultSink {
public:
    void on_queued(std::string_view, uint64_t) override {}
    void on_loading(std::string_view, uint64_t) override {}
    void on_delta(std::string_view, uint64_t, std::string_view) override {}
    void on_done(std::string_view, uint64_t, const TranslationResult& r) override {
        {
            std::lock_guard lock(m_);
            done = true;
            result = r;
        }
        cv_.notify_all();
    }
    void on_failed(std::string_view, uint64_t, const DomainError&) override {
        {
            std::lock_guard lock(m_);
            failed = true;
        }
        cv_.notify_all();
    }
    bool wait(std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock lock(m_);
        return cv_.wait_for(lock, timeout, [&] { return done || failed; });
    }

    std::mutex m_;
    std::condition_variable cv_;
    bool done{false};
    bool failed{false};
    TranslationResult result;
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

}  // namespace

TEST(SelectionDedupeTest, SuppressesSameTextWithinTwoSecondsAndAllowsAfterReset) {
    FakeClock clock;
    SelectionDedupe dedupe;

    EXPECT_FALSE(dedupe.should_accept("", SelectionTriggerMode::Drag, clock.now()));
    EXPECT_TRUE(dedupe.should_accept("hello", SelectionTriggerMode::Drag, clock.now()));
    EXPECT_FALSE(dedupe.should_accept("hello", SelectionTriggerMode::Drag, clock.now()));

    // Different mode is accepted
    EXPECT_TRUE(dedupe.should_accept("hello", SelectionTriggerMode::Hover, clock.now()));

    clock.advance(1999ms);
    EXPECT_FALSE(dedupe.should_accept("hello", SelectionTriggerMode::Hover, clock.now()));

    clock.advance(2ms);
    EXPECT_TRUE(dedupe.should_accept("hello", SelectionTriggerMode::Hover, clock.now()));

    dedupe.reset();
    EXPECT_TRUE(dedupe.should_accept("hello", SelectionTriggerMode::Hover, clock.now()));
}

TEST(CardAutoDismissTest, ClampsBetweenSixAndTwentySeconds) {
    EXPECT_EQ(compute_card_auto_dismiss_ms(0), 6000);
    EXPECT_EQ(compute_card_auto_dismiss_ms(100), 10000);
    EXPECT_EQ(compute_card_auto_dismiss_ms(500), 20000);
}

TEST(SelectionCacheTest, DragAndHoverShareCacheAndInvalidateOnModelSwitch) {
    auto backend = std::make_shared<FakeInferenceBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.idleUnloadSeconds = 10;
    ModelSnapshot snap1{LocationMode::ApplicationDirectory, "models", "Hy-MT3-1.8B-Q8_0.gguf", true, "hy-mt3-1.8b", 1};
    auto mgr = std::make_shared<ModelManager>(backend, clock, s, snap1);
    TranslationCoordinator coord(mgr, clock);

    auto s1 = std::make_shared<SyncSink>();
    ASSERT_TRUE(coord.submit_desktop("sel-1", RequestSource::DragSelection, 1, "Save", "简体中文", s1).has_value());
    ASSERT_TRUE(s1->wait());
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Ready; }));
    EXPECT_EQ(backend->start_count(), 1);

    clock->advance(11s);
    ASSERT_TRUE(wait_until([&] { return mgr->state() == ModelState::Unloaded; }));

    // Hover hit without waking model
    auto s2 = std::make_shared<SyncSink>();
    ASSERT_TRUE(coord.submit_desktop("sel-2", RequestSource::HoverSelection, 2, "Save", "简体中文", s2).has_value());
    EXPECT_TRUE(s2->done);
    EXPECT_EQ(s2->result.finishReason, "cache_hit");
    EXPECT_EQ(backend->start_count(), 1);
    EXPECT_EQ(mgr->state(), ModelState::Unloaded);

    // Model switch increments configGeneration -> cache miss
    ModelSnapshot snap2{LocationMode::ApplicationDirectory, "models", "Hy-MT3-7B-Q4_K_M.gguf", true, "hy-mt3-7b", 1};
    ASSERT_TRUE(mgr->begin_model_switch(snap2, false).has_value());

    auto s3 = std::make_shared<SyncSink>();
    ASSERT_TRUE(coord.submit_desktop("sel-3", RequestSource::DragSelection, 3, "Save", "简体中文", s3).has_value());
    ASSERT_TRUE(s3->wait());
    EXPECT_NE(s3->result.finishReason, "cache_hit");
    EXPECT_EQ(backend->start_count(), 2);
}
