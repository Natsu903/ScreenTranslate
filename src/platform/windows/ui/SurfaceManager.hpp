#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <wil/com.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace st::platform::windows::ui {

class CardSurface;

struct CardTransferPayload {
    std::string requestId;
    std::string sourceUtf8;
    std::string translatedUtf8;
    std::string sourceLang{"自动检测"};
    std::string targetLang{"简体中文"};
    std::string status{"idle"};  // idle | running | done | cancelled | error
    std::string finishReason;    // stop | length | cancelled | error | cache_hit | ""
    bool lowConfidenceOcr{false};
    bool truncated{false};
};

struct CardRequest {
    std::string requestId;
    std::uint64_t generation{0};
    bool isHoverCard{false};
    bool isScreenshotCard{false};
    bool hasLowConfidenceOcr{false};
    bool tooLongForCard{false};
    std::wstring sourceLangLabel;
    std::wstring targetLangLabel;
    std::string sourceLangUtf8{"自动检测"};
    std::string targetLangUtf8{"简体中文"};
    std::wstring sourcePreview;
    std::string fullSourceUtf8;
    RECT anchorRectPx{};
    bool darkMode{false};
    bool reduceMotion{false};
};

struct SurfaceManagerCallbacks {
    std::function<bool(const std::string& utf8)> onCopyText;
    std::function<void(const CardTransferPayload& payload)> onOpenInMainWindow;
    std::function<void(const std::string& requestId)> onCancelRequest;
    std::function<void()> onCardUserDismissed;
    std::function<void(bool hasUnpinned)> onUnpinnedCardStateChanged;
};

/// Shared lazy D3D11/D2D1/DWrite/DComp device owner for native transient cards (§9.4).
/// Releases all graphics devices 3 seconds after the last surface closes.
class SurfaceManager {
public:
    SurfaceManager();
    ~SurfaceManager();

    SurfaceManager(const SurfaceManager&) = delete;
    SurfaceManager& operator=(const SurfaceManager&) = delete;

    void Initialize(HINSTANCE hInstance, HWND messageHwnd, SurfaceManagerCallbacks callbacks);
    void Shutdown();

    /// Shows a new native card (fading out any existing unpinned card in 90ms).
    void ShowCard(const CardRequest& request);

    bool HasCard(const std::string& requestId, std::uint64_t generation) const;
    void UpdateCardSource(const std::string& requestId, std::uint64_t generation,
                          const std::wstring& sourcePreview, const std::string& fullSourceUtf8,
                          bool hasLowConfidenceOcr);
    void UpdateCardStage(const std::string& requestId, std::uint64_t generation,
                         const std::wstring& stageLabel);
    void AppendCardDelta(const std::string& requestId, std::uint64_t generation,
                         const std::string& deltaUtf8);
    void CompleteCard(const std::string& requestId, std::uint64_t generation,
                      const std::string& fullTextUtf8, bool truncated,
                      bool interrupted = false);
    void FailCard(const std::string& requestId, std::uint64_t generation,
                  const std::wstring& errorText);

    void NotifyCursorMoved(POINT cursorScreenPt);
    bool HandleOutsideClick(POINT screenPt);
    bool CloseUnpinnedCards();
    void CloseAllCards();
    void CloseUnpinnedHoverCards();
    bool HasUnpinnedCard() const noexcept;
    void SetOverlayActive(bool active);

    bool EnsureDevices();
    bool RebuildDevicesOnReset();

    ID3D11Device* d3dDevice() const noexcept { return d3dDevice_.get(); }
    ID2D1DeviceContext* d2dContext() const noexcept { return d2dContext_.get(); }
    IDCompositionDevice* dcompDevice() const noexcept { return dcompDevice_.get(); }
    IDWriteFactory* dwriteFactory() const noexcept { return dwriteFactory_.get(); }
    IDWriteFontFallback* fontFallback() const noexcept { return fontFallback_.get(); }
    bool isGdiFallback() const noexcept { return gdiFallback_; }

private:
    void OnCardClosed(CardSurface* card);
    void SyncUnpinnedCardWatch();
    void ScheduleDeviceReleaseTimer();
    void CancelDeviceReleaseTimer();
    void ReleaseDevices();
    static void CALLBACK ReleaseTimerProc(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);

    HINSTANCE hInstance_{nullptr};
    HWND messageHwnd_{nullptr};
    SurfaceManagerCallbacks callbacks_;

    std::unique_ptr<CardSurface> unpinnedCard_;
    std::vector<std::unique_ptr<CardSurface>> pinnedCards_;
    std::vector<std::unique_ptr<CardSurface>> closingCards_;

    wil::com_ptr<ID3D11Device> d3dDevice_;
    wil::com_ptr<ID2D1Device> d2dDevice_;
    wil::com_ptr<ID2D1DeviceContext> d2dContext_;
    wil::com_ptr<IDCompositionDevice> dcompDevice_;
    wil::com_ptr<IDWriteFactory> dwriteFactory_;
    wil::com_ptr<IDWriteFontFallback> fontFallback_;
    bool gdiFallback_{false};
    bool overlayActive_{false};
    bool lastReportedHasUnpinned_{false};
};

}  // namespace st::platform::windows::ui
