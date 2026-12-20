#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <wil/com.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "SurfaceManager.hpp"

namespace st::platform::windows::ui {

/// Native transient result card drawn in-process via DComp + Direct2D + DirectWrite (§9.4).
class CardSurface {
public:
    static constexpr int kMinWidthDip = 300;
    static constexpr int kMaxWidthDip = 480;
    static constexpr int kCompareMinWidthDip = 520;
    static constexpr int kCompareMaxWidthDip = 740;
    static constexpr int kInterleavedMinWidthDip = 460;
    static constexpr int kInterleavedMaxWidthDip = 620;
    static constexpr int kMaxHeightDip = 460;
    static constexpr int kPadXDip = 18;
    static constexpr int kPadYDip = 12;

    struct Callbacks {
        std::function<bool(const std::string& utf8)> onCopy;
        std::function<void(const CardTransferPayload& payload)> onOpenInMain;
        std::function<void(const std::string& requestId)> onCancel;
        std::function<void()> onUserDismissed;
        std::function<void()> onPinChanged;
        std::function<void(CardSurface* self)> onClosed;
    };

    CardSurface(SurfaceManager& manager, HINSTANCE hInstance, const CardRequest& request,
                Callbacks callbacks);
    ~CardSurface();

    CardSurface(const CardSurface&) = delete;
    CardSurface& operator=(const CardSurface&) = delete;

    bool CreateAndShow();
    void DestroyImmediate();
    void BeginFadeOutAndClose(UINT durationMs);

    void UpdateSource(const std::wstring& sourcePreview, const std::string& fullSourceUtf8,
                      bool hasLowConfidenceOcr);
    void RecreateDCompResources();
    void SetStageLabel(const std::wstring& stageLabel);
    void AppendDeltaUtf8(const std::string& deltaUtf8);
    void SetCompletedUtf8(const std::string& fullTextUtf8, bool truncated,
                          bool interrupted = false);
    void SetErrorText(const std::wstring& errorText);

    void NotifyGlobalCursorMoved(POINT pt);
    bool ContainsScreenPoint(POINT screenPt) const noexcept;

    const std::string& requestId() const noexcept { return request_.requestId; }
    std::uint64_t generation() const noexcept { return request_.generation; }
    bool isHoverCard() const noexcept { return request_.isHoverCard; }
    bool isPinned() const noexcept { return pinned_; }
    bool isClosing() const noexcept { return closing_; }
    bool isOpen() const noexcept { return hwnd_ != nullptr; }

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void MeasureAndResize(bool animateEnter);
    void UpdateButtonRects();
    void Render();
    bool RenderToSurface(IDCompositionSurface* targetSurface);
    void RenderGdiFallback(HDC hdc);
    void CommitDCompOpacityAnimation(float from, float to, UINT durationMs, bool enterSlide);
    void StartAutoDismissTimer();
    void PauseAutoDismissTimer();
    void ActivateForSelection();
    void TogglePin();
    void ActivateFocusedButton();
    void CycleButtonFocus(int delta);
    RECT GetButtonRectDip(int btnIdx) const noexcept {
        switch (btnIdx) {
            case 0: return copyBtnDip_;
            case 1: return pinBtnDip_;
            case 2: return mainBtnDip_;
            case 3: return closeBtnDip_;
            case 4: return compareBtnDip_;
            case 5: return sentenceBtnDip_;
            default: return RECT{0, 0, 0, 0};
        }
    }
    void RaiseUiaCompletionNotification();

    struct CardUiaProvider;
    CardUiaProvider* uiaProvider_{nullptr};

    int DipToPx(int dip) const noexcept;
    float DipToPxF(float dip) const noexcept;

    SurfaceManager& manager_;
    HINSTANCE hInstance_{nullptr};
    CardRequest request_;
    Callbacks callbacks_;

    HWND hwnd_{nullptr};
    UINT dpi_{96};
    bool pinned_{false};
    bool hovered_{false};
    bool closing_{false};
    bool completed_{false};
    bool failed_{false};
    bool placedAbove_{false};
    bool waitingSkeleton_{true};
    bool hasPendingResize_{false};
    bool compareMode_{false};
    bool interleavedCompare_{false};
    bool hoverLeaveTimerActive_{false};
    bool copiedFeedback_{false};
    bool truncated_{false};
    bool interrupted_{false};
    bool userScrolledUp_{false};

    std::wstring stageLabel_{L"正在加载…"};
    std::wstring sourceText_;
    std::vector<std::wstring> cachedSourceSentences_;
    std::string pendingUtf8Bytes_;
    std::wstring translatedText_;
    std::string translatedUtf8_;
    int scrollOffsetDip_{0};
    int sourceScrollOffsetDip_{0};
    int sourceContentHeightDip_{0};
    int bodyContentHeightDip_{0};
    int bodyViewportHeightDip_{0};
    int contentHeightDip_{0};
    int currentWidthDip_{300};
    int currentHeightDip_{110};
    int surfaceWidthPx_{0};
    int surfaceHeightPx_{0};
    float sourceLeftDip_{0.0f};
    float sourceRightDip_{0.0f};
    float bodyLeftDip_{0.0f};
    float bodyRightDip_{0.0f};
    float bodyAreaTopDip_{0.0f};
    float bodyAreaBottomDip_{0.0f};
    float headerHeightDip_{42.0f};
    float footerHeightDip_{44.0f};
    float calloutTopDip_{0.0f};
    float calloutHeightDip_{0.0f};
    RECT cardScreenRect_{};

    // Action button rects in DIPs (relative to client top-left)
    RECT compareBtnDip_{};
    RECT sentenceBtnDip_{};
    RECT copyBtnDip_{};
    RECT pinBtnDip_{};
    RECT mainBtnDip_{};
    RECT closeBtnDip_{};
    int hoveredBtnIndex_{-1};
    int pressedBtnIndex_{-1};
    int focusedBtnIndex_{-1};
    bool keyboardFocusVisible_{false};

    // Free window dragging
    bool draggingWindow_{false};
    bool userMoved_{false};
    POINT dragStartCursorPx_{};
    POINT dragStartWinOriginPx_{};

    // Drag text selection inside CardSurface via IDWriteTextLayout::HitTestPoint (§9.4)
    bool selectingText_{false};
    UINT32 selAnchorPos_{0};
    UINT32 selActivePos_{0};
    bool hasTextSelection_() const noexcept { return selAnchorPos_ != selActivePos_; }
    std::string GetSelectedOrFullUtf8() const;

    struct InterleavedBlock {
        std::wstring source;
        std::wstring translated;
        wil::com_ptr<IDWriteTextLayout> sourceLayout;
        wil::com_ptr<IDWriteTextLayout> translatedLayout;
        float topDip{0.0f};
        float sourceYDip{0.0f};
        float sourceHeightDip{0.0f};
        float transYDip{0.0f};
        float transHeightDip{0.0f};
        float totalHeightDip{0.0f};
        float cachedTextWidthDip{0.0f};
    };
    std::vector<InterleavedBlock> interleavedBlocks_;

    wil::com_ptr<IDCompositionTarget> dcompTarget_;
    wil::com_ptr<IDCompositionVisual> rootVisual_;
    wil::com_ptr<IDCompositionSurface> surface_;
    wil::com_ptr<IDWriteTextLayout> sourceLayout_;
    wil::com_ptr<IDWriteTextLayout> bodyLayout_;
};

}  // namespace st::platform::windows::ui
