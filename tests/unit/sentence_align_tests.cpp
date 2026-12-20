#include "domain/sentence_align.hpp"

#include <gtest/gtest.h>

namespace {

using st::domain::AlignedSegment;
using st::domain::align_sentence_pairs;
using st::domain::split_sentences_wide;

TEST(SentenceAlignTest, ExactMultiSentenceEnToZh) {
    const std::wstring src = L"First sentence. Second sentence? Third sentence!";
    const std::wstring dst = L"第一句。第二句？第三句！";

    const auto pairs = align_sentence_pairs(src, dst, false);
    ASSERT_EQ(pairs.size(), 3u);
    EXPECT_EQ(pairs[0].source, L"First sentence.");
    EXPECT_EQ(pairs[0].translated, L"第一句。");
    EXPECT_EQ(pairs[1].source, L"Second sentence?");
    EXPECT_EQ(pairs[1].translated, L"第二句？");
    EXPECT_EQ(pairs[2].source, L"Third sentence!");
    EXPECT_EQ(pairs[2].translated, L"第三句！");
}

TEST(SentenceAlignTest, PreservesParagraphBoundaries) {
    const std::wstring src = L"Para one A. Para one B.\nPara two.";
    const std::wstring dst = L"第一段甲。\n第二段甲。第二段乙。";

    const auto pairs = align_sentence_pairs(src, dst, false);
    ASSERT_EQ(pairs.size(), 2u);
    EXPECT_EQ(pairs[0].source, L"Para one A. Para one B.");
    EXPECT_EQ(pairs[0].translated, L"第一段甲。");
    EXPECT_EQ(pairs[1].source, L"Para two.");
    EXPECT_EQ(pairs[1].translated, L"第二段甲。第二段乙。");
}

TEST(SentenceAlignTest, SkipsDecimalsVersionsFilenamesAndAbbreviations) {
    const std::wstring src =
        L"Hy-MT3-1.8B uses v2.7.12 in main.cpp (e.g. 3.14 ms). Second sentence!";
    const auto sents = split_sentences_wide(src);
    ASSERT_EQ(sents.size(), 2u);
    EXPECT_EQ(sents[0], L"Hy-MT3-1.8B uses v2.7.12 in main.cpp (e.g. 3.14 ms).");
    EXPECT_EQ(sents[1], L"Second sentence!");
}

TEST(SentenceAlignTest, HandlesSplitTranslationOneToMany) {
    const std::wstring src =
        L"The local model loads on demand and unloads after idle timeout. "
        L"Short confirmation.";
    const std::wstring dst =
        L"本地模型按需加载。并在空闲超时后自动卸载。简短确认。";

    const auto pairs = align_sentence_pairs(src, dst, false);
    ASSERT_EQ(pairs.size(), 2u);
    EXPECT_EQ(pairs[0].source,
              L"The local model loads on demand and unloads after idle timeout.");
    EXPECT_EQ(pairs[0].translated, L"本地模型按需加载。并在空闲超时后自动卸载。");
    EXPECT_EQ(pairs[1].source, L"Short confirmation.");
    EXPECT_EQ(pairs[1].translated, L"简短确认。");
}

TEST(SentenceAlignTest, HandlesMergedTranslationManyToOne) {
    const std::wstring src = L"One. Two. Three.";
    const std::wstring dst = L"一和二。三。";

    const auto pairs = align_sentence_pairs(src, dst, false);
    ASSERT_EQ(pairs.size(), 2u);
    EXPECT_FALSE(pairs[0].source.empty());
    EXPECT_FALSE(pairs[1].source.empty());
    EXPECT_EQ(pairs[0].translated, L"一和二。");
    EXPECT_EQ(pairs[1].translated, L"三。");
}

TEST(SentenceAlignTest, HandlesStreamingPartialTranslation) {
    const std::wstring src = L"First sentence. Second sentence. Third sentence.";
    const std::wstring dst = L"第一句。";

    const auto pairs = align_sentence_pairs(src, dst, true);
    ASSERT_EQ(pairs.size(), 3u);
    EXPECT_EQ(pairs[0].source, L"First sentence.");
    EXPECT_EQ(pairs[0].translated, L"第一句。");
    EXPECT_EQ(pairs[1].source, L"Second sentence.");
    EXPECT_TRUE(pairs[1].translated.empty());
    EXPECT_EQ(pairs[2].source, L"Third sentence.");
    EXPECT_TRUE(pairs[2].translated.empty());
}

TEST(SentenceAlignTest, HandlesEmptyAndQuotesAndEllipses) {
    EXPECT_TRUE(align_sentence_pairs(L"", L"", false).empty());

    const auto onlySrc = align_sentence_pairs(L"Hello", L"", false);
    ASSERT_EQ(onlySrc.size(), 1u);
    EXPECT_EQ(onlySrc[0].source, L"Hello");
    EXPECT_TRUE(onlySrc[0].translated.empty());

    const auto quotes = split_sentences_wide(L"\"Hello?...\" \"World!\"");
    ASSERT_EQ(quotes.size(), 2u);
    EXPECT_EQ(quotes[0], L"\"Hello?...\"");
    EXPECT_EQ(quotes[1], L"\"World!\"");
}

}  // namespace
