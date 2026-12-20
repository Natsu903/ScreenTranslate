#include "translation/chunker.hpp"
#include "translation/prompt_builder.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace st::translation;
using namespace st::domain;

namespace {

bool is_valid_utf8(std::string_view s) noexcept {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        std::size_t len = 0;
        if ((c & 0x80U) == 0) len = 1;
        else if ((c & 0xE0U) == 0xC0U) len = 2;
        else if ((c & 0xF0U) == 0xE0U) len = 3;
        else if ((c & 0xF8U) == 0xF0U) len = 4;
        else return false;
        if (i + len > s.size()) return false;
        for (std::size_t j = 1; j < len; ++j) {
            if ((static_cast<unsigned char>(s[i + j]) & 0xC0U) != 0x80U) return false;
        }
        i += len;
    }
    return true;
}

}  // namespace

TEST(PromptBuilderTest, BuildsSingleUserMessageWithoutSystem) {
    auto msgs = build_desktop_messages("Line 1\nLine 2 \"quoted\" \\ {{name}} %% %s", "简体中文");
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_EQ(msgs[0].role, "user");
    EXPECT_NE(msgs[0].content.find("将以下文本翻译为简体中文"), std::string::npos);
    EXPECT_NE(msgs[0].content.find("{{name}} %% %s"), std::string::npos);
}

TEST(ChunkerTest, PreservesParagraphsAndBlankLines) {
    const std::string input = "First paragraph.\n\nSecond paragraph.\n\n\nThird paragraph.";
    ChunkConfig cfg{100, 50, 10};  // max_input_tokens = 40
    auto countFn = [](std::string_view s) {
        return Outcome<int>::ok(static_cast<int>(s.size()));
    };

    auto res = chunk_text(input, countFn, cfg);
    ASSERT_TRUE(res.has_value());
    EXPECT_GE(res.value().size(), 2u);

    std::vector<std::string> parts;
    for (const auto& c : res.value()) {
        parts.push_back(c.text);
    }
    EXPECT_EQ(reassemble_chunks(res.value(), parts), input);
}

TEST(ChunkerTest, BisectsLongUtf8TextWithoutCorruptingCodepoints) {
    std::string cjk;
    for (int i = 0; i < 60; ++i) {
        cjk += "中文";
    }
    ChunkConfig cfg{60, 20, 10};  // max_input_tokens = 30
    auto countFn = [](std::string_view s) {
        return Outcome<int>::ok(static_cast<int>(s.size()));
    };

    auto res = chunk_text(cjk, countFn, cfg);
    ASSERT_TRUE(res.has_value());
    EXPECT_GT(res.value().size(), 1u);

    std::vector<std::string> parts;
    for (const auto& c : res.value()) {
        EXPECT_TRUE(is_valid_utf8(c.text));
        parts.push_back(c.text);
    }
    EXPECT_EQ(reassemble_chunks(res.value(), parts), cjk);
}

TEST(ChunkerTest, SplitTruncatedChunkProducesValidUtf8Halves) {
    const std::string chunk = "Alpha {{user_name}} beta 中文内容测试 gamma %s delta.";
    auto halves = split_truncated_chunk(chunk);
    ASSERT_EQ(halves.size(), 2u);
    EXPECT_TRUE(is_valid_utf8(halves[0].text));
    EXPECT_TRUE(is_valid_utf8(halves[1].text));
    EXPECT_EQ(halves[0].text + halves[1].text, chunk);
}

TEST(ChunkerTest, C03_T18_FastChunking400SentencesUnder80Callbacks) {
    std::string input;
    for (int i = 0; i < 400; ++i) {
        input += "Please save your changes before closing. ";
    }
    ChunkConfig cfg{4096, 2048, 64};  // max_input_tokens = 1984
    int callbacks = 0;
    auto countFn = [&](std::string_view s) {
        ++callbacks;
        return Outcome<int>::ok(estimate_tokens_fallback(s) + 24);
    };

    auto res = chunk_text(input, countFn, cfg);
    ASSERT_TRUE(res.has_value());
    EXPECT_LE(callbacks, 80) << "Expected <= 80 callbacks, got " << callbacks;
    std::vector<std::string> parts;
    for (const auto& c : res.value()) {
        EXPECT_FALSE(c.text.empty());
        EXPECT_LE(estimate_tokens_fallback(c.text) + 24, cfg.max_input_tokens());
        parts.push_back(c.text);
    }
    EXPECT_EQ(reassemble_chunks(res.value(), parts), input);
    RecordProperty("c03_callbacks_400_sentences", callbacks);
}

TEST(ChunkerTest, C03_TrailingBlankLinesFoldedAndCancellationHonored) {
    const std::string input = "Hello world.\n\nSecond paragraph.\n\n\n   ";
    ChunkConfig cfg{100, 50, 10};  // max_input_tokens = 40
    auto countFn = [](std::string_view s) {
        return Outcome<int>::ok(static_cast<int>(s.size()));
    };
    auto res = chunk_text(input, countFn, cfg);
    ASSERT_TRUE(res.has_value());
    ASSERT_FALSE(res.value().empty());
    EXPECT_FALSE(res.value().back().text.empty());

    // Cancellation
    ChunkConfig cancelCfg{100, 50, 10};
    cancelCfg.shouldCancel = [] { return true; };
    auto cancelRes = chunk_text(input, countFn, cancelCfg);
    ASSERT_FALSE(cancelRes.has_value());
    EXPECT_EQ(cancelRes.error().code, ErrorCode::Cancelled);
}
