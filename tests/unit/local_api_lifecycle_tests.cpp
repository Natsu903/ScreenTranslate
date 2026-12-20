#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "adapters/http/LocalApiServer.hpp"
#include "application/model_manager.hpp"
#include "application/translation_coordinator.hpp"
#include "domain/clock.hpp"
#include "domain/diagnostics.hpp"
#include "domain/model.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

using namespace st::adapters::http;
using namespace st::application;
using namespace st::domain;
using namespace std::chrono_literals;

namespace {

uint16_t pick_free_loopback_port() {
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return 0;
    }
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return 0;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::closesocket(s);
        return 0;
    }
    int len = sizeof(addr);
    uint16_t port = 0;
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        port = ::ntohs(addr.sin_port);
    }
    ::closesocket(s);
    return port;
}

std::string send_raw_http_request(uint16_t port, const std::string& rawReq, int timeoutMs = 3000) {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return {};
    }
    DWORD tv = static_cast<DWORD>(timeoutMs);
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::closesocket(s);
        return {};
    }
    ::send(s, rawReq.data(), static_cast<int>(rawReq.size()), 0);

    std::string response;
    char buf[2048];
    for (;;) {
        const int n = ::recv(s, buf, static_cast<int>(sizeof(buf)), 0);
        if (n <= 0) {
            break;
        }
        response.append(buf, static_cast<std::size_t>(n));
    }
    ::closesocket(s);
    return response;
}

class ApiBlockingBackend final : public IInferenceBackend {
public:
    std::mutex mutex;
    std::condition_variable cv;
    bool apiEntered{false};
    std::atomic<bool> ready{false};
    std::atomic<bool> apiCancelled{false};

    Outcome<void> start(const ModelSnapshot&, DeviceMode, std::chrono::milliseconds) override {
        ready.store(true, std::memory_order_release);
        return Outcome<void>::ok();
    }

    void stop() override {
        ready.store(false, std::memory_order_release);
    }

    [[nodiscard]] bool is_ready() const noexcept override {
        return ready.load(std::memory_order_acquire);
    }

    Outcome<TranslationResult> translate(
        const TranslationRequest& request,
        std::function<void(std::string_view delta)> onDelta) override {
        if (request.source == RequestSource::LocalApi) {
            {
                std::lock_guard lock(mutex);
                apiEntered = true;
            }
            cv.notify_all();
            while (!request.stopToken.stop_requested()) {
                std::this_thread::sleep_for(10ms);
            }
            apiCancelled.store(true, std::memory_order_release);
            return Outcome<TranslationResult>::fail(DomainError{
                ErrorCode::Cancelled, "api.blocking", false, "API request cancelled."});
        }

        if (onDelta) {
            onDelta("desktop-ok");
        }
        TranslationResult res;
        res.requestId = request.requestId;
        res.text = "desktop-ok";
        res.finishReason = "stop";
        return Outcome<TranslationResult>::ok(std::move(res));
    }
};

class SimpleSink final : public IResultSink {
public:
    void on_queued(std::string_view, uint64_t) override {}
    void on_loading(std::string_view, uint64_t) override {}
    void on_delta(std::string_view, uint64_t, std::string_view) override {}
    void on_done(std::string_view, uint64_t, const TranslationResult& result) override {
        {
            std::lock_guard lock(mutex);
            done = true;
            text = result.text;
        }
        cv.notify_all();
    }
    void on_failed(std::string_view, uint64_t, const DomainError&) override {
        {
            std::lock_guard lock(mutex);
            failed = true;
        }
        cv.notify_all();
    }
    bool wait_done(std::chrono::milliseconds timeout = 3000ms) {
        std::unique_lock lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return done || failed; });
    }

    std::mutex mutex;
    std::condition_variable cv;
    bool done{false};
    bool failed{false};
    std::string text;
};

}  // namespace

TEST(LocalApiLifecycleTest, T17_StopCancelsOnlyApiRequestsAndAllowsCleanRestart) {
    const uint16_t port = pick_free_loopback_port();
    ASSERT_NE(port, 0u);

    auto backend = std::make_shared<ApiBlockingBackend>();
    auto clock = std::make_shared<SystemClock>();
    Settings s;
    s.model.idleUnloadSeconds = 60;
    ModelSnapshot snap{LocationMode::ApplicationDirectory, "models", "test.gguf", true, "test-model", 1};

    auto mgr = std::make_shared<ModelManager>(backend, clock, s, snap);
    auto coord = std::make_shared<TranslationCoordinator>(mgr, clock);
    DiagnosticsRingBuffer diagnostics;
    LocalApiServer server(coord, diagnostics);

    LocalApiRuntimeConfig cfg;
    cfg.enabled = true;
    cfg.port = port;
    cfg.apiKey = "test-secret-key";
    cfg.activeModelId = "test-model";
    cfg.hasValidModel = true;
    cfg.modelStateString = "ready";
    cfg.requestsPerSecond = 20;
    cfg.burstRequests = 20;

    ASSERT_TRUE(server.Start(cfg));
    ASSERT_TRUE(server.is_listening());

    const std::string body =
        R"({"model":"test-model","stream":false,"messages":[{"role":"user","content":"Hello"}]})";
    const std::string rawReq =
        "POST /v1/chat/completions HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
        "Authorization: Bearer test-secret-key\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: close\r\n\r\n" + body;

    std::string apiResponse;
    std::thread clientThread([&]() {
        apiResponse = send_raw_http_request(port, rawReq, 5000);
    });

    // Wait until the API request is actively running in the backend.
    {
        std::unique_lock lock(backend->mutex);
        ASSERT_TRUE(backend->cv.wait_for(lock, 3000ms, [&] { return backend->apiEntered; }));
    }

    // Queue a concurrent desktop request behind the blocked API request.
    auto desktopSink = std::make_shared<SimpleSink>();
    ASSERT_TRUE(coord->submit_desktop(
        "desktop-1", RequestSource::MainWindow, 1, "Hi", "简体中文", desktopSink).has_value());

    // Stop the HTTP server: must cancel API request promptly without cancelling desktop task.
    const auto stopStart = std::chrono::steady_clock::now();
    server.Stop();
    const auto stopElapsed = std::chrono::steady_clock::now() - stopStart;
    EXPECT_LT(stopElapsed, 2000ms);
    EXPECT_FALSE(server.is_listening());
    EXPECT_TRUE(backend->apiCancelled.load(std::memory_order_acquire));

    clientThread.join();

    // Desktop task must still finish cleanly with success.
    ASSERT_TRUE(desktopSink->wait_done(3000ms));
    EXPECT_TRUE(desktopSink->done);
    EXPECT_FALSE(desktopSink->failed);
    EXPECT_EQ(desktopSink->text, "desktop-ok");

    // Restarting server must work cleanly and serve /health.
    ASSERT_TRUE(server.Start(cfg));
    ASSERT_TRUE(server.is_listening());
    const std::string healthReq =
        "GET /health HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
        "Connection: close\r\n\r\n";
    const std::string healthResp = send_raw_http_request(port, healthReq, 2000);
    EXPECT_NE(healthResp.find("200 OK"), std::string::npos);
    EXPECT_NE(healthResp.find("\"status\":\"ok\""), std::string::npos);

    server.Stop();
    mgr->shutdown();
}
