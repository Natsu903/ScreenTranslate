#pragma once

#include "application/translation_coordinator.hpp"
#include "domain/diagnostics.hpp"
#include "domain/settings.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace st::adapters::http {

struct LocalApiRuntimeConfig {
    bool enabled{false};
    std::string bindAddress{"127.0.0.1"};
    std::uint16_t port{17863};
    std::vector<std::string> allowedOrigins;
    int requestsPerSecond{5};
    int burstRequests{8};
    std::string apiKey;
    std::string activeModelId;
    bool hasValidModel{false};
    std::string modelStateString{"unloaded"};
    bool pauseAutoLoad{false};
};

/// Local OpenAI-compatible HTTP/SSE server bound strictly to 127.0.0.1 (§10).
class LocalApiServer {
public:
    static constexpr std::size_t kMaxHeaderBytes = 16 * 1024;
    static constexpr std::size_t kMaxBodyBytes = 256 * 1024;
    static constexpr std::size_t kMaxConcurrentConnections = 32;

    LocalApiServer(std::shared_ptr<st::application::TranslationCoordinator> coordinator,
                   st::domain::DiagnosticsRingBuffer& diagnostics);
    ~LocalApiServer();

    LocalApiServer(const LocalApiServer&) = delete;
    LocalApiServer& operator=(const LocalApiServer&) = delete;

    /// Starts (or restarts if port changed) the loopback listener.
    /// Returns false on port conflict (last_error_code() == "port_busy").
    bool Start(const LocalApiRuntimeConfig& config);

    /// Stops accepting new connections immediately; lets active requests finish boundedly.
    void Stop();

    /// Updates runtime config (allowed origins, active model ID/state, API key) without rebinding.
    void UpdateConfig(const LocalApiRuntimeConfig& config);

    [[nodiscard]] bool is_listening() const noexcept { return listening_.load(); }
    [[nodiscard]] std::uint16_t port() const noexcept { return boundPort_.load(); }
    [[nodiscard]] std::string last_error_code() const;
    [[nodiscard]] std::string last_error_message() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::shared_ptr<st::application::TranslationCoordinator> coordinator_;
    st::domain::DiagnosticsRingBuffer& diagnostics_;

    std::atomic<bool> listening_{false};
    std::atomic<std::uint16_t> boundPort_{0};
    mutable std::mutex errorMutex_;
    std::string lastErrorCode_;
    std::string lastErrorMessage_;
};

}  // namespace st::adapters::http
