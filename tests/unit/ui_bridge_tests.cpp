#include "adapters/ui_bridge/UiBridge.hpp"
#include "application/model_manager.hpp"
#include "application/translation_coordinator.hpp"
#include "domain/contracts.hpp"
#include "domain/diagnostics.hpp"
#include "domain/translation.hpp"
#include "translation/prompt_builder.hpp"

#include <boost/json.hpp>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace st::adapters::ui_bridge;
using namespace st::application;
using namespace st::domain;
namespace json = boost::json;

class MemorySettingsStore final : public ISettingsStore {
public:
    Outcome<SettingsLoadResult> load() override {
        SettingsLoadResult res;
        res.settings = settings_;
        return Outcome<SettingsLoadResult>::ok(std::move(res));
    }
    Outcome<void> save(const Settings& settings) override {
        settings_ = settings;
        return Outcome<void>::ok();
    }
    Settings settings_;
};

class FakePromptBackend final : public IInferenceBackend {
public:
    Outcome<void> start(const ModelSnapshot&, DeviceMode, std::chrono::milliseconds) override {
        ++startCount;
        ready = true;
        return Outcome<void>::ok();
    }
    void stop() override { ready = false; }
    bool is_ready() const noexcept override { return ready; }

    Outcome<TranslationResult> translate(const TranslationRequest& req,
                                         std::function<void(std::string_view)> onDelta) override {
        ++translateCount;
        {
            std::unique_lock lock(mu);
            lastSourceLanguage = req.sourceLanguage;
            if (const auto* msgs = std::get_if<std::vector<ChatMessage>>(&req.payload);
                msgs && !msgs->empty()) {
                lastPrompt = (*msgs)[0].content;
            }
            if (blockTranslate) {
                entered = true;
                cv.notify_all();
                cv.wait(lock, [&] { return releaseTranslate || req.stopToken.stop_requested(); });
            }
        }
        if (req.stopToken.stop_requested()) {
            return Outcome<TranslationResult>::fail(DomainError{
                ErrorCode::Cancelled, "fake.translate", false, "cancelled"});
        }
        const std::string reply = "[" + req.sourceLanguage + "->" + req.targetLanguage + "]" + req.rawSourceText;
        if (onDelta) {
            onDelta(reply);
        }
        TranslationResult res;
        res.requestId = req.requestId;
        res.text = reply;
        res.finishReason = "stop";
        return Outcome<TranslationResult>::ok(res);
    }

    std::atomic<int> startCount{0};
    std::atomic<int> translateCount{0};
    std::atomic<bool> ready{false};
    std::mutex mu;
    std::condition_variable cv;
    bool blockTranslate{false};
    bool entered{false};
    bool releaseTranslate{false};
    std::string lastSourceLanguage;
    std::string lastPrompt;
};

class DirectBridgeSink final : public IResultSink {
public:
    DirectBridgeSink(UiBridge& bridge, std::uint64_t contentGen, std::string sourceText)
        : bridge_(bridge), contentGen_(contentGen), sourceText_(std::move(sourceText)) {}

    void on_queued(std::string_view reqId, uint64_t) override {
        bridge_.OnTranslationQueued(std::string(reqId), contentGen_, sourceText_);
    }
    void on_loading(std::string_view, uint64_t) override {}
    void on_delta(std::string_view reqId, uint64_t, std::string_view delta) override {
        bridge_.OnTranslationDelta(std::string(reqId), contentGen_, std::string(delta));
    }
    void on_done(std::string_view reqId, uint64_t, const TranslationResult& res) override {
        bridge_.OnTranslationDone(std::string(reqId), contentGen_, res.text, res.finishReason,
                                  res.timings.totalMs, res.fromCache);
        std::lock_guard lock(mu);
        done = true;
        cv.notify_all();
    }
    void on_failed(std::string_view reqId, uint64_t, const DomainError& err) override {
        bridge_.OnTranslationFailed(std::string(reqId), contentGen_, std::string(to_string(err.code)),
                                    err.safeMessage, err.retryable);
        std::lock_guard lock(mu);
        done = true;
        cv.notify_all();
    }
    bool wait_done() {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, std::chrono::seconds(3), [&] { return done; });
    }

    UiBridge& bridge_;
    std::uint64_t contentGen_;
    std::string sourceText_;
    std::mutex mu;
    std::condition_variable cv;
    bool done{false};
};

std::string make_msg(std::uint64_t gen, const std::string& reqId, const std::string& type,
                     json::object payload) {
    json::object env;
    env["protocolVersion"] = 1;
    env["uiGeneration"] = gen;
    env["requestId"] = reqId;
    env["type"] = type;
    env["payload"] = std::move(payload);
    return json::serialize(env);
}

bool wait_until(std::function<bool()> pred, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return pred();
}

}  // namespace

// T05 (A04): submit with newer draftRevision atomically updates draft & rejects stale flush.
TEST(UiBridgeTest, T05_AtomicSubmitBeatsStaleFlush) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::string submittedText;
    UiBridgeCallbacks cb;
    cb.onTranslationSubmit = [&](const std::string&, std::uint64_t, const std::string& src,
                                 const std::string&, const std::string&, bool,
                                 std::vector<TranslatedChunkRecord>) {
        submittedText = src;
    };
    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    bridge.HandleIncomingJson(1, make_msg(1, "f1", "session.flush", {
        {"sourceText", "old"},
        {"draftRevision", 1},
        {"draftResetToken", 0},
    }));
    EXPECT_EQ(bridge.draft().sourceText, "old");

    bridge.HandleIncomingJson(1, make_msg(1, "s1", "translation.submit", {
        {"sourceText", "new"},
        {"sourceLang", "auto"},
        {"targetLang", "简体中文"},
        {"draftRevision", 2},
        {"draftResetToken", 0},
    }));
    EXPECT_EQ(submittedText, "new");
    EXPECT_EQ(bridge.draft().sourceText, "new");
    EXPECT_EQ(bridge.draft().sourceLang, "自动检测");
    EXPECT_EQ(bridge.translationView().sourceText, "new");

    // Stale flush with lower draftRevision must NOT revert draft back to "old".
    bridge.HandleIncomingJson(1, make_msg(1, "f2", "session.flush", {
        {"sourceText", "old"},
        {"draftRevision", 1},
        {"draftResetToken", 0},
    }));
    EXPECT_EQ(bridge.draft().sourceText, "new");
}

// T06 (A03): host allocates unique task IDs across reconnects and drops stale events.
TEST(UiBridgeTest, T06_UniqueHostTaskIdsAndDropsStaleEvents) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::vector<std::string> sent;
    std::vector<std::string> taskIds;
    std::vector<std::uint64_t> taskGens;

    UiBridgeCallbacks cb;
    cb.sendJsonToWeb = [&](const std::string& msg) {
        sent.push_back(msg);
        return true;
    };
    cb.onTranslationSubmit = [&](const std::string& taskId, std::uint64_t cgen,
                                 const std::string&, const std::string&, const std::string&, bool,
                                 std::vector<TranslatedChunkRecord>) {
        taskIds.push_back(taskId);
        taskGens.push_back(cgen);
    };
    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    bridge.HandleIncomingJson(1, make_msg(1, "ui-1", "translation.submit", {
        {"sourceText", "Task A"},
        {"targetLang", "简体中文"},
    }));
    ASSERT_EQ(taskIds.size(), 1u);
    const std::string taskA = taskIds[0];
    const std::uint64_t genA = taskGens[0];

    // Duplicate submit while running is rejected (single active task gate).
    bridge.HandleIncomingJson(1, make_msg(1, "ui-2", "translation.submit", {
        {"sourceText", "Task A dup"},
        {"targetLang", "简体中文"},
    }));
    EXPECT_EQ(taskIds.size(), 1u);

    // Simulate cancel + reconnect with same frontend requestId "ui-1" -> unique host taskId.
    bridge.OnTranslationFailed(taskA, genA, "cancelled", "Cancelled", false);
    bridge.SetUiGeneration(2);
    bridge.HandleIncomingJson(2, make_msg(2, "ui-1", "translation.submit", {
        {"sourceText", "Task B"},
        {"targetLang", "简体中文"},
    }));
    ASSERT_EQ(taskIds.size(), 2u);
    const std::string taskB = taskIds[1];
    EXPECT_NE(taskA, taskB);

    const std::size_t beforeStale = sent.size();
    bridge.OnTranslationDelta(taskA, genA, "STALE");
    bridge.OnTranslationDone(taskA, genA, "STALE DONE", "stop", 10.0, false);
    EXPECT_EQ(sent.size(), beforeStale);
    EXPECT_EQ(bridge.translationView().requestId, taskB);
    EXPECT_EQ(bridge.translationView().status, "running");
    EXPECT_TRUE(bridge.translationView().confirmedText.empty());
}

// T07 (B01): cache hit preserves result in UiBridge snapshot with fromCache == true.
TEST(UiBridgeTest, T07_CacheHitUpdatesUiBridgeAndSnapshot) {
    auto backend = std::make_shared<FakePromptBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.loadDelayMilliseconds = 0;
    ModelSnapshot snap;
    snap.modelId = "m1";
    snap.configGeneration = 1;
    auto mgr = std::make_shared<ModelManager>(backend, clock, s, snap);
    TranslationCoordinator coord(mgr, clock);

    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::shared_ptr<DirectBridgeSink> lastSink;
    std::uint64_t reqGen = 0;
    UiBridgeCallbacks cb;
    std::unique_ptr<UiBridge> bridge;
    cb.onTranslationSubmit = [&](const std::string& taskId, std::uint64_t cgen,
                                 const std::string& src, const std::string& srcLang,
                                 const std::string& tgtLang, bool split,
                                 std::vector<TranslatedChunkRecord> prior) {
        lastSink = std::make_shared<DirectBridgeSink>(*bridge, cgen, src);
        ASSERT_TRUE(coord.submit_desktop(taskId, RequestSource::MainWindow, ++reqGen, src,
                                         tgtLang, lastSink, {}, split, srcLang,
                                         std::move(prior)).has_value());
    };
    bridge = std::make_unique<UiBridge>(store, diag, std::move(cb));
    bridge->SetUiGeneration(1);

    // First run A -> misses cache
    bridge->HandleIncomingJson(1, make_msg(1, "ui-1", "translation.submit", {
        {"sourceText", "Hello"},
        {"sourceLang", "英语"},
        {"targetLang", "简体中文"},
    }));
    ASSERT_TRUE(lastSink && lastSink->wait_done());
    EXPECT_FALSE(bridge->translationView().fromCache);
    EXPECT_EQ(backend->translateCount.load(), 1);

    // Second run A -> hits cache, backend translateCount unchanged, fromCache == true
    bridge->HandleIncomingJson(1, make_msg(1, "ui-2", "translation.submit", {
        {"sourceText", "Hello"},
        {"sourceLang", "英语"},
        {"targetLang", "简体中文"},
    }));
    ASSERT_TRUE(lastSink && lastSink->wait_done());
    EXPECT_EQ(backend->translateCount.load(), 1);
    EXPECT_EQ(bridge->translationView().status, "done");
    EXPECT_TRUE(bridge->translationView().fromCache);
    EXPECT_EQ(bridge->translationView().confirmedText, "[英语->简体中文]Hello");
    mgr->shutdown();
}

// T08 (A05): ClearSession/lock clears draft, result, cache, and drops late pre-clear writes.
TEST(UiBridgeTest, T08_ClearSessionDropsLateCallbackAndCacheWrite) {
    auto backend = std::make_shared<FakePromptBackend>();
    backend->blockTranslate = true;
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    s.model.loadDelayMilliseconds = 0;
    ModelSnapshot snap;
    snap.modelId = "m1";
    snap.configGeneration = 1;
    auto mgr = std::make_shared<ModelManager>(backend, clock, s, snap);
    TranslationCoordinator coord(mgr, clock);

    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::string activeTaskId;
    std::uint64_t activeContentGen = 0;
    std::shared_ptr<DirectBridgeSink> sink;
    UiBridgeCallbacks cb;
    std::unique_ptr<UiBridge> bridge;
    cb.onSessionCleared = [&](const std::string&) { coord.clear_cache(); };
    cb.onTranslationCancel = [&](const std::string& id) { coord.cancel(id); };
    cb.onTranslationSubmit = [&](const std::string& taskId, std::uint64_t cgen,
                                 const std::string& src, const std::string& srcLang,
                                 const std::string& tgtLang, bool split,
                                 std::vector<TranslatedChunkRecord> prior) {
        activeTaskId = taskId;
        activeContentGen = cgen;
        sink = std::make_shared<DirectBridgeSink>(*bridge, cgen, src);
        ASSERT_TRUE(coord.submit_desktop(taskId, RequestSource::MainWindow, 1, src,
                                         tgtLang, sink, {}, split, srcLang,
                                         std::move(prior)).has_value());
    };
    bridge = std::make_unique<UiBridge>(store, diag, std::move(cb));
    bridge->SetUiGeneration(1);

    bridge->HandleIncomingJson(1, make_msg(1, "ui-1", "translation.submit", {
        {"sourceText", "Secret text"},
        {"targetLang", "简体中文"},
    }));
    ASSERT_TRUE(wait_until([&] {
        std::lock_guard lock(backend->mu);
        return backend->entered;
    }));

    // Lock/clear session while request is in flight.
    bridge->ClearSession("session-lock", true);
    EXPECT_TRUE(bridge->draft().sourceText.empty());
    EXPECT_TRUE(bridge->translationView().sourceText.empty());
    EXPECT_TRUE(bridge->translationView().confirmedText.empty());
    EXPECT_EQ(coord.cache_size(), 0u);

    // Release backend so late callback arrives.
    {
        std::lock_guard lock(backend->mu);
        backend->releaseTranslate = true;
    }
    backend->cv.notify_all();
    ASSERT_TRUE(sink && sink->wait_done());

    // Simulate even a non-cancelled late OnTranslationDone from pre-clear generation.
    bridge->OnTranslationDone(activeTaskId, activeContentGen, "Secret leak", "stop", 5.0, false);

    EXPECT_TRUE(bridge->translationView().confirmedText.empty());
    EXPECT_EQ(coord.cache_size(), 0u);
    mgr->shutdown();
}

// B04: source language differentiates prompt and cache key for identical text.
TEST(UiBridgeTest, B04_SourceLanguageIsolatesPromptAndCache) {
    EXPECT_EQ(st::translation::normalize_source_language("auto"), "自动检测");
    EXPECT_EQ(st::translation::normalize_source_language(""), "自动检测");
    const auto pEn = st::translation::build_desktop_prompt("Gift", "简体中文", "英语");
    const auto pDe = st::translation::build_desktop_prompt("Gift", "简体中文", "德语");
    EXPECT_NE(pEn, pDe);
    EXPECT_NE(pEn.find("英语"), std::string::npos);
    EXPECT_NE(pDe.find("德语"), std::string::npos);

    auto backend = std::make_shared<FakePromptBackend>();
    auto clock = std::make_shared<FakeClock>();
    Settings s;
    ModelSnapshot snap;
    snap.modelId = "m1";
    snap.configGeneration = 1;
    auto mgr = std::make_shared<ModelManager>(backend, clock, s, snap);
    TranslationCoordinator coord(mgr, clock);

    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::shared_ptr<DirectBridgeSink> sink;
    UiBridgeCallbacks cb;
    std::unique_ptr<UiBridge> bridge;
    uint64_t gen = 0;
    cb.onTranslationSubmit = [&](const std::string& id, uint64_t cg, const std::string& src,
                                 const std::string& sl, const std::string& tl, bool,
                                 std::vector<TranslatedChunkRecord>) {
        sink = std::make_shared<DirectBridgeSink>(*bridge, cg, src);
        ASSERT_TRUE(coord.submit_desktop(id, RequestSource::MainWindow, ++gen, src, tl, sink, {},
                                         false, sl).has_value());
    };
    bridge = std::make_unique<UiBridge>(store, diag, std::move(cb));
    bridge->SetUiGeneration(1);

    bridge->HandleIncomingJson(1, make_msg(1, "ui-1", "translation.submit", {
        {"sourceText", "Gift"}, {"sourceLang", "英语"}, {"targetLang", "简体中文"},
    }));
    ASSERT_TRUE(sink && sink->wait_done());
    bridge->HandleIncomingJson(1, make_msg(1, "ui-2", "translation.submit", {
        {"sourceText", "Gift"}, {"sourceLang", "德语"}, {"targetLang", "简体中文"},
    }));
    ASSERT_TRUE(sink && sink->wait_done());
    EXPECT_EQ(backend->translateCount.load(), 2);
    EXPECT_EQ(coord.cache_size(), 2u);
    mgr->shutdown();
}

// B05: LoadCardTransfer preserves truncated/lowConfidenceOcr/targetLang/cancelled faithfully.
TEST(UiBridgeTest, B05_CardTransferPreservesRichMetadata) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    UiBridge bridge(store, diag, {});

    CardTransferPayload truncated;
    truncated.requestId = "card-1";
    truncated.sourceUtf8 = "Long source";
    truncated.translatedUtf8 = "Partial";
    truncated.sourceLang = "英语";
    truncated.targetLang = "日语";
    truncated.status = "done";
    truncated.finishReason = "length";
    truncated.truncated = true;
    truncated.lowConfidenceOcr = true;
    bridge.LoadCardTransfer(truncated);

    EXPECT_EQ(bridge.draft().sourceLang, "英语");
    EXPECT_EQ(bridge.draft().targetLang, "日语");
    EXPECT_EQ(bridge.translationView().finishReason, "length");
    EXPECT_TRUE(bridge.translationView().lowConfidenceOcr);
    EXPECT_EQ(bridge.translationView().status, "done");

    CardTransferPayload cancelled;
    cancelled.requestId = "card-2";
    cancelled.sourceUtf8 = "In flight";
    cancelled.translatedUtf8 = "Half";
    cancelled.status = "cancelled";
    cancelled.finishReason = "cancelled";
    bridge.LoadCardTransfer(cancelled);

    EXPECT_EQ(bridge.translationView().status, "cancelled");
    EXPECT_EQ(bridge.translationView().finishReason, "cancelled");
    EXPECT_EQ(bridge.translationView().confirmedText, "Half");
}

// C12: TruncateUtf8Safe never splits multi-byte UTF-8 and CountUtf16CodeUnits handles surrogate pairs.
TEST(UiBridgeTest, C12_SafeUtf8TruncationAndUtf16CursorCounts) {
    const std::string cjk = "你好世界";  // 4 chars * 3 bytes = 12 bytes
    EXPECT_EQ(TruncateUtf8Safe(cjk, 1), "");
    EXPECT_EQ(TruncateUtf8Safe(cjk, 2), "");
    EXPECT_EQ(TruncateUtf8Safe(cjk, 3), "你");
    EXPECT_EQ(TruncateUtf8Safe(cjk, 5), "你");
    EXPECT_EQ(TruncateUtf8Safe(cjk, 6), "你好");

    // 262144 boundary check with 3-byte CJK
    std::string big;
    while (big.size() < 262146) {
        big += "汉";
    }
    const std::string cut = TruncateUtf8Safe(big, 262144);
    EXPECT_LE(cut.size(), 262144u);
    EXPECT_EQ(cut.size() % 3u, 0u);

    // UTF-16 code units: "a" (1) + "你" (1) + "😀" (2) = 4
    EXPECT_EQ(CountUtf16CodeUnits("a你😀"), 4);
}

// T09 (B02): clipboard.write emits clipboard.result on success and busy failure.
TEST(UiBridgeTest, T09_ClipboardWriteEmitsResultAck) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::vector<json::object> sent;
    bool shouldFail = false;

    UiBridgeCallbacks cb;
    cb.sendJsonToWeb = [&](const std::string& msg) {
        boost::system::error_code ec;
        auto v = json::parse(msg, ec);
        if (!ec && v.is_object()) sent.push_back(v.as_object());
        return true;
    };
    cb.onClipboardWrite = [&](const std::string&) -> Outcome<void> {
        if (shouldFail) {
            return Outcome<void>::fail(DomainError{
                ErrorCode::Conflict, "clipboard.open", true, "剪贴板暂时不可用，原文已保留。"});
        }
        return Outcome<void>::ok();
    };
    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    bridge.HandleIncomingJson(1, make_msg(1, "clip-ok", "clipboard.write", {{"text", "hello"}}));
    ASSERT_EQ(sent.size(), 1u);
    EXPECT_EQ(sent[0].at("type").as_string(), "clipboard.result");
    EXPECT_TRUE(sent[0].at("payload").as_object().at("ok").as_bool());

    shouldFail = true;
    bridge.HandleIncomingJson(1, make_msg(1, "clip-fail", "clipboard.write", {{"text", "hello"}}));
    ASSERT_EQ(sent.size(), 2u);
    EXPECT_EQ(sent[1].at("type").as_string(), "clipboard.result");
    EXPECT_FALSE(sent[1].at("payload").as_object().at("ok").as_bool());
    EXPECT_EQ(std::string(sent[1].at("payload").as_object().at("errorMessage").as_string()),
              "剪贴板暂时不可用，原文已保留。");
}

// T10 (B03): independent settingsRevision merges non-conflicting sections and rolls back on save failure.
TEST(UiBridgeTest, T10_SettingsRevisionMergeAndRollbackOnSaveFailure) {
    struct FailSaveStore final : public ISettingsStore {
        Outcome<SettingsLoadResult> load() override {
            SettingsLoadResult r;
            r.settings = data;
            return Outcome<SettingsLoadResult>::ok(std::move(r));
        }
        Outcome<void> save(const Settings& s) override {
            if (failNext) {
                return Outcome<void>::fail(DomainError{
                    ErrorCode::SettingsWriteFailed, "save", true, "disk full"});
            }
            data = s;
            return Outcome<void>::ok();
        }
        Settings data;
        bool failNext{false};
    };

    FailSaveStore store;
    DiagnosticsRingBuffer diag(16);
    bool startupState = false;
    UiBridgeCallbacks cb;
    cb.onSetStartupEnabled = [&](bool en) -> Outcome<StartupRegistrationState> {
        startupState = en;
        StartupRegistrationState st;
        st.enabled = en;
        return Outcome<StartupRegistrationState>::ok(st);
    };
    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    const std::uint64_t initialSettingsRev = bridge.settingsRevision();
    // Bump general revision via model view update (must NOT bump settingsRevision).
    ModelUiView mv;
    mv.state = "ready";
    bridge.SetModelView(std::move(mv));
    EXPECT_EQ(bridge.settingsRevision(), initialSettingsRev);

    // Save with stale baseSettingsRevision in non-conflicting section succeeds!
    json::object patch1;
    patch1["protocolVersion"] = 1;
    patch1["uiGeneration"] = 1;
    patch1["requestId"] = "p1";
    patch1["type"] = "settings.patch";
    patch1["baseRevision"] = 1;
    patch1["baseSettingsRevision"] = initialSettingsRev;
    patch1["payload"] = json::object{{"window", json::object{{"theme", "dark"}}}};
    bridge.HandleIncomingJson(1, json::serialize(patch1));
    EXPECT_EQ(bridge.settings().window.theme, ThemeMode::Dark);
    EXPECT_EQ(bridge.settingsRevision(), initialSettingsRev + 1);

    // Save failure must roll back startup registration and preserve old settings.
    store.failNext = true;
    json::object patch2;
    patch2["protocolVersion"] = 1;
    patch2["uiGeneration"] = 1;
    patch2["requestId"] = "p2";
    patch2["type"] = "settings.patch";
    patch2["baseRevision"] = bridge.revision();
    patch2["baseSettingsRevision"] = bridge.settingsRevision();
    patch2["payload"] = json::object{{"startup", json::object{{"enabled", true}}}};
    bridge.HandleIncomingJson(1, json::serialize(patch2));
    EXPECT_FALSE(bridge.settings().startup.enabled);
    EXPECT_FALSE(startupState);
}

// T11 (B06): hotkey conflict rolls back to previous hotkey and populates hotkeyStatus.lastError.
TEST(UiBridgeTest, T11_HotkeyConflictRollsBackAndReportsStatus) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    UiBridgeCallbacks cb;
    cb.onApplyHotkey = [](const std::vector<std::string>&,
                          const std::string& vk) -> Outcome<std::string> {
        if (vk == "F9") {
            return Outcome<std::string>::fail(DomainError{
                ErrorCode::HotkeyConflict, "hk", true, "该组合已被其他程序占用，原快捷键仍可用。"});
        }
        return Outcome<std::string>::ok("Ctrl+Alt+" + vk);
    };
    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    json::object env;
    env["protocolVersion"] = 1;
    env["uiGeneration"] = 1;
    env["requestId"] = "hk1";
    env["type"] = "settings.patch";
    env["baseRevision"] = bridge.revision();
    env["baseSettingsRevision"] = bridge.settingsRevision();
    env["payload"] = json::object{
        {"screenshot", json::object{{"hotkeyModifiers", json::array{"control", "alt"}},
                                    {"hotkeyVirtualKey", "F9"}}}};
    bridge.HandleIncomingJson(1, json::serialize(env));
    EXPECT_EQ(bridge.settings().screenshot.hotkeyVirtualKey, "T");
    EXPECT_FALSE(bridge.hotkeyStatus().lastError.empty());

    // Unsupported key (e.g. "Escape") is rejected before calling onApplyHotkey.
    env["requestId"] = "hk2";
    env["payload"] = json::object{
        {"screenshot", json::object{{"hotkeyModifiers", json::array{"control"}},
                                    {"hotkeyVirtualKey", "Escape"}}}};
    bridge.HandleIncomingJson(1, json::serialize(env));
    EXPECT_EQ(bridge.settings().screenshot.hotkeyVirtualKey, "T");
}

// T12 (B07): model.validate passes candidate fileName and model.cancelSwitch runs callback.
TEST(UiBridgeTest, T12_CandidateValidateAndCancelSwitch) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::string validatedFile;
    bool cancelled = false;
    UiBridgeCallbacks cb;
    cb.onModelValidate = [&](const std::string&, const std::string& fn, const std::string&) {
        validatedFile = fn;
    };
    cb.onModelCancelSwitch = [&](const std::string&) { cancelled = true; };
    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    bridge.HandleIncomingJson(
        1, make_msg(1, "mv1", "model.validate", {{"fileName", "Hy-MT3-7B-Q4_K_M.gguf"}}));
    EXPECT_EQ(validatedFile, "Hy-MT3-7B-Q4_K_M.gguf");

    bridge.HandleIncomingJson(1, make_msg(1, "mcs1", "model.cancelSwitch", {}));
    EXPECT_TRUE(cancelled);
}

// C02: SendModelDelta emits lightweight state.delta without logs; diagnostics.refreshLogs delivers logs on demand.
TEST(UiBridgeTest, C02_ModelDeltaAndOnDemandDiagnosticsRefresh) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    diag.push(DiagnosticEntry{1, DiagnosticLevel::Info, "test_stage", ErrorCode::None, "hello diag log"});

    std::vector<std::string> sent;
    UiBridgeCallbacks cb;
    cb.sendJsonToWeb = [&](const std::string& jsonStr) {
        sent.push_back(jsonStr);
        return true;
    };
    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    // Non-diagnostics route snapshot omits heavy logs
    bridge.SetRoute("translator");
    bridge.SendSnapshot("snap-1");
    ASSERT_EQ(sent.size(), 1u);
    auto snapObj = json::parse(sent.back()).as_object();
    ASSERT_EQ(snapObj["type"].as_string(), "state.snapshot");
    const auto& snapDiag = snapObj["payload"].as_object()["diagnostics"].as_object();
    EXPECT_TRUE(snapDiag.at("recentLogs").as_array().empty());
    EXPECT_TRUE(snapDiag.at("logEntries").as_array().empty());

    // SendModelDelta emits lightweight state.delta with only model
    bridge.SendModelDelta("m-delta");
    ASSERT_EQ(sent.size(), 2u);
    auto deltaObj = json::parse(sent.back()).as_object();
    ASSERT_EQ(deltaObj["type"].as_string(), "state.delta");
    const auto& dp = deltaObj["payload"].as_object();
    EXPECT_TRUE(dp.contains("model"));
    EXPECT_FALSE(dp.contains("diagnostics"));
    EXPECT_FALSE(dp.contains("settings"));

    // diagnostics.refreshLogs delivers logs via state.delta on demand
    bridge.HandleIncomingJson(1, make_msg(1, "dr-1", "diagnostics.refreshLogs", {}));
    ASSERT_EQ(sent.size(), 3u);
    auto refObj = json::parse(sent.back()).as_object();
    ASSERT_EQ(refObj["type"].as_string(), "state.delta");
    const auto& refDiag = refObj["payload"].as_object()["diagnostics"].as_object();
    EXPECT_FALSE(refDiag.at("recentLogs").as_array().empty());
}

// C06 & C07: OCR health transitions, diagnostics.runOcrSelfTest routing, and build metadata serialization.
TEST(UiBridgeTest, C06_C07_OcrHealthSelfTestAndBuildMetadata) {
    MemorySettingsStore store;
    DiagnosticsRingBuffer diag(16);
    std::vector<std::string> sent;
    std::string selfTestReqId;

    UiBridgeCallbacks cb;
    cb.sendJsonToWeb = [&](const std::string& jsonStr) {
        sent.push_back(jsonStr);
        return true;
    };
    cb.onRunOcrSelfTest = [&](const std::string& reqId) {
        selfTestReqId = reqId;
    };

    UiBridge bridge(store, diag, std::move(cb));
    bridge.SetUiGeneration(1);

    BuildMetadataView meta;
    meta.buildCommit = "abc123def456";
    meta.buildDirty = true;
    meta.buildTimestampUtc = "2026-12-20T08:00:00Z";
    meta.webBuildId = "feedface1234";
    bridge.SetBuildMetadata(meta);

    // assets_ready transition
    OcrHealthView h;
    h.ocrAvailable = true;
    h.ocrStatus = "assets_ready";
    bridge.SetOcrHealth(h);
    bridge.SendDiagnosticsDelta("ocr-1");
    ASSERT_EQ(sent.size(), 1u);
    {
        auto obj = json::parse(sent.back()).as_object();
        const auto& d = obj["payload"].as_object()["diagnostics"].as_object();
        EXPECT_EQ(d.at("ocrStatus").as_string(), "assets_ready");
        EXPECT_EQ(d.at("buildCommit").as_string(), "abc123def456");
        EXPECT_TRUE(d.at("buildDirty").as_bool());
        EXPECT_EQ(d.at("webBuildId").as_string(), "feedface1234");
    }

    // start_failed transition
    h.ocrStatus = "start_failed";
    h.ocrLastError = "OcrWorker exited";
    h.ocrLastErrorAtIso = "2026-12-20T08:01:00Z";
    bridge.SetOcrHealth(h);
    bridge.SendDiagnosticsDelta("ocr-2");
    {
        auto obj = json::parse(sent.back()).as_object();
        const auto& d = obj["payload"].as_object()["diagnostics"].as_object();
        EXPECT_EQ(d.at("ocrStatus").as_string(), "start_failed");
        EXPECT_EQ(d.at("ocrLastError").as_string(), "OcrWorker exited");
    }

    // last_ok transition
    h.ocrStatus = "last_ok";
    h.ocrLastError.clear();
    h.ocrLastSuccessAtIso = "2026-12-20T08:02:00Z";
    bridge.SetOcrHealth(h);
    bridge.SendDiagnosticsDelta("ocr-3");
    {
        auto obj = json::parse(sent.back()).as_object();
        const auto& d = obj["payload"].as_object()["diagnostics"].as_object();
        EXPECT_EQ(d.at("ocrStatus").as_string(), "last_ok");
        EXPECT_TRUE(d.at("ocrLastError").is_null());
        EXPECT_EQ(d.at("ocrLastSuccessAtIso").as_string(), "2026-12-20T08:02:00Z");
    }

    // diagnostics.runOcrSelfTest routing
    bridge.HandleIncomingJson(1, make_msg(1, "st-99", "diagnostics.runOcrSelfTest", {}));
    EXPECT_EQ(selfTestReqId, "st-99");

    // Non-log diagnostics deltas must omit logEntries/recentLogs so UI never wipes loaded logs
    bridge.SendDiagnosticsDelta("ocr-no-logs", false);
    {
        auto obj = json::parse(sent.back()).as_object();
        const auto& d = obj["payload"].as_object()["diagnostics"].as_object();
        EXPECT_FALSE(d.contains("logEntries"));
        EXPECT_FALSE(d.contains("recentLogs"));
    }
}
