#include "LocalApiServer.hpp"
#include "domain/logger.hpp"
#include "translation/openai_protocol.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <optional>
#include <unordered_map>
#include <utility>

namespace st::adapters::http {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace bhttp = beast::http;
namespace json = boost::json;
using tcp = asio::ip::tcp;

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool ConstantTimeEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size() || a.empty()) {
        return false;
    }
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

std::string MakeErrorJson(std::string_view message, std::string_view type,
                          std::string_view code, std::optional<std::string_view> param = std::nullopt) {
    json::object err;
    err["message"] = message;
    err["type"] = type;
    err["param"] = param.has_value() ? json::value(*param) : json::value(nullptr);
    err["code"] = code.empty() ? json::value(nullptr) : json::value(code);

    json::object root;
    root["error"] = std::move(err);
    return json::serialize(root);
}

class TokenBucket {
public:
    void Configure(int ratePerSec, int burst) {
        std::lock_guard lock(mutex_);
        rate_ = static_cast<double>(std::max(1, ratePerSec));
        capacity_ = static_cast<double>(std::max(1, burst));
        tokens_ = std::min(tokens_, capacity_);
        if (!initialized_) {
            tokens_ = capacity_;
            lastRefill_ = std::chrono::steady_clock::now();
            initialized_ = true;
        }
    }

    bool TryConsume() {
        std::lock_guard lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        if (!initialized_) {
            tokens_ = capacity_;
            lastRefill_ = now;
            initialized_ = true;
        }
        const double elapsed =
            std::chrono::duration<double>(now - lastRefill_).count();
        tokens_ = std::min(capacity_, tokens_ + elapsed * rate_);
        lastRefill_ = now;
        if (tokens_ >= 1.0) {
            tokens_ -= 1.0;
            return true;
        }
        return false;
    }

private:
    std::mutex mutex_;
    double rate_{5.0};
    double capacity_{8.0};
    double tokens_{8.0};
    bool initialized_{false};
    std::chrono::steady_clock::time_point lastRefill_{};
};

class HttpResultSink final : public st::domain::IResultSink {
public:
    void on_queued(std::string_view, uint64_t) override {}
    void on_loading(std::string_view, uint64_t) override {}

    void on_delta(std::string_view, uint64_t, std::string_view delta) override {
        std::lock_guard lock(mutex_);
        deltas_.emplace_back(delta);
        startedStreaming_ = true;
        cv_.notify_all();
    }

    void on_done(std::string_view, uint64_t,
                 const st::domain::TranslationResult& result) override {
        std::lock_guard lock(mutex_);
        result_ = result;
        done_ = true;
        cv_.notify_all();
    }

    void on_failed(std::string_view, uint64_t,
                   const st::domain::DomainError& error) override {
        std::lock_guard lock(mutex_);
        error_ = error;
        done_ = true;
        cv_.notify_all();
    }

    void WaitForStartOrDone(std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex_);
        cv_.wait_for(lock, timeout, [this]() { return startedStreaming_ || done_; });
    }

    void WaitForDone(std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex_);
        cv_.wait_for(lock, timeout, [this]() { return done_; });
    }

    void WaitForMoreDeltasOrDone(std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex_);
        cv_.wait_for(lock, timeout, [this]() { return done_ || !deltas_.empty(); });
    }

    bool HasStartedOrDone() const {
        std::lock_guard lock(mutex_);
        return startedStreaming_ || done_;
    }

    bool HasPendingDeltas() const {
        std::lock_guard lock(mutex_);
        return !deltas_.empty();
    }

    std::vector<std::string> DrainDeltas() {
        std::lock_guard lock(mutex_);
        std::vector<std::string> out;
        out.swap(deltas_);
        return out;
    }

    bool IsDone() const {
        std::lock_guard lock(mutex_);
        return done_;
    }

    std::optional<st::domain::TranslationResult> GetResult() const {
        std::lock_guard lock(mutex_);
        return result_;
    }

    std::optional<st::domain::DomainError> GetError() const {
        std::lock_guard lock(mutex_);
        return error_;
    }

    std::mutex& mutex() { return mutex_; }
    std::condition_variable& cv() { return cv_; }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<std::string> deltas_;
    bool startedStreaming_{false};
    bool done_{false};
    std::optional<st::domain::TranslationResult> result_;
    std::optional<st::domain::DomainError> error_;
};

}  // namespace

struct LocalApiServer::Impl {
    struct WorkerEntry {
        std::uint64_t id{0};
        std::shared_ptr<tcp::socket> socket;
        std::string requestId;
        std::shared_ptr<HttpResultSink> sink;
        std::atomic<bool> finished{false};
        std::thread thread;
    };

    asio::io_context ioc{1};
    std::unique_ptr<tcp::acceptor> acceptor;
    std::jthread ioThread;
    std::atomic<bool> stopping{false};

    std::mutex workersMutex;
    std::uint64_t nextWorkerId{1};
    std::unordered_map<std::uint64_t, std::shared_ptr<WorkerEntry>> workers;

    mutable std::mutex configMutex;
    LocalApiRuntimeConfig config;
    TokenBucket rateLimiter;
    std::atomic<std::uint64_t> reqCounter{0};

    void ReapFinishedWorkersLocked(std::vector<std::thread>& toJoin) {
        for (auto it = workers.begin(); it != workers.end();) {
            if (it->second && it->second->finished.load(std::memory_order_acquire)) {
                if (it->second->thread.joinable()) {
                    toJoin.push_back(std::move(it->second->thread));
                }
                it = workers.erase(it);
            } else {
                ++it;
            }
        }
    }

    void CloseSocketQuietly(const std::shared_ptr<tcp::socket>& sock) {
        if (!sock) {
            return;
        }
        beast::error_code ec;
        if (sock->is_open()) {
            sock->shutdown(tcp::socket::shutdown_both, ec);
            sock->close(ec);
        }
    }

    bool IsAllowedHost(std::string_view hostHeader, std::uint16_t port) const {
        const std::string lower = ToLowerAscii(hostHeader);
        const std::string portStr = std::to_string(port);
        return lower == "127.0.0.1:" + portStr ||
               lower == "localhost:" + portStr ||
               lower == "127.0.0.1" ||
               lower == "localhost";
    }

    bool IsAllowedOrigin(std::string_view originHeader) const {
        if (originHeader.empty()) {
            return false;
        }
        const std::string lowerOrigin = ToLowerAscii(originHeader);
        std::lock_guard lock(configMutex);
        for (const auto& allowed : config.allowedOrigins) {
            if (!allowed.empty() && ToLowerAscii(allowed) == lowerOrigin) {
                return true;
            }
        }
        return false;
    }

    void DoAccept(LocalApiServer* owner) {
        if (stopping.load(std::memory_order_acquire) || !acceptor || !acceptor->is_open()) {
            return;
        }
        auto socket = std::make_shared<tcp::socket>(ioc);
        acceptor->async_accept(*socket, [this, owner, socket](beast::error_code ec) {
            if (!ec && socket->is_open()) {
                std::vector<std::thread> toJoin;
                bool rejected = false;
                {
                    std::lock_guard lock(workersMutex);
                    ReapFinishedWorkersLocked(toJoin);
                    if (stopping.load(std::memory_order_acquire) ||
                        workers.size() >= kMaxConcurrentConnections) {
                        rejected = true;
                    } else {
                        auto entry = std::make_shared<WorkerEntry>();
                        entry->id = nextWorkerId++;
                        entry->socket = socket;
                        const std::uint64_t id = entry->id;
                        entry->thread = std::thread([this, owner, entry]() mutable {
                            try {
                                HandleConnection(owner, entry);
                            } catch (...) {
                                st::domain::log_error("local_api", "worker_exception",
                                                      "Unhandled exception in HTTP connection worker");
                            }
                            CloseSocketQuietly(entry->socket);
                            entry->finished.store(true, std::memory_order_release);
                        });
                        workers.emplace(id, std::move(entry));
                    }
                }
                for (auto& t : toJoin) {
                    if (t.joinable()) {
                        t.join();
                    }
                }
                if (rejected) {
                    CloseSocketQuietly(socket);
                }
            }
            if (!stopping.load(std::memory_order_acquire) && acceptor && acceptor->is_open()) {
                DoAccept(owner);
            }
        });
    }

    void SendSimpleResponse(tcp::socket& sock, bhttp::status status,
                            std::string_view contentType, std::string body,
                            const std::optional<std::string>& allowOrigin,
                            int retryAfterSeconds = 0) {
        bhttp::response<bhttp::string_body> res{status, 11};
        res.set(bhttp::field::content_type, contentType);
        res.set(bhttp::field::cache_control, "no-store");
        if (allowOrigin.has_value()) {
            res.set(bhttp::field::access_control_allow_origin, *allowOrigin);
            res.set(bhttp::field::vary, "Origin");
        }
        if (retryAfterSeconds > 0) {
            res.set(bhttp::field::retry_after, std::to_string(retryAfterSeconds));
        }
        res.body() = std::move(body);
        res.prepare_payload();
        beast::error_code ec;
        bhttp::write(sock, res, ec);
    }

    void HandleConnection(LocalApiServer* owner, const std::shared_ptr<WorkerEntry>& entry) {
        tcp::socket& stream = *entry->socket;
        const DWORD readTimeoutMs = 10000;
        ::setsockopt(stream.native_handle(), SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&readTimeoutMs), sizeof(readTimeoutMs));
        ::setsockopt(stream.native_handle(), SOL_SOCKET, SO_SNDTIMEO,
                     reinterpret_cast<const char*>(&readTimeoutMs), sizeof(readTimeoutMs));

        beast::flat_buffer buffer;
        bhttp::request_parser<bhttp::string_body> parser;
        parser.header_limit(kMaxHeaderBytes);
        parser.body_limit(kMaxBodyBytes);

        beast::error_code ec;
        bhttp::read(stream, buffer, parser, ec);
        if (ec == bhttp::error::body_limit) {
            SendSimpleResponse(
                stream, bhttp::status::payload_too_large, "application/json",
                MakeErrorJson("Request body exceeds 256 KiB limit.", "invalid_request_error",
                              "payload_too_large"),
                std::nullopt);
            return;
        }
        if (ec || stopping.load(std::memory_order_acquire)) {
            return;
        }

        const auto req = parser.release();
        const std::string target(req.target());
        const std::string host(req[bhttp::field::host]);
        const std::string origin(req[bhttp::field::origin]);
        const std::string auth(req[bhttp::field::authorization]);

        LocalApiRuntimeConfig cfg;
        {
            std::lock_guard lock(configMutex);
            cfg = config;
        }

        if (!IsAllowedHost(host, owner->boundPort_.load())) {
            st::domain::log_audit("local_api", "rejected_host",
                                  "Rejected request with disallowed Host header", "forbidden_host");
            SendSimpleResponse(
                stream, bhttp::status::forbidden, "application/json",
                MakeErrorJson("Forbidden Host header.", "invalid_request_error", "forbidden_host"),
                std::nullopt);
            return;
        }

        std::optional<std::string> corsOrigin;
        if (!origin.empty()) {
            if (!IsAllowedOrigin(origin)) {
                st::domain::log_audit("local_api", "rejected_origin",
                                      "Rejected request with disallowed Origin header",
                                      "forbidden_origin");
                SendSimpleResponse(
                    stream, bhttp::status::forbidden, "application/json",
                    MakeErrorJson("Origin is not in allowedOrigins.", "invalid_request_error",
                                  "forbidden_origin"),
                    std::nullopt);
                return;
            }
            corsOrigin = origin;
        }

        // CORS preflight (§10.2, §10.4)
        if (req.method() == bhttp::verb::options && target.rfind("/v1/", 0) == 0) {
            if (!corsOrigin.has_value()) {
                SendSimpleResponse(
                    stream, bhttp::status::forbidden, "application/json",
                    MakeErrorJson("CORS preflight requires an allowed Origin.",
                                  "invalid_request_error", "forbidden_origin"),
                    std::nullopt);
                return;
            }
            bhttp::response<bhttp::empty_body> preflight{bhttp::status::no_content, 11};
            preflight.set(bhttp::field::access_control_allow_origin, *corsOrigin);
            preflight.set(bhttp::field::vary, "Origin");
            preflight.set(bhttp::field::access_control_allow_methods, "GET, POST, OPTIONS");
            preflight.set(bhttp::field::access_control_allow_headers,
                          "Authorization, Content-Type, Accept, X-Requested-With, HTTP-Referer, X-Title");
            preflight.set(bhttp::field::access_control_max_age, "600");
            bhttp::write(stream, preflight, ec);
            return;
        }

        // GET /health (no model load, no auth required for local health probe)
        if (req.method() == bhttp::verb::get && target == "/health") {
            json::object health;
            health["status"] = "ok";
            health["model_state"] = cfg.modelStateString;
            SendSimpleResponse(stream, bhttp::status::ok, "application/json",
                               json::serialize(health), corsOrigin);
            return;
        }

        // Bearer authentication required for all /v1/* endpoints (§10.4)
        constexpr std::string_view kBearerPrefix = "Bearer ";
        if (auth.rfind(kBearerPrefix, 0) != 0 ||
            !ConstantTimeEquals(std::string_view(auth).substr(kBearerPrefix.size()), cfg.apiKey)) {
            st::domain::log_audit("local_api", "rejected_auth",
                                  "Rejected request with invalid or missing Bearer API key",
                                  "invalid_api_key");
            SendSimpleResponse(
                stream, bhttp::status::unauthorized, "application/json",
                MakeErrorJson("Invalid or missing Bearer API key.", "authentication_error",
                              "invalid_api_key"),
                corsOrigin);
            return;
        }

        // GET /v1/models
        if (req.method() == bhttp::verb::get && target == "/v1/models") {
            json::array data;
            if (cfg.hasValidModel && !cfg.activeModelId.empty()) {
                json::object modelObj;
                modelObj["id"] = cfg.activeModelId;
                modelObj["object"] = "model";
                modelObj["created"] = static_cast<std::int64_t>(std::time(nullptr));
                modelObj["owned_by"] = "screentranslate";
                data.push_back(std::move(modelObj));
            }
            json::object root;
            root["object"] = "list";
            root["data"] = std::move(data);
            SendSimpleResponse(stream, bhttp::status::ok, "application/json",
                               json::serialize(root), corsOrigin);
            return;
        }

        // GET /v1/models/{id}
        if (req.method() == bhttp::verb::get && target.rfind("/v1/models/", 0) == 0) {
            const std::string requestedId = target.substr(11);
            if (!cfg.hasValidModel || cfg.activeModelId.empty() ||
                requestedId != cfg.activeModelId) {
                SendSimpleResponse(
                    stream, bhttp::status::not_found, "application/json",
                    MakeErrorJson("Model not found.", "invalid_request_error", "model_not_found",
                                  "model"),
                    corsOrigin);
                return;
            }
            json::object modelObj;
            modelObj["id"] = cfg.activeModelId;
            modelObj["object"] = "model";
            modelObj["created"] = static_cast<std::int64_t>(std::time(nullptr));
            modelObj["owned_by"] = "screentranslate";
            SendSimpleResponse(stream, bhttp::status::ok, "application/json",
                               json::serialize(modelObj), corsOrigin);
            return;
        }

        // POST /v1/chat/completions
        if (req.method() == bhttp::verb::post && target == "/v1/chat/completions") {
            const DWORD infiniteTimeoutMs = 0;
            ::setsockopt(stream.native_handle(), SOL_SOCKET, SO_RCVTIMEO,
                         reinterpret_cast<const char*>(&infiniteTimeoutMs),
                         sizeof(infiniteTimeoutMs));
            HandleChatCompletions(owner, entry, stream, req.body(), cfg, corsOrigin);
            return;
        }

        SendSimpleResponse(
            stream, bhttp::status::not_found, "application/json",
            MakeErrorJson("Unsupported endpoint.", "invalid_request_error", "not_found"),
            corsOrigin);
    }

    void HandleChatCompletions(LocalApiServer* owner, const std::shared_ptr<WorkerEntry>& entry,
                               tcp::socket& stream,
                               const std::string& bodyUtf8, const LocalApiRuntimeConfig& cfg,
                               const std::optional<std::string>& corsOrigin) {
        if (!rateLimiter.TryConsume()) {
            st::domain::log_warn("local_api", "rate_limited",
                                 "Local API rate limit exceeded (429)", "rate_limit_exceeded");
            SendSimpleResponse(
                stream, bhttp::status::too_many_requests, "application/json",
                MakeErrorJson("Rate limit exceeded. Please retry later.", "rate_limit_error",
                              "rate_limit_exceeded"),
                corsOrigin, 1);
            return;
        }

        boost::system::error_code jec;
        json::value val = json::parse(bodyUtf8, jec);
        if (jec || !val.is_object()) {
            SendSimpleResponse(
                stream, bhttp::status::bad_request, "application/json",
                MakeErrorJson("Malformed JSON body.", "invalid_request_error", "invalid_json"),
                corsOrigin);
            return;
        }

        const auto& obj = val.as_object();

        // Reject unsupported parameters (§10.3)
        for (const char* unsupported : {"tools", "tool_choice", "functions", "function_call"}) {
            if (const auto* uv = obj.if_contains(unsupported); uv && !uv->is_null()) {
                SendSimpleResponse(
                    stream, bhttp::status::bad_request, "application/json",
                    MakeErrorJson(std::string("Unsupported parameter: ") + unsupported,
                                  "invalid_request_error", "unsupported_parameter", unsupported),
                    corsOrigin);
                return;
            }
        }
        if (const auto* nVal = obj.if_contains("n")) {
            if (!nVal->is_int64() || nVal->as_int64() != 1) {
                SendSimpleResponse(
                    stream, bhttp::status::bad_request, "application/json",
                    MakeErrorJson("Only n=1 is supported.", "invalid_request_error",
                                  "unsupported_parameter", "n"),
                    corsOrigin);
                return;
            }
        }

        // Validate model
        const auto* modelVal = obj.if_contains("model");
        if (!modelVal || !modelVal->is_string()) {
            SendSimpleResponse(
                stream, bhttp::status::bad_request, "application/json",
                MakeErrorJson("Missing required field: model.", "invalid_request_error",
                              "missing_model", "model"),
                corsOrigin);
            return;
        }
        const std::string reqModel(modelVal->as_string());
        if (!cfg.hasValidModel || cfg.activeModelId.empty()) {
            SendSimpleResponse(
                stream, bhttp::status::service_unavailable, "application/json",
                MakeErrorJson("No valid model is configured.", "server_error", "model_not_found"),
                corsOrigin);
            return;
        }
        if (reqModel != cfg.activeModelId) {
            SendSimpleResponse(
                stream, bhttp::status::not_found, "application/json",
                MakeErrorJson("Unknown model ID.", "invalid_request_error", "model_not_found",
                              "model"),
                corsOrigin);
            return;
        }
        if (cfg.pauseAutoLoad && cfg.modelStateString == "paused") {
            SendSimpleResponse(
                stream, bhttp::status::service_unavailable, "application/json",
                MakeErrorJson("翻译模型已暂停自动加载，请在托盘恢复。", "server_error",
                              "model_paused"),
                corsOrigin);
            return;
        }

        const auto parseRes = st::translation::parse_and_validate_chat_request(
            bodyUtf8, cfg.activeModelId);
        if (const auto* err = std::get_if<st::translation::OpenAiError>(&parseRes)) {
            const bhttp::status st = (err->httpStatus == 404)
                                         ? bhttp::status::not_found
                                         : bhttp::status::bad_request;
            SendSimpleResponse(stream, st, "application/json",
                               st::translation::format_openai_error_json(*err), corsOrigin);
            return;
        }
        const auto& chatReq = std::get<st::translation::OpenAiChatRequest>(parseRes);

        const std::uint64_t seq = ++reqCounter;
        const std::string requestId = "chatcmpl-local-" + std::to_string(seq);
        const std::int64_t createdTs = static_cast<std::int64_t>(std::time(nullptr));

        st::domain::TranslationRequest treq;
        treq.requestId = requestId;
        treq.source = st::domain::RequestSource::LocalApi;
        treq.generation = seq;
        treq.payload = chatReq.messages;
        treq.stream = chatReq.stream;
        treq.temperature = chatReq.temperature;
        treq.topP = chatReq.topP;
        treq.maxTokens = chatReq.maxTokens;
        treq.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        const bool streamMode = chatReq.stream;
        const bool includeUsage = chatReq.includeUsage;
        const auto requestDeadline = treq.deadline;

        auto sink = std::make_shared<HttpResultSink>();
        {
            std::lock_guard lock(workersMutex);
            entry->requestId = requestId;
            entry->sink = sink;
        }
        struct ActiveReqGuard {
            std::mutex& mutex;
            std::shared_ptr<WorkerEntry> entry;
            ~ActiveReqGuard() {
                std::lock_guard lock(mutex);
                entry->requestId.clear();
                entry->sink.reset();
            }
        } reqGuard{workersMutex, entry};

        const auto submitRes = owner->coordinator_->submit_api(std::move(treq), sink);
        if (!submitRes.has_value()) {
            const auto& err = submitRes.error();
            st::domain::log_warn("local_api", "submit_rejected",
                                 "Chat completion request rejected: " + err.safeMessage,
                                 std::string(st::domain::to_string(err.code)));
            bhttp::status httpStatus = bhttp::status::internal_server_error;
            if (err.code == st::domain::ErrorCode::QueueFull) httpStatus = bhttp::status::too_many_requests;
            else if (err.code == st::domain::ErrorCode::ModelPaused ||
                     err.code == st::domain::ErrorCode::ModelNotFound ||
                     err.code == st::domain::ErrorCode::ModelLoadFailed) {
                httpStatus = bhttp::status::service_unavailable;
            }
            SendSimpleResponse(
                stream, httpStatus, "application/json",
                MakeErrorJson(err.safeMessage, "server_error", st::domain::to_string(err.code)),
                corsOrigin, httpStatus == bhttp::status::too_many_requests ? 1 : 0);
            return;
        }

        auto isClientDisconnected = [&stream]() -> bool {
            if (!stream.is_open()) {
                return true;
            }
            SOCKET s = stream.native_handle();
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(s, &readSet);
            timeval tv{0, 0};
            if (::select(0, &readSet, nullptr, nullptr, &tv) > 0) {
                char peekBuf = 0;
                const int n = ::recv(s, &peekBuf, 1, MSG_PEEK);
                if (n <= 0) {
                    return true;
                }
            }
            return false;
        };

        auto sendStoppingBeforeHeaders = [&]() {
            owner->coordinator_->cancel(requestId);
            SendSimpleResponse(
                stream, bhttp::status::service_unavailable, "application/json",
                MakeErrorJson("Local API server is stopping.", "server_error", "cancelled"),
                corsOrigin);
        };
        auto sendTimeoutBeforeHeaders = [&]() {
            owner->coordinator_->cancel(requestId);
            SendSimpleResponse(
                stream, bhttp::status::gateway_timeout, "application/json",
                MakeErrorJson("Translation request timed out.", "server_error", "timeout"),
                corsOrigin);
        };

        // Wait for first delta or completion while monitoring stop, deadline, and client disconnect
        while (!sink->HasStartedOrDone()) {
            if (stopping.load(std::memory_order_acquire)) {
                sendStoppingBeforeHeaders();
                return;
            }
            if (std::chrono::steady_clock::now() >= requestDeadline) {
                sendTimeoutBeforeHeaders();
                return;
            }
            if (isClientDisconnected()) {
                owner->coordinator_->cancel(requestId);
                return;
            }
            sink->WaitForStartOrDone(std::chrono::milliseconds(50));
        }

        if (!streamMode) {
            while (!sink->IsDone()) {
                if (stopping.load(std::memory_order_acquire)) {
                    sendStoppingBeforeHeaders();
                    return;
                }
                if (std::chrono::steady_clock::now() >= requestDeadline) {
                    sendTimeoutBeforeHeaders();
                    return;
                }
                if (isClientDisconnected()) {
                    owner->coordinator_->cancel(requestId);
                    return;
                }
                sink->WaitForDone(std::chrono::milliseconds(50));
            }
            if (auto err = sink->GetError()) {
                bhttp::status st = bhttp::status::internal_server_error;
                std::string errType = "server_error";
                if (err->code == st::domain::ErrorCode::InvalidArgument) {
                    st = bhttp::status::bad_request;
                    errType = "invalid_request_error";
                } else if (err->code == st::domain::ErrorCode::Timeout) {
                    st = bhttp::status::gateway_timeout;
                } else if (err->code == st::domain::ErrorCode::ModelPaused ||
                           err->code == st::domain::ErrorCode::ModelLoadFailed ||
                           err->code == st::domain::ErrorCode::ModelNotFound) {
                    st = bhttp::status::service_unavailable;
                }
                SendSimpleResponse(
                    stream, st, "application/json",
                    MakeErrorJson(err->safeMessage, errType, st::domain::to_string(err->code)),
                    corsOrigin);
                return;
            }

            const auto res = *sink->GetResult();
            json::object msgObj;
            msgObj["role"] = "assistant";
            msgObj["content"] = res.text;

            json::object choice0;
            choice0["index"] = 0;
            choice0["message"] = std::move(msgObj);
            choice0["finish_reason"] = res.finishReason;

            json::array choices;
            choices.push_back(std::move(choice0));

            json::object usage;
            usage["prompt_tokens"] = res.usage.promptTokens;
            usage["completion_tokens"] = res.usage.completionTokens;
            usage["total_tokens"] = res.usage.promptTokens + res.usage.completionTokens;

            json::object root;
            root["id"] = requestId;
            root["object"] = "chat.completion";
            root["created"] = createdTs;
            root["model"] = cfg.activeModelId;
            root["choices"] = std::move(choices);
            root["usage"] = std::move(usage);

            SendSimpleResponse(stream, bhttp::status::ok, "application/json",
                               json::serialize(root), corsOrigin);
            st::domain::log_debug("local_api", "request_done",
                                  "Completed non-stream chat request id=" + requestId +
                                      " status=200 elapsedMs=" +
                                      std::to_string(static_cast<int>(res.timings.totalMs)));
            return;
        }

        // Streaming SSE: check if it failed before any delta was produced
        if (sink->IsDone() && sink->GetError().has_value()) {
            const auto err = *sink->GetError();
            bhttp::status st = bhttp::status::internal_server_error;
            std::string errType = "server_error";
            if (err.code == st::domain::ErrorCode::InvalidArgument) {
                st = bhttp::status::bad_request;
                errType = "invalid_request_error";
            } else if (err.code == st::domain::ErrorCode::Timeout) {
                st = bhttp::status::gateway_timeout;
            } else if (err.code == st::domain::ErrorCode::ModelPaused ||
                       err.code == st::domain::ErrorCode::ModelLoadFailed ||
                       err.code == st::domain::ErrorCode::ModelNotFound) {
                st = bhttp::status::service_unavailable;
            }
            SendSimpleResponse(
                stream, st, "application/json",
                MakeErrorJson(err.safeMessage, errType, st::domain::to_string(err.code)),
                corsOrigin);
            return;
        }

        // Send HTTP 200 SSE headers
        std::string hdr =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream\r\n"
            "Cache-Control: no-cache\r\n"
            "Connection: close\r\n";
        if (corsOrigin.has_value()) {
            hdr += "Access-Control-Allow-Origin: " + *corsOrigin + "\r\n";
            hdr += "Vary: Origin\r\n";
        }
        hdr += "\r\n";

        beast::error_code writeEc;
        asio::write(stream, asio::buffer(hdr), writeEc);
        if (writeEc) {
            owner->coordinator_->cancel(requestId);
            return;
        }

        auto writeSseData = [&](const std::string& jsonStr) -> bool {
            const std::string frame = "data: " + jsonStr + "\n\n";
            beast::error_code ec;
            asio::write(stream, asio::buffer(frame), ec);
            return !ec;
        };

        // Initial role chunk (§10.3)
        {
            json::object delta;
            delta["role"] = "assistant";
            json::object c0;
            c0["index"] = 0;
            c0["delta"] = std::move(delta);
            c0["finish_reason"] = nullptr;
            json::object chunk;
            chunk["id"] = requestId;
            chunk["object"] = "chat.completion.chunk";
            chunk["created"] = createdTs;
            chunk["model"] = cfg.activeModelId;
            chunk["choices"] = json::array{std::move(c0)};
            if (!writeSseData(json::serialize(chunk))) {
                owner->coordinator_->cancel(requestId);
                return;
            }
        }

        for (;;) {
            auto deltas = sink->DrainDeltas();
            for (const auto& d : deltas) {
                if (d.empty()) {
                    continue;
                }
                json::object delta;
                delta["content"] = d;
                json::object c0;
                c0["index"] = 0;
                c0["delta"] = std::move(delta);
                c0["finish_reason"] = nullptr;
                json::object chunk;
                chunk["id"] = requestId;
                chunk["object"] = "chat.completion.chunk";
                chunk["created"] = createdTs;
                chunk["model"] = cfg.activeModelId;
                chunk["choices"] = json::array{std::move(c0)};
                if (!writeSseData(json::serialize(chunk))) {
                    owner->coordinator_->cancel(requestId);
                    return;
                }
            }

            if (sink->IsDone()) {
                break;
            }
            if (stopping.load(std::memory_order_acquire)) {
                owner->coordinator_->cancel(requestId);
                return;
            }
            if (std::chrono::steady_clock::now() >= requestDeadline) {
                owner->coordinator_->cancel(requestId);
                writeSseData(MakeErrorJson("Translation request timed out.",
                                           "server_error", "timeout"));
                return;
            }
            if (isClientDisconnected()) {
                owner->coordinator_->cancel(requestId);
                return;
            }
            sink->WaitForMoreDeltasOrDone(std::chrono::milliseconds(50));
        }

        // Drain any remaining deltas after IsDone
        for (const auto& d : sink->DrainDeltas()) {
            if (d.empty()) continue;
            json::object delta;
            delta["content"] = d;
            json::object c0;
            c0["index"] = 0;
            c0["delta"] = std::move(delta);
            c0["finish_reason"] = nullptr;
            json::object chunk;
            chunk["id"] = requestId;
            chunk["object"] = "chat.completion.chunk";
            chunk["created"] = createdTs;
            chunk["model"] = cfg.activeModelId;
            chunk["choices"] = json::array{std::move(c0)};
            writeSseData(json::serialize(chunk));
        }

        if (auto err = sink->GetError()) {
            writeSseData(MakeErrorJson(err->safeMessage, "server_error",
                                       st::domain::to_string(err->code)));
            return;
        }

        const auto res = *sink->GetResult();
        {
            json::object c0;
            c0["index"] = 0;
            c0["delta"] = json::object{};
            c0["finish_reason"] = res.finishReason;
            json::object chunk;
            chunk["id"] = requestId;
            chunk["object"] = "chat.completion.chunk";
            chunk["created"] = createdTs;
            chunk["model"] = cfg.activeModelId;
            chunk["choices"] = json::array{std::move(c0)};
            writeSseData(json::serialize(chunk));
        }

        if (includeUsage) {
            json::object usage;
            usage["prompt_tokens"] = res.usage.promptTokens;
            usage["completion_tokens"] = res.usage.completionTokens;
            usage["total_tokens"] = res.usage.promptTokens + res.usage.completionTokens;
            json::object chunk;
            chunk["id"] = requestId;
            chunk["object"] = "chat.completion.chunk";
            chunk["created"] = createdTs;
            chunk["model"] = cfg.activeModelId;
            chunk["choices"] = json::array{};
            chunk["usage"] = std::move(usage);
            writeSseData(json::serialize(chunk));
        }

        asio::write(stream, asio::buffer("data: [DONE]\n\n", 14), writeEc);
        stream.shutdown(tcp::socket::shutdown_send, writeEc);
        st::domain::log_debug("local_api", "request_done",
                              "Completed stream chat request id=" + requestId +
                                  " status=200 elapsedMs=" +
                                  std::to_string(static_cast<int>(res.timings.totalMs)));
    }
};

LocalApiServer::LocalApiServer(std::shared_ptr<st::application::TranslationCoordinator> coordinator,
                               st::domain::DiagnosticsRingBuffer& diagnostics)
    : impl_(std::make_unique<Impl>()),
      coordinator_(std::move(coordinator)),
      diagnostics_(diagnostics) {}

LocalApiServer::~LocalApiServer() {
    Stop();
}

bool LocalApiServer::Start(const LocalApiRuntimeConfig& config) {
    Stop();

    {
        std::lock_guard lock(impl_->configMutex);
        impl_->config = config;
        impl_->rateLimiter.Configure(config.requestsPerSecond, config.burstRequests);
    }
    {
        std::lock_guard elock(errorMutex_);
        lastErrorCode_.clear();
        lastErrorMessage_.clear();
    }

    if (!config.enabled) {
        return true;
    }

    try {
        impl_->ioc.restart();
        tcp::endpoint ep(asio::ip::make_address_v4("127.0.0.1"), config.port);
        auto acc = std::make_unique<tcp::acceptor>(impl_->ioc);
        beast::error_code ec;
        acc->open(ep.protocol(), ec);
        if (ec) {
            throw std::runtime_error("open failed");
        }
        // Exclusive bind on Windows so port conflicts fail with port_busy (§10.1).
        BOOL exclusive = TRUE;
        ::setsockopt(acc->native_handle(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
        acc->bind(ep, ec);
        if (ec) {
            std::lock_guard elock(errorMutex_);
            lastErrorCode_ = "port_busy";
            lastErrorMessage_ = "本机 API 端口正在使用。";
            diagnostics_.push(st::domain::DiagnosticEntry{
                0, st::domain::DiagnosticLevel::Error, "local_api",
                st::domain::ErrorCode::PortBusy, "Port " + std::to_string(config.port) + " is busy"});
            st::domain::log_error("local_api", "port_busy",
                                  "Failed to bind 127.0.0.1:" + std::to_string(config.port),
                                  "port_busy");
            return false;
        }
        acc->listen(asio::socket_base::max_listen_connections, ec);
        if (ec) {
            std::lock_guard elock(errorMutex_);
            lastErrorCode_ = "port_busy";
            lastErrorMessage_ = "本机 API 端口正在使用。";
            st::domain::log_error("local_api", "listen_failed",
                                  "Failed to listen on 127.0.0.1:" + std::to_string(config.port),
                                  "port_busy");
            return false;
        }

        impl_->acceptor = std::move(acc);
        impl_->stopping.store(false, std::memory_order_release);
        boundPort_.store(config.port);
        listening_.store(true);
        impl_->DoAccept(this);

        impl_->ioThread = std::jthread([this](std::stop_token) { impl_->ioc.run(); });
        st::domain::log_audit("local_api", "listener_started",
                              "Local API server listening on 127.0.0.1:" +
                                  std::to_string(config.port));
        return true;
    } catch (...) {
        std::lock_guard elock(errorMutex_);
        lastErrorCode_ = "port_busy";
        lastErrorMessage_ = "本机 API 端口正在使用。";
        listening_.store(false);
        return false;
    }
}

void LocalApiServer::Stop() {
    impl_->stopping.store(true, std::memory_order_release);
    const bool wasListening = listening_.exchange(false);
    const std::uint16_t oldPort = boundPort_.exchange(0);
    if (impl_->acceptor) {
        beast::error_code ec;
        impl_->acceptor->close(ec);
        impl_->acceptor.reset();
    }
    impl_->ioc.stop();
    if (impl_->ioThread.joinable()) {
        impl_->ioThread.join();
    }

    if (coordinator_) {
        (void)coordinator_->cancel_by_source(st::domain::RequestSource::LocalApi);
    }

    struct WorkerCancelSnapshot {
        std::shared_ptr<Impl::WorkerEntry> entry;
        std::string requestId;
        std::shared_ptr<HttpResultSink> sink;
    };
    std::vector<WorkerCancelSnapshot> activeWorkers;
    {
        std::lock_guard lock(impl_->workersMutex);
        activeWorkers.reserve(impl_->workers.size());
        for (auto& [_, entry] : impl_->workers) {
            if (entry) {
                activeWorkers.push_back(WorkerCancelSnapshot{
                    entry, entry->requestId, entry->sink});
            }
        }
        impl_->workers.clear();
    }

    for (const auto& item : activeWorkers) {
        if (!item.requestId.empty() && coordinator_) {
            (void)coordinator_->cancel(item.requestId);
        }
        if (item.sink) {
            item.sink->cv().notify_all();
        }
        impl_->CloseSocketQuietly(item.entry->socket);
    }
    for (auto& item : activeWorkers) {
        if (item.entry->thread.joinable()) {
            item.entry->thread.join();
        }
    }

    if (wasListening) {
        st::domain::log_audit("local_api", "listener_stopped",
                              "Local API server stopped on port " + std::to_string(oldPort));
    }
}

void LocalApiServer::UpdateConfig(const LocalApiRuntimeConfig& config) {
    std::lock_guard lock(impl_->configMutex);
    impl_->config = config;
    impl_->rateLimiter.Configure(config.requestsPerSecond, config.burstRequests);
}

std::string LocalApiServer::last_error_code() const {
    std::lock_guard lock(errorMutex_);
    return lastErrorCode_;
}

std::string LocalApiServer::last_error_message() const {
    std::lock_guard lock(errorMutex_);
    return lastErrorMessage_;
}

}  // namespace st::adapters::http
