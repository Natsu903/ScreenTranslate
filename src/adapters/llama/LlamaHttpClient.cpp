#include "LlamaHttpClient.hpp"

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

#include <algorithm>
#include <atomic>
#include <memory>

namespace st::adapters::llama {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace json = boost::json;
using tcp = asio::ip::tcp;

namespace {

std::atomic<std::size_t> g_activeStreamSessionCount{0};

struct WinsockInit {
    WinsockInit() {
        WSADATA wsa{};
        ::WSAStartup(MAKEWORD(2, 2), &wsa);
    }
};

void EnsureWinsock() {
    static WinsockInit init;
}

struct StreamSession final : public std::enable_shared_from_this<StreamSession> {
    std::shared_ptr<beast::tcp_stream> stream;
    beast::flat_buffer buffer;
    http::response_parser<http::string_body> parser;
    std::atomic<bool> cancelled{false};
    std::stop_token stopToken;
    st::domain::SteadyTimePoint deadline{};
    std::chrono::steady_clock::time_point startTime{};
    std::function<void(std::string_view delta)> onDelta;
    st::domain::TranslationResult result;
    bool gotFirstToken{false};
    std::string sseLineBuffer;
    bool sseDone{false};
    bool sawDoneMarker{false};
    bool sawExplicitFinishReason{false};
    beast::error_code ec{};

    StreamSession(std::shared_ptr<beast::tcp_stream> s,
                  std::string_view reqId,
                  std::stop_token st,
                  st::domain::SteadyTimePoint dl,
                  std::chrono::steady_clock::time_point start,
                  std::function<void(std::string_view delta)> cb)
        : stream(std::move(s)),
          stopToken(std::move(st)),
          deadline(dl),
          startTime(start),
          onDelta(std::move(cb)) {
        g_activeStreamSessionCount.fetch_add(1, std::memory_order_relaxed);
        parser.body_limit(16 * 1024 * 1024);
        result.requestId = std::string(reqId);
        result.finishReason.clear();  // B17: never assume "stop" before protocol confirms completion.
    }

    ~StreamSession() {
        g_activeStreamSessionCount.fetch_sub(1, std::memory_order_relaxed);
    }

    std::chrono::milliseconds RemainingTimeout() const noexcept {
        if (deadline.time_since_epoch().count() == 0) {
            return std::chrono::seconds(60);
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return std::chrono::milliseconds(1);
        }
        return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
    }

    void ProcessSseChunk(std::string_view chunk) {
        sseLineBuffer.append(chunk);
        std::size_t pos = 0;
        while (true) {
            const std::size_t nl = sseLineBuffer.find('\n', pos);
            if (nl == std::string::npos) {
                break;
            }
            std::string_view line(sseLineBuffer.data() + pos, nl - pos);
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            pos = nl + 1;

            if (line.rfind("data:", 0) != 0) {
                continue;
            }
            std::string_view data = line.substr(5);
            while (!data.empty() && data.front() == ' ') {
                data.remove_prefix(1);
            }
            if (data == "[DONE]") {
                sseDone = true;
                sawDoneMarker = true;
                continue;
            }

            boost::system::error_code jec;
            auto val = json::parse(data, jec);
            if (jec || !val.is_object()) {
                continue;
            }
            const auto& obj = val.as_object();
            if (const auto* choices = obj.if_contains("choices");
                choices && choices->is_array() && !choices->as_array().empty()) {
                const auto& c0 = choices->as_array()[0];
                if (c0.is_object()) {
                    const auto& c0Obj = c0.as_object();
                    if (const auto* delta = c0Obj.if_contains("delta"); delta && delta->is_object()) {
                        if (const auto* content = delta->as_object().if_contains("content");
                            content && content->is_string()) {
                            const std::string_view piece = content->as_string();
                            if (!piece.empty()) {
                                if (!gotFirstToken) {
                                    gotFirstToken = true;
                                    result.timings.firstTokenMs =
                                        std::chrono::duration<double, std::milli>(
                                            std::chrono::steady_clock::now() - startTime)
                                            .count();
                                }
                                result.text.append(piece);
                                if (onDelta) {
                                    onDelta(piece);
                                }
                            }
                        }
                    }
                    if (const auto* fr = c0Obj.if_contains("finish_reason");
                        fr && fr->is_string() && !fr->as_string().empty()) {
                        result.finishReason = std::string(fr->as_string());
                        sawExplicitFinishReason = true;
                    }
                }
            }
            if (const auto* usage = obj.if_contains("usage"); usage && usage->is_object()) {
                const auto& u = usage->as_object();
                if (const auto* pt = u.if_contains("prompt_tokens"); pt && pt->is_int64()) {
                    result.usage.promptTokens = static_cast<int>(pt->as_int64());
                }
                if (const auto* ct = u.if_contains("completion_tokens"); ct && ct->is_int64()) {
                    result.usage.completionTokens = static_cast<int>(ct->as_int64());
                }
            }
        }
        if (pos > 0) {
            sseLineBuffer.erase(0, pos);
        }
    }

    void ReadNext() {
        if (cancelled.load() || stopToken.stop_requested() || sseDone) {
            return;
        }
        stream->expires_after(RemainingTimeout());
        auto self = shared_from_this();
        http::async_read_some(
            *stream, buffer, parser,
            [self](beast::error_code someEc, std::size_t) {
                auto& bodyStr = self->parser.get().body();
                if (!bodyStr.empty()) {
                    self->ProcessSseChunk(bodyStr);
                    bodyStr.clear();
                }
                if (someEc == http::error::end_of_stream ||
                    self->parser.is_done() || self->sseDone) {
                    self->ec = {};
                    return;
                }
                if (someEc) {
                    self->ec = someEc;
                    return;
                }
                self->ReadNext();
            });
    }
};

struct SimpleHttpResult {
    int status{0};
    std::string body;
};

st::domain::Outcome<SimpleHttpResult> PerformJsonRequest(
    http::verb method,
    std::uint16_t port,
    std::string_view target,
    std::string_view apiKey,
    std::string_view bodyUtf8,
    std::chrono::milliseconds timeout) {
    EnsureWinsock();
    try {
        asio::io_context ioc;
        beast::tcp_stream stream(ioc);
        stream.expires_after(timeout);

        tcp::endpoint ep(asio::ip::make_address_v4("127.0.0.1"), port);
        beast::error_code ec;
        stream.async_connect(ep, [&](beast::error_code connectEc) { ec = connectEc; });
        ioc.run();
        if (ec) {
            return st::domain::Outcome<SimpleHttpResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.http", true,
                "Failed to connect to llama-server."});
        }

        ioc.restart();
        http::request<http::string_body> req{method, std::string(target), 11};
        req.set(http::field::host, "127.0.0.1:" + std::to_string(port));
        req.set(http::field::user_agent, "ScreenTranslate/0.1");
        if (!apiKey.empty()) {
            req.set(http::field::authorization, "Bearer " + std::string(apiKey));
        }
        if (!bodyUtf8.empty()) {
            req.set(http::field::content_type, "application/json");
            req.body() = std::string(bodyUtf8);
            req.prepare_payload();
        }

        beast::flat_buffer buffer;
        http::response<http::string_body> res;

        stream.expires_after(timeout);
        http::async_write(stream, req, [&](beast::error_code writeEc, std::size_t) {
            if (writeEc) {
                ec = writeEc;
                return;
            }
            http::async_read(stream, buffer, res, [&](beast::error_code readEc, std::size_t) {
                ec = readEc;
            });
        });
        ioc.run();

        beast::error_code closeEc;
        stream.socket().shutdown(tcp::socket::shutdown_both, closeEc);

        if (ec) {
            const auto errCode = (ec == beast::error::timeout) ? st::domain::ErrorCode::Timeout
                                                               : st::domain::ErrorCode::ModelLoadFailed;
            return st::domain::Outcome<SimpleHttpResult>::fail(st::domain::DomainError{
                errCode, "llama.http", true, "llama-server HTTP request failed."});
        }

        return st::domain::Outcome<SimpleHttpResult>::ok(
            SimpleHttpResult{static_cast<int>(res.result_int()), std::move(res.body())});
    } catch (...) {
        return st::domain::Outcome<SimpleHttpResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.http", true,
            "Unexpected exception in llama-server HTTP client."});
    }
}

}  // namespace

std::size_t LlamaHttpClient::ActiveStreamSessionCount() noexcept {
    return g_activeStreamSessionCount.load(std::memory_order_relaxed);
}

std::uint16_t LlamaHttpClient::PickEphemeralLoopbackPort() {
    EnsureWinsock();
    SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        return 0;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    std::uint16_t port = 0;
    if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) {
        int len = sizeof(addr);
        if (::getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
            port = ::ntohs(addr.sin_port);
        }
    }
    ::closesocket(sock);
    return port;
}

st::domain::Outcome<HealthResponse> LlamaHttpClient::GetHealth(
    std::uint16_t port, std::string_view apiKey, std::chrono::milliseconds timeout) {
    auto res = PerformJsonRequest(http::verb::get, port, "/health", apiKey, "", timeout);
    if (!res.has_value()) {
        return st::domain::Outcome<HealthResponse>::fail(res.error());
    }

    HealthResponse out;
    out.httpStatus = res.value().status;
    boost::system::error_code jec;
    auto val = json::parse(res.value().body, jec);
    if (!jec && val.is_object()) {
        if (const auto* s = val.as_object().if_contains("status"); s && s->is_string()) {
            out.status = std::string(s->as_string());
        }
    }
    return st::domain::Outcome<HealthResponse>::ok(std::move(out));
}

st::domain::Outcome<void> LlamaHttpClient::VerifyModelLoaded(
    std::uint16_t port, std::string_view apiKey, std::string_view expectedModelId,
    std::chrono::milliseconds timeout) {
    auto res = PerformJsonRequest(http::verb::get, port, "/v1/models", apiKey, "", timeout);
    if (!res.has_value()) {
        return st::domain::Outcome<void>::fail(res.error());
    }
    if (res.value().status != 200) {
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.models", true,
            "GET /v1/models returned non-200 status."});
    }

    boost::system::error_code jec;
    auto val = json::parse(res.value().body, jec);
    if (jec || !val.is_object()) {
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.models", true,
            "Invalid JSON from /v1/models."});
    }

    const auto* data = val.as_object().if_contains("data");
    if (!data || !data->is_array() || data->as_array().empty()) {
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.models", true,
            "No models reported by llama-server."});
    }

    for (const auto& item : data->as_array()) {
        if (item.is_object()) {
            if (const auto* id = item.as_object().if_contains("id"); id && id->is_string()) {
                if (expectedModelId.empty() || id->as_string() == expectedModelId) {
                    return st::domain::Outcome<void>::ok();
                }
            }
        }
    }

    return st::domain::Outcome<void>::fail(st::domain::DomainError{
        st::domain::ErrorCode::ModelLoadFailed, "llama.models", false,
        "Loaded model ID does not match expected model."});
}

st::domain::Outcome<std::string> LlamaHttpClient::ApplyTemplate(
    std::uint16_t port, std::string_view apiKey, const boost::json::array& messages,
    std::chrono::milliseconds timeout) {
    json::object body;
    body["messages"] = messages;
    auto res = PerformJsonRequest(http::verb::post, port, "/apply-template", apiKey,
                                  json::serialize(body), timeout);
    if (!res.has_value()) {
        return st::domain::Outcome<std::string>::fail(res.error());
    }
    if (res.value().status != 200) {
        return st::domain::Outcome<std::string>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.apply_template", true,
            "POST /apply-template failed."});
    }
    boost::system::error_code jec;
    auto val = json::parse(res.value().body, jec);
    if (!jec && val.is_object()) {
        if (const auto* prompt = val.as_object().if_contains("prompt"); prompt && prompt->is_string()) {
            return st::domain::Outcome<std::string>::ok(std::string(prompt->as_string()));
        }
    }
    return st::domain::Outcome<std::string>::fail(st::domain::DomainError{
        st::domain::ErrorCode::ModelLoadFailed, "llama.apply_template", true,
        "Invalid /apply-template response."});
}

st::domain::Outcome<int> LlamaHttpClient::TokenizeCount(
    std::uint16_t port, std::string_view apiKey, std::string_view prompt,
    std::chrono::milliseconds timeout) {
    json::object body;
    body["content"] = prompt;
    body["add_special"] = true;
    body["parse_special"] = true;
    auto res = PerformJsonRequest(http::verb::post, port, "/tokenize", apiKey,
                                  json::serialize(body), timeout);
    if (!res.has_value()) {
        return st::domain::Outcome<int>::fail(res.error());
    }
    if (res.value().status != 200) {
        return st::domain::Outcome<int>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.tokenize", true,
            "POST /tokenize failed."});
    }
    boost::system::error_code jec;
    auto val = json::parse(res.value().body, jec);
    if (!jec && val.is_object()) {
        if (const auto* tokens = val.as_object().if_contains("tokens"); tokens && tokens->is_array()) {
            return st::domain::Outcome<int>::ok(static_cast<int>(tokens->as_array().size()));
        }
    }
    return st::domain::Outcome<int>::fail(st::domain::DomainError{
        st::domain::ErrorCode::ModelLoadFailed, "llama.tokenize", true,
        "Invalid /tokenize response."});
}

st::domain::Outcome<st::domain::TranslationResult> LlamaHttpClient::ChatCompletions(
    std::uint16_t port, std::string_view apiKey, const boost::json::object& requestBody,
    std::string_view requestId, std::stop_token stopToken,
    st::domain::SteadyTimePoint deadline,
    std::function<void(std::string_view delta)> onDelta) {
    EnsureWinsock();
    const auto startTime = std::chrono::steady_clock::now();

    try {
        asio::io_context ioc;
        auto stream = std::make_shared<beast::tcp_stream>(ioc);
        auto session = std::make_shared<StreamSession>(
            stream, requestId, stopToken, deadline, startTime, std::move(onDelta));

        std::stop_callback stopCb(stopToken, [session, &ioc]() {
            session->cancelled.store(true);
            asio::post(ioc, [s = session->stream]() {
                beast::error_code ec;
                s->socket().cancel(ec);
                s->socket().close(ec);
            });
        });

        if (stopToken.stop_requested()) {
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "llama.translate", false, "Translation cancelled."});
        }

        stream->expires_after(session->RemainingTimeout());
        tcp::endpoint ep(asio::ip::make_address_v4("127.0.0.1"), port);
        stream->async_connect(ep, [session](beast::error_code connectEc) { session->ec = connectEc; });
        ioc.run();
        if (session->cancelled.load() || stopToken.stop_requested()) {
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "llama.translate", false, "Translation cancelled."});
        }
        if (session->ec) {
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.translate", true,
                "Failed to connect to llama-server."});
        }

        ioc.restart();
        http::request<http::string_body> req{http::verb::post, "/v1/chat/completions", 11};
        req.set(http::field::host, "127.0.0.1:" + std::to_string(port));
        req.set(http::field::user_agent, "ScreenTranslate/0.1");
        if (!apiKey.empty()) {
            req.set(http::field::authorization, "Bearer " + std::string(apiKey));
        }
        req.set(http::field::content_type, "application/json");
        req.body() = json::serialize(requestBody);
        req.prepare_payload();

        const bool isStream = requestBody.if_contains("stream") &&
                              requestBody.at("stream").is_bool() &&
                              requestBody.at("stream").as_bool();

        stream->expires_after(session->RemainingTimeout());
        http::async_write(*stream, req, [session, isStream](beast::error_code writeEc, std::size_t) {
            if (writeEc) {
                session->ec = writeEc;
                return;
            }
            if (!isStream) {
                http::async_read(*session->stream, session->buffer, session->parser,
                                 [session](beast::error_code readEc, std::size_t) {
                                     session->ec = readEc;
                                 });
                return;
            }

            http::async_read_header(*session->stream, session->buffer, session->parser,
                                    [session](beast::error_code hdrEc, std::size_t) {
                                        if (hdrEc) {
                                            session->ec = hdrEc;
                                            return;
                                        }
                                        session->ReadNext();
                                    });
        });

        ioc.run();

        beast::error_code closeEc;
        stream->socket().shutdown(tcp::socket::shutdown_both, closeEc);
        stream->socket().close(closeEc);

        if (session->cancelled.load() || stopToken.stop_requested()) {
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "llama.translate", false, "Translation cancelled."});
        }
        if (session->ec) {
            // If partial streaming output was already received before unexpected EOF/disconnect,
            // surface it as "interrupted" so the UI can display partial text + retry.
            if (isStream && !session->result.text.empty() && session->ec != beast::error::timeout) {
                session->result.finishReason = "interrupted";
                session->result.timings.totalMs =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime)
                        .count();
                return st::domain::Outcome<st::domain::TranslationResult>::ok(
                    std::move(session->result));
            }
            const auto errCode = (session->ec == beast::error::timeout)
                                     ? st::domain::ErrorCode::Timeout
                                     : st::domain::ErrorCode::ModelLoadFailed;
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                errCode, "llama.translate", true, "Inference request failed or timed out."});
        }

        const int httpStatus = static_cast<int>(session->parser.get().result_int());
        if (httpStatus != 200) {
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.translate", true,
                "llama-server returned HTTP " + std::to_string(httpStatus)});
        }

        if (isStream) {
            // Flush any trailing SSE line without final newline
            if (!session->sseLineBuffer.empty()) {
                session->ProcessSseChunk("\n");
            }
            if (session->sawDoneMarker || session->sawExplicitFinishReason) {
                if (session->result.finishReason.empty()) {
                    session->result.finishReason = "stop";
                }
                if (session->result.text.empty() && !session->sawExplicitFinishReason) {
                    return st::domain::Outcome<st::domain::TranslationResult>::fail(
                        st::domain::DomainError{
                            st::domain::ErrorCode::ModelLoadFailed, "llama.stream", true,
                            "推理服务返回了空译文。"});
                }
            } else {
                // Stream ended WITHOUT [DONE] and WITHOUT explicit finish_reason!
                if (!session->result.text.empty()) {
                    session->result.finishReason = "interrupted";
                } else {
                    return st::domain::Outcome<st::domain::TranslationResult>::fail(
                        st::domain::DomainError{
                            st::domain::ErrorCode::ModelLoadFailed, "llama.stream", true,
                            "生成意外中断，未收到有效译文。"});
                }
            }
        } else {
            boost::system::error_code jec;
            auto val = json::parse(session->parser.get().body(), jec);
            if (jec || !val.is_object()) {
                return st::domain::Outcome<st::domain::TranslationResult>::fail(
                    st::domain::DomainError{
                        st::domain::ErrorCode::ModelLoadFailed, "llama.translate", true,
                        "推理服务返回了无效响应。"});
            }
            const auto& obj = val.as_object();
            bool hasValidContent = false;
            if (const auto* choices = obj.if_contains("choices");
                choices && choices->is_array() && !choices->as_array().empty() &&
                choices->as_array()[0].is_object()) {
                const auto& c0 = choices->as_array()[0].as_object();
                if (const auto* msg = c0.if_contains("message"); msg && msg->is_object()) {
                    if (const auto* content = msg->as_object().if_contains("content");
                        content && content->is_string() && !content->as_string().empty()) {
                        session->result.text = std::string(content->as_string());
                        hasValidContent = true;
                    }
                }
                if (const auto* fr = c0.if_contains("finish_reason");
                    fr && fr->is_string() && !fr->as_string().empty()) {
                    session->result.finishReason = std::string(fr->as_string());
                }
            }
            if (!hasValidContent) {
                return st::domain::Outcome<st::domain::TranslationResult>::fail(
                    st::domain::DomainError{
                        st::domain::ErrorCode::ModelLoadFailed, "llama.translate", true,
                        "推理服务返回了空译文。"});
            }
            if (session->result.finishReason.empty()) {
                session->result.finishReason = "stop";
            }
            if (const auto* usage = obj.if_contains("usage"); usage && usage->is_object()) {
                const auto& u = usage->as_object();
                if (const auto* pt = u.if_contains("prompt_tokens"); pt && pt->is_int64()) {
                    session->result.usage.promptTokens = static_cast<int>(pt->as_int64());
                }
                if (const auto* ct = u.if_contains("completion_tokens"); ct && ct->is_int64()) {
                    session->result.usage.completionTokens = static_cast<int>(ct->as_int64());
                }
            }
        }

        session->result.timings.totalMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime)
                .count();
        return st::domain::Outcome<st::domain::TranslationResult>::ok(std::move(session->result));
    } catch (...) {
        return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.translate", true,
            "Unexpected exception during inference."});
    }
}

}  // namespace st::adapters::llama
