#include "adapters/llama/LlamaHttpClient.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <boost/json.hpp>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

using namespace st::adapters::llama;
using namespace st::domain;
namespace json = boost::json;

namespace {

class LoopbackTcpServer {
public:
    using Handler = std::function<void(SOCKET client)>;

    explicit LoopbackTcpServer(Handler handler) : handler_(std::move(handler)) {
        WSADATA wsa{};
        ::WSAStartup(MAKEWORD(2, 2), &wsa);

        listenSock_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        EXPECT_NE(listenSock_, INVALID_SOCKET);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        EXPECT_EQ(::bind(listenSock_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)), 0);

        int len = sizeof(addr);
        EXPECT_EQ(::getsockname(listenSock_, reinterpret_cast<sockaddr*>(&addr), &len), 0);
        port_ = ::ntohs(addr.sin_port);
        EXPECT_EQ(::listen(listenSock_, 16), 0);

        worker_ = std::thread([this]() {
            while (!stop_.load()) {
                SOCKET client = ::accept(listenSock_, nullptr, nullptr);
                if (client == INVALID_SOCKET) {
                    break;
                }
                // Consume request headers briefly
                char buf[4096];
                ::recv(client, buf, sizeof(buf), 0);
                handler_(client);
                ::closesocket(client);
            }
        });
    }

    ~LoopbackTcpServer() {
        stop_.store(true);
        if (listenSock_ != INVALID_SOCKET) {
            ::closesocket(listenSock_);
            listenSock_ = INVALID_SOCKET;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    std::uint16_t port() const noexcept { return port_; }

private:
    Handler handler_;
    SOCKET listenSock_{INVALID_SOCKET};
    std::uint16_t port_{0};
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

void send_all(SOCKET s, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        const int n = ::send(s, data.data() + off, static_cast<int>(data.size() - off), 0);
        if (n <= 0) break;
        off += static_cast<std::size_t>(n);
    }
}

boost::json::object make_chat_body(bool stream) {
    json::object body;
    body["stream"] = stream;
    body["messages"] = json::array{json::object{{"role", "user"}, {"content", "hello"}}};
    return body;
}

}  // namespace

TEST(LlamaHttpClientTests, B17_StreamIntegrityCases) {
    // 1. Normal SSE + [DONE]
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"你好\"}}]}\n\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"世界\"},\"finish_reason\":\"stop\"}]}\n\n"
                        "data: [DONE]\n\n");
        });
        std::stop_source ss;
        auto res = LlamaHttpClient::ChatCompletions(
            srv.port(), "", make_chat_body(true), "r1", ss.get_token(), {}, nullptr);
        ASSERT_TRUE(res.has_value());
        EXPECT_EQ(res.value().text, "你好世界");
        EXPECT_EQ(res.value().finishReason, "stop");
    }

    // 2. SSE + trailing usage before [DONE]
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"OK\"},\"finish_reason\":\"stop\"}]}\n\n"
                        "data: {\"usage\":{\"prompt_tokens\":12,\"completion_tokens\":3}}\n\n"
                        "data: [DONE]\n\n");
        });
        std::stop_source ss;
        auto res = LlamaHttpClient::ChatCompletions(
            srv.port(), "", make_chat_body(true), "r2", ss.get_token(), {}, nullptr);
        ASSERT_TRUE(res.has_value());
        EXPECT_EQ(res.value().text, "OK");
        EXPECT_EQ(res.value().finishReason, "stop");
        EXPECT_EQ(res.value().usage.promptTokens, 12);
        EXPECT_EQ(res.value().usage.completionTokens, 3);
    }

    // 3. Explicit finish_reason="length"
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"cut\"},\"finish_reason\":\"length\"}]}\n\n"
                        "data: [DONE]\n\n");
        });
        std::stop_source ss;
        auto res = LlamaHttpClient::ChatCompletions(
            srv.port(), "", make_chat_body(true), "r3", ss.get_token(), {}, nullptr);
        ASSERT_TRUE(res.has_value());
        EXPECT_EQ(res.value().text, "cut");
        EXPECT_EQ(res.value().finishReason, "length");
    }

    // 4. Mid-stream EOF with partial text -> finishReason == "interrupted"
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n\n");
        });
        std::stop_source ss;
        auto res = LlamaHttpClient::ChatCompletions(
            srv.port(), "", make_chat_body(true), "r4", ss.get_token(), {}, nullptr);
        ASSERT_TRUE(res.has_value());
        EXPECT_EQ(res.value().text, "partial");
        EXPECT_EQ(res.value().finishReason, "interrupted");
    }

    // 5. Empty EOF without [DONE] -> error
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
        });
        std::stop_source ss;
        auto res = LlamaHttpClient::ChatCompletions(
            srv.port(), "", make_chat_body(true), "r5", ss.get_token(), {}, nullptr);
        EXPECT_FALSE(res.has_value());
    }

    // 6. Cancel via stop_token -> ErrorCode::Cancelled
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"hi\"}}]}\n\n");
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        });
        std::stop_source ss;
        auto res = LlamaHttpClient::ChatCompletions(
            srv.port(), "", make_chat_body(true), "r6", ss.get_token(), {},
            [&](std::string_view) { ss.request_stop(); });
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error().code, ErrorCode::Cancelled);
    }

    // 7. Non-streaming malformed / empty -> error
    {
        LoopbackTcpServer srv([](SOCKET c) {
            const std::string body = R"({"choices":[{"message":{"content":""},"finish_reason":"stop"}]})";
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        });
        std::stop_source ss;
        auto res = LlamaHttpClient::ChatCompletions(
            srv.port(), "", make_chat_body(false), "r7", ss.get_token(), {}, nullptr);
        EXPECT_FALSE(res.has_value());
    }
    EXPECT_EQ(LlamaHttpClient::ActiveStreamSessionCount(), 0u);
}

TEST(LlamaHttpClientTests, C10_ZeroLeakedStreamSessions) {
    // 100 normal streams
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":\"stop\"}]}\n\n"
                        "data: [DONE]\n\n");
        });
        for (int i = 0; i < 100; ++i) {
            std::stop_source ss;
            auto res = LlamaHttpClient::ChatCompletions(
                srv.port(), "", make_chat_body(true), "n" + std::to_string(i), ss.get_token(), {}, nullptr);
            ASSERT_TRUE(res.has_value());
        }
        EXPECT_EQ(LlamaHttpClient::ActiveStreamSessionCount(), 0u);
    }

    // 100 cancelled streams
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"a\"}}]}\n\n");
        });
        for (int i = 0; i < 100; ++i) {
            std::stop_source ss;
            (void)LlamaHttpClient::ChatCompletions(
                srv.port(), "", make_chat_body(true), "c" + std::to_string(i), ss.get_token(), {},
                [&](std::string_view) { ss.request_stop(); });
        }
        EXPECT_EQ(LlamaHttpClient::ActiveStreamSessionCount(), 0u);
    }

    // 100 early-EOF streams
    {
        LoopbackTcpServer srv([](SOCKET c) {
            send_all(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"p\"}}]}\n\n");
        });
        for (int i = 0; i < 100; ++i) {
            std::stop_source ss;
            auto res = LlamaHttpClient::ChatCompletions(
                srv.port(), "", make_chat_body(true), "e" + std::to_string(i), ss.get_token(), {}, nullptr);
            ASSERT_TRUE(res.has_value());
            EXPECT_EQ(res.value().finishReason, "interrupted");
        }
        EXPECT_EQ(LlamaHttpClient::ActiveStreamSessionCount(), 0u);
    }
}
