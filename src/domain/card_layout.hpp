#pragma once

#include <algorithm>

namespace st::domain {

struct RectDip {
    int left{0};
    int top{0};
    int right{0};
    int bottom{0};

    [[nodiscard]] constexpr int width() const noexcept { return right - left; }
    [[nodiscard]] constexpr int height() const noexcept { return bottom - top; }
    [[nodiscard]] constexpr bool empty() const noexcept { return right <= left || bottom <= top; }
};

[[nodiscard]] constexpr bool RectsOverlap(RectDip a, RectDip b) noexcept {
    if (a.empty() || b.empty()) {
        return false;
    }
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

struct CardLayoutInput {
    int contentMinWidthDip{300};
    int maxWidthDip{480};
    int cardHeightDip{140};
    bool isScreenshotCard{false};
    bool compareMode{false};
    bool interleavedCompare{false};
    bool pinned{false};
    bool copiedFeedback{false};
    bool hasSourceText{false};
};

struct CardToolbarLayout {
    int minCardWidthDip{336};
    int finalCardWidthDip{336};
    RectDip closeBtn{};
    RectDip compareBtn{};
    RectDip sentenceBtn{};
    RectDip pinBtn{};
    RectDip mainBtn{};
    RectDip copyBtn{};
    bool showCompareBtn{false};
    bool showSentenceBtn{false};
    bool mainBtnEnabled{true};
};

/// Pure C++20 single source of truth for CardSurface toolbar geometry and
/// zero-overlap minimum width calculation (B12, T15).
[[nodiscard]] constexpr CardToolbarLayout ComputeCardToolbarLayout(
    const CardLayoutInput& input) noexcept {
    constexpr int kPadXDip = 18;
    constexpr int kPadYDip = 12;
    constexpr int kBtnHDip = 24;
    constexpr int kRightGapDip = 6;
    constexpr int kLeftGapDip = 6;
    constexpr int kGroupGapDip = 8;

    // Close button in header top-right (26x26 DIP hit target)
    constexpr int kCloseSizeDip = 26;
    constexpr int kCloseTopDip = 8;

    // Stable reserved widths so toggling Pin/Copy never shifts neighboring buttons.
    constexpr int kCopyWDip = 68;      // wide enough for "已复制" + icon
    constexpr int kMainWDip = 68;      // wide enough for "在主窗打开" / "编辑原文"
    constexpr int kPinWDip = 64;       // wide enough for "已固定" + icon
    constexpr int kCompareWDip = 58;   // "对照" / "收起"
    constexpr int kSentenceWDip = 68;  // "逐句" / "分栏"

    CardToolbarLayout out;
    out.showCompareBtn = input.hasSourceText;
    out.showSentenceBtn = input.hasSourceText && input.compareMode;
    out.mainBtnEnabled = true;

    int rightGroupW = kCopyWDip + kRightGapDip + kMainWDip + kRightGapDip + kPinWDip;
    int leftGroupW = 0;
    if (out.showCompareBtn) {
        leftGroupW += kCompareWDip;
    }
    if (out.showSentenceBtn) {
        leftGroupW += kLeftGapDip + kSentenceWDip;
    }

    const int toolbarMinCardW =
        kPadXDip * 2 + leftGroupW + (leftGroupW > 0 ? kGroupGapDip : 0) + rightGroupW;
    const int baseFloor = input.isScreenshotCard ? 336 : 300;
    out.minCardWidthDip = std::max({baseFloor, toolbarMinCardW, input.contentMinWidthDip});
    const int effectiveMax = std::max(out.minCardWidthDip, input.maxWidthDip);
    out.finalCardWidthDip = std::clamp(out.minCardWidthDip, out.minCardWidthDip, effectiveMax);

    // Header close button
    out.closeBtn = RectDip{
        out.finalCardWidthDip - kPadXDip - kCloseSizeDip,
        kCloseTopDip,
        out.finalCardWidthDip - kPadXDip,
        kCloseTopDip + kCloseSizeDip,
    };

    // Footer buttons laid out from bottom edge
    const int footerTop = std::max(kCloseTopDip + kCloseSizeDip + 8, input.cardHeightDip - kPadYDip - kBtnHDip);
    const int footerBottom = footerTop + kBtnHDip;

    // Right group: [Pin] [Main] [Copy]
    int rx = out.finalCardWidthDip - kPadXDip;
    out.copyBtn = RectDip{rx - kCopyWDip, footerTop, rx, footerBottom};
    rx = out.copyBtn.left - kRightGapDip;

    out.mainBtn = RectDip{rx - kMainWDip, footerTop, rx, footerBottom};
    rx = out.mainBtn.left - kRightGapDip;

    out.pinBtn = RectDip{rx - kPinWDip, footerTop, rx, footerBottom};

    // Left group: [Compare] [Sentence]
    int lx = kPadXDip;
    if (out.showCompareBtn) {
        out.compareBtn = RectDip{lx, footerTop, lx + kCompareWDip, footerBottom};
        lx = out.compareBtn.right + kLeftGapDip;
    }
    if (out.showSentenceBtn) {
        out.sentenceBtn = RectDip{lx, footerTop, lx + kSentenceWDip, footerBottom};
    }

    return out;
}

}  // namespace st::domain
