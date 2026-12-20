#include "adapters/settings/dpapi_secret_store.hpp"
#include "domain/clock.hpp"
#include "domain/token_bucket.hpp"
#include "translation/openai_protocol.hpp"

#include <boost/json.hpp>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <string>

using namespace st::adapters::settings;
using namespace st::domain;
using namespace st::translation;
using namespace std::chrono_literals;

TEST(TokenBucketTest, AllowsBurstAndRefillsAtConfiguredRate) {
    FakeClock clock;
    TokenBucket bucket(5.0, 8.0, clock.now());

    for (int i = 0; i < 8; ++i) {
        EXPECT_TRUE(bucket.try_acquire(clock.now()));
    }
    EXPECT_FALSE(bucket.try_acquire(clock.now()));
    EXPECT_GE(bucket.retry_after_seconds(clock.now()), 1);

    clock.advance(200ms);
    EXPECT_TRUE(bucket.try_acquire(clock.now()));
    EXPECT_FALSE(bucket.try_acquire(clock.now()));
}

TEST(OpenAiProtocolTest, AcceptsValidTextAndTextArrayMessages) {
    const std::string body = R"({
        "model": "Hy-MT3-1.8B-Q8_0",
        "messages": [
            {"role": "system", "content": "Translate cleanly."},
            {"role": "user", "content": [{"type": "text", "text": "Hello "}, {"type": "text", "text": "world"}]}
        ],
        "stream": true,
        "stream_options": {"include_usage": true},
        "temperature": 0.2,
        "top_p": 0.6,
        "max_tokens": 128
    })";

    auto parsed = parse_and_validate_chat_request(body, "Hy-MT3-1.8B-Q8_0");
    ASSERT_TRUE(std::holds_alternative<OpenAiChatRequest>(parsed));
    const auto& req = std::get<OpenAiChatRequest>(parsed);
    EXPECT_EQ(req.model, "Hy-MT3-1.8B-Q8_0");
    ASSERT_EQ(req.messages.size(), 2u);
    EXPECT_EQ(req.messages[1].content, "Hello world");
    EXPECT_TRUE(req.stream);
    EXPECT_TRUE(req.includeUsage);
    EXPECT_EQ(req.maxTokens, 128);
}

TEST(OpenAiProtocolTest, RejectsUnsupportedFieldsAndUnknownModels) {
    // Unknown model -> 404
    auto r1 = parse_and_validate_chat_request(
        R"({"model":"Hy-MT3-7B","messages":[{"role":"user","content":"hi"}]})",
        "Hy-MT3-1.8B-Q8_0");
    ASSERT_TRUE(std::holds_alternative<OpenAiError>(r1));
    EXPECT_EQ(std::get<OpenAiError>(r1).httpStatus, 404);

    // Image content part -> 400
    auto r2 = parse_and_validate_chat_request(
        R"({"model":"Hy-MT3-1.8B-Q8_0","messages":[{"role":"user","content":[{"type":"image_url","image_url":{"url":"x"}}]}]})",
        "Hy-MT3-1.8B-Q8_0");
    ASSERT_TRUE(std::holds_alternative<OpenAiError>(r2));
    EXPECT_EQ(std::get<OpenAiError>(r2).httpStatus, 400);

    // n != 1 -> 400
    auto r3 = parse_and_validate_chat_request(
        R"({"model":"Hy-MT3-1.8B-Q8_0","messages":[{"role":"user","content":"hi"}],"n":2})",
        "Hy-MT3-1.8B-Q8_0");
    ASSERT_TRUE(std::holds_alternative<OpenAiError>(r3));
    EXPECT_EQ(std::get<OpenAiError>(r3).httpStatus, 400);
    EXPECT_EQ(std::get<OpenAiError>(r3).param, "n");

    // Conflicting max_tokens & max_completion_tokens -> 400
    auto r4 = parse_and_validate_chat_request(
        R"({"model":"Hy-MT3-1.8B-Q8_0","messages":[{"role":"user","content":"hi"}],"max_tokens":64,"max_completion_tokens":32})",
        "Hy-MT3-1.8B-Q8_0");
    ASSERT_TRUE(std::holds_alternative<OpenAiError>(r4));
    EXPECT_EQ(std::get<OpenAiError>(r4).httpStatus, 400);

    // Explicit null optional unsupported fields -> accepted
    auto r5 = parse_and_validate_chat_request(
        R"({"model":"Hy-MT3-1.8B-Q8_0","messages":[{"role":"user","content":"hi"}],"tools":null,"response_format":null})",
        "Hy-MT3-1.8B-Q8_0");
    EXPECT_TRUE(std::holds_alternative<OpenAiChatRequest>(r5));

    // Non-null tools -> 400
    auto r6 = parse_and_validate_chat_request(
        R"({"model":"Hy-MT3-1.8B-Q8_0","messages":[{"role":"user","content":"hi"}],"tools":[]})",
        "Hy-MT3-1.8B-Q8_0");
    ASSERT_TRUE(std::holds_alternative<OpenAiError>(r6));
    EXPECT_EQ(std::get<OpenAiError>(r6).httpStatus, 400);
}

TEST(OpenAiProtocolTest, FormatsModelsCompletionsAndSseChunks) {
    auto listJson = boost::json::parse(format_models_list_json(std::string("Hy-MT3-1.8B-Q8_0")));
    EXPECT_EQ(listJson.as_object().at("data").as_array().size(), 1u);

    auto emptyJson = boost::json::parse(format_models_list_json(std::nullopt));
    EXPECT_TRUE(emptyJson.as_object().at("data").as_array().empty());

    TranslationResult res{"req-1", "保存", "stop", {16, 2}, {1.0, 2.0}};
    auto compJson = boost::json::parse(format_chat_completion_json("chatcmpl-1", 1797379200, "Hy-MT3-1.8B-Q8_0", res));
    EXPECT_EQ(compJson.as_object().at("usage").as_object().at("total_tokens").as_int64(), 18);

    auto usageChunk = boost::json::parse(format_chat_completion_chunk_json(
        "chatcmpl-1", 1797379200, "Hy-MT3-1.8B-Q8_0",
        std::nullopt, std::nullopt, std::nullopt, TokenUsage{16, 2}));
    EXPECT_TRUE(usageChunk.as_object().at("choices").as_array().empty());
    EXPECT_EQ(usageChunk.as_object().at("usage").as_object().at("total_tokens").as_int64(), 18);
}

TEST(DpapiApiKeyTest, CreatesMasksAndRotatesKey) {
    auto dir = std::filesystem::temp_directory_path() / "st_unit_apikey";
    std::filesystem::remove_all(dir);
    auto path = dir / "api_key.dpapi";

    auto k1 = DpapiSecretStore::load_or_create_api_key(path);
    ASSERT_TRUE(k1.has_value());
    EXPECT_EQ(k1.value().size(), 67u);  // "st-" + 64 hex chars
    EXPECT_EQ(DpapiSecretStore::mask_api_key(k1.value()), "st-••••" + k1.value().substr(63));

    auto k1Again = DpapiSecretStore::load_or_create_api_key(path);
    ASSERT_TRUE(k1Again.has_value());
    EXPECT_EQ(k1Again.value(), k1.value());

    auto k2 = DpapiSecretStore::rotate_api_key(path);
    ASSERT_TRUE(k2.has_value());
    EXPECT_NE(k2.value(), k1.value());

    std::filesystem::remove_all(dir);
}
