#include "domain/card_layout.hpp"

#include <gtest/gtest.h>

#include <array>
#include <utility>
#include <vector>

namespace {

using st::domain::CardLayoutInput;
using st::domain::ComputeCardToolbarLayout;
using st::domain::RectDip;
using st::domain::RectsOverlap;

}  // namespace

// T15 (B12): Exhaustively verify zero pairwise button overlaps across all card modes & states.
TEST(CardLayoutTest, T15_ZeroButtonOverlapAcrossAllModesAndStates) {
    struct ModeConfig {
        const char* name;
        bool isScreenshot;
        bool compareMode;
        bool interleaved;
        int contentMinW;
        int maxW;
    };

    const std::array<ModeConfig, 6> modes{{
        {"standard-compact", false, false, false, 200, 480},
        {"screenshot-compact", true, false, false, 200, 480},
        {"screenshot-wide", true, false, false, 420, 480},
        {"compare-side-by-side", true, true, false, 300, 740},
        {"compare-interleaved", true, true, true, 300, 620},
        {"selection-compare", false, true, false, 240, 740},
    }};

    for (const auto& m : modes) {
        for (bool pinned : {false, true}) {
            for (bool copied : {false, true}) {
                for (bool hasSource : {false, true}) {
                    CardLayoutInput in;
                    in.contentMinWidthDip = m.contentMinW;
                    in.maxWidthDip = m.maxW;
                    in.cardHeightDip = 140;
                    in.isScreenshotCard = m.isScreenshot;
                    in.compareMode = m.compareMode;
                    in.interleavedCompare = m.interleaved;
                    in.pinned = pinned;
                    in.copiedFeedback = copied;
                    in.hasSourceText = hasSource;

                    const auto layout = ComputeCardToolbarLayout(in);
                    if (m.isScreenshot) {
                        EXPECT_GE(layout.minCardWidthDip, 336) << m.name;
                    }
                    EXPECT_LE(layout.minCardWidthDip, layout.finalCardWidthDip);

                    std::vector<std::pair<const char*, RectDip>> rects;
                    rects.emplace_back("close", layout.closeBtn);
                    rects.emplace_back("pin", layout.pinBtn);
                    rects.emplace_back("main", layout.mainBtn);
                    rects.emplace_back("copy", layout.copyBtn);
                    if (layout.showCompareBtn) {
                        rects.emplace_back("compare", layout.compareBtn);
                    }
                    if (layout.showSentenceBtn) {
                        rects.emplace_back("sentence", layout.sentenceBtn);
                    }

                    for (std::size_t i = 0; i < rects.size(); ++i) {
                        EXPECT_GE(rects[i].second.left, 0)
                            << m.name << " " << rects[i].first;
                        EXPECT_LE(rects[i].second.right, layout.finalCardWidthDip)
                            << m.name << " " << rects[i].first;
                        for (std::size_t j = i + 1; j < rects.size(); ++j) {
                            EXPECT_FALSE(RectsOverlap(rects[i].second, rects[j].second))
                                << "Overlap in mode=" << m.name
                                << " pinned=" << pinned
                                << " copied=" << copied
                                << " hasSource=" << hasSource
                                << " between " << rects[i].first
                                << " and " << rects[j].first;
                        }
                    }
                }
            }
        }
    }
}

TEST(CardLayoutTest, PinAndCopyWidthsStayStableOnToggle) {
    CardLayoutInput off;
    off.isScreenshotCard = true;
    off.hasSourceText = true;
    off.pinned = false;
    off.copiedFeedback = false;

    CardLayoutInput on = off;
    on.pinned = true;
    on.copiedFeedback = true;

    const auto lOff = ComputeCardToolbarLayout(off);
    const auto lOn = ComputeCardToolbarLayout(on);
    EXPECT_EQ(lOff.pinBtn.left, lOn.pinBtn.left);
    EXPECT_EQ(lOff.pinBtn.right, lOn.pinBtn.right);
    EXPECT_EQ(lOff.copyBtn.left, lOn.copyBtn.left);
    EXPECT_EQ(lOff.copyBtn.right, lOn.copyBtn.right);
    EXPECT_EQ(lOff.mainBtn.left, lOn.mainBtn.left);
    EXPECT_EQ(lOff.mainBtn.right, lOn.mainBtn.right);
}
