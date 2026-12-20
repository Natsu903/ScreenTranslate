#include "SurfaceManager.hpp"
#include "CardSurface.hpp"
#include "domain/logger.hpp"

#include <dxgi1_2.h>

#include <algorithm>
#include <cstdio>
#include <unordered_map>

namespace st::platform::windows::ui {

namespace {

constexpr UINT_PTR kReleaseDevicesTimerId = 9201;

std::unordered_map<HWND, SurfaceManager*>& SurfaceTimerRegistry() {
    static std::unordered_map<HWND, SurfaceManager*> reg;
    return reg;
}

}  // namespace

SurfaceManager::SurfaceManager() = default;

SurfaceManager::~SurfaceManager() {
    Shutdown();
    if (messageHwnd_) {
        SurfaceTimerRegistry().erase(messageHwnd_);
    }
}

void SurfaceManager::Initialize(HINSTANCE hInstance, HWND messageHwnd,
                                SurfaceManagerCallbacks callbacks) {
    hInstance_ = hInstance ? hInstance : ::GetModuleHandleW(nullptr);
    messageHwnd_ = messageHwnd;
    callbacks_ = std::move(callbacks);
    if (messageHwnd_) {
        SurfaceTimerRegistry()[messageHwnd_] = this;
    }
}

void SurfaceManager::Shutdown() {
    CancelDeviceReleaseTimer();
    if (unpinnedCard_) {
        unpinnedCard_->DestroyImmediate();
        unpinnedCard_.reset();
    }
    for (auto& c : pinnedCards_) {
        c->DestroyImmediate();
    }
    pinnedCards_.clear();
    for (auto& c : closingCards_) {
        c->DestroyImmediate();
    }
    closingCards_.clear();
    SyncUnpinnedCardWatch();
    ReleaseDevices();
}

bool SurfaceManager::EnsureDevices() {
    CancelDeviceReleaseTimer();
    if (dcompDevice_ && d3dDevice_ && d2dContext_) {
        return true;
    }
    if (gdiFallback_) {
        return false;
    }

    D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    const HRESULT hwHr = ::D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &d3dDevice_, nullptr, nullptr);
    if (FAILED(hwHr)) {
        const HRESULT warpHr = ::D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &d3dDevice_, nullptr, nullptr);
        if (FAILED(warpHr)) {
            st::domain::log_error("graphics", "d3d11_create_failed",
                                  "D3D11 hardware and WARP device creation failed; falling back to GDI");
            gdiFallback_ = true;
            return false;
        }
        st::domain::log_warn("graphics", "d3d11_warp_fallback",
                             "Hardware D3D11 failed; using WARP software rasterizer");
    } else {
        st::domain::log_debug("graphics", "d3d11_created", "Initialized D3D11 hardware device");
    }

    wil::com_ptr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice_->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        st::domain::log_error("graphics", "dxgi_qi_failed", "QueryInterface(IDXGIDevice) failed");
        ReleaseDevices();
        gdiFallback_ = true;
        return false;
    }

    wil::com_ptr<ID2D1Factory1> d2dFactory;
    if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2dFactory))) ||
        FAILED(d2dFactory->CreateDevice(dxgiDevice.get(), &d2dDevice_)) ||
        FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dContext_))) {
        st::domain::log_error("graphics", "d2d_create_failed", "Direct2D device/context creation failed");
        ReleaseDevices();
        gdiFallback_ = true;
        return false;
    }

    if (FAILED(::DCompositionCreateDevice(dxgiDevice.get(), IID_PPV_ARGS(&dcompDevice_)))) {
        st::domain::log_error("graphics", "dcomp_create_failed", "DirectComposition device creation failed");
        ReleaseDevices();
        gdiFallback_ = true;
        return false;
    }

    if (!dwriteFactory_) {
        ::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(dwriteFactory_.put()));
    }
    if (dwriteFactory_ && !fontFallback_) {
        wil::com_ptr<IDWriteFactory2> dw2;
        wil::com_ptr<IDWriteFontFallbackBuilder> builder;
        if (SUCCEEDED(dwriteFactory_->QueryInterface(IID_PPV_ARGS(&dw2))) &&
            SUCCEEDED(dw2->CreateFontFallbackBuilder(&builder)) && builder) {
            const wchar_t* fams[] = {L"Segoe UI Variable", L"Segoe UI", L"Microsoft YaHei UI",
                                     L"Yu Gothic UI"};
            const DWRITE_UNICODE_RANGE range{0x0000, 0x10FFFF};
            for (const wchar_t* fam : fams) {
                builder->AddMapping(&range, 1, &fam, 1);
            }
            builder->CreateFontFallback(&fontFallback_);
        }
    }

    return true;
}

bool SurfaceManager::RebuildDevicesOnReset() {
    ReleaseDevices();
    gdiFallback_ = false;
    if (!EnsureDevices()) {
        return false;
    }
    if (unpinnedCard_) {
        unpinnedCard_->RecreateDCompResources();
    }
    for (auto& c : pinnedCards_) {
        if (c) {
            c->RecreateDCompResources();
        }
    }
    return true;
}

void SurfaceManager::ReleaseDevices() {
    dcompDevice_.reset();
    d2dContext_.reset();
    d2dDevice_.reset();
    d3dDevice_.reset();
    fontFallback_.reset();
    dwriteFactory_.reset();
}

void SurfaceManager::ShowCard(const CardRequest& request) {
    CancelDeviceReleaseTimer();
    EnsureDevices();

    auto closeCardSafely = [&](std::unique_ptr<CardSurface> card, UINT fadeMs) {
        if (!card) {
            return;
        }
        if (callbacks_.onCancelRequest && !card->requestId().empty()) {
            callbacks_.onCancelRequest(card->requestId());
        }
        card->BeginFadeOutAndClose(fadeMs);
        if (card->isOpen()) {
            closingCards_.push_back(std::move(card));
        }
    };

    if (unpinnedCard_) {
        if (!unpinnedCard_->isPinned()) {
            // §9.4: fade out previous unpinned card in 90ms; never stack unpinned cards
            closeCardSafely(std::move(unpinnedCard_), 90);
        } else {
            pinnedCards_.push_back(std::move(unpinnedCard_));
        }
    }

    // Also close any previously pinned card that the user later unpinned
    for (auto it = pinnedCards_.begin(); it != pinnedCards_.end();) {
        if (*it && !(*it)->isPinned()) {
            auto c = std::move(*it);
            it = pinnedCards_.erase(it);
            closeCardSafely(std::move(c), 90);
        } else {
            ++it;
        }
    }

    CardSurface::Callbacks cb;
    cb.onCopy = callbacks_.onCopyText;
    cb.onOpenInMain = callbacks_.onOpenInMainWindow;
    cb.onCancel = callbacks_.onCancelRequest;
    cb.onUserDismissed = callbacks_.onCardUserDismissed;
    cb.onPinChanged = [this]() { SyncUnpinnedCardWatch(); };
    cb.onClosed = [this](CardSurface* self) { OnCardClosed(self); };

    auto card = std::make_unique<CardSurface>(*this, hInstance_, request, std::move(cb));
    if (card->CreateAndShow()) {
        unpinnedCard_ = std::move(card);
    }
    SyncUnpinnedCardWatch();
}

bool SurfaceManager::HasCard(const std::string& requestId, std::uint64_t generation) const {
    if (unpinnedCard_ && unpinnedCard_->requestId() == requestId &&
        unpinnedCard_->generation() == generation) {
        return true;
    }
    for (const auto& c : pinnedCards_) {
        if (c && c->requestId() == requestId && c->generation() == generation) {
            return true;
        }
    }
    return false;
}

void SurfaceManager::UpdateCardSource(const std::string& requestId, std::uint64_t generation,
                                      const std::wstring& sourcePreview,
                                      const std::string& fullSourceUtf8,
                                      bool hasLowConfidenceOcr) {
    if (unpinnedCard_ && unpinnedCard_->requestId() == requestId &&
        unpinnedCard_->generation() == generation) {
        unpinnedCard_->UpdateSource(sourcePreview, fullSourceUtf8, hasLowConfidenceOcr);
    }
    for (auto& c : pinnedCards_) {
        if (c && c->requestId() == requestId && c->generation() == generation) {
            c->UpdateSource(sourcePreview, fullSourceUtf8, hasLowConfidenceOcr);
        }
    }
}

void SurfaceManager::UpdateCardStage(const std::string& requestId, std::uint64_t generation,
                                     const std::wstring& stageLabel) {
    if (unpinnedCard_ && unpinnedCard_->requestId() == requestId &&
        unpinnedCard_->generation() == generation) {
        unpinnedCard_->SetStageLabel(stageLabel);
    }
    for (auto& c : pinnedCards_) {
        if (c && c->requestId() == requestId && c->generation() == generation) {
            c->SetStageLabel(stageLabel);
        }
    }
}

void SurfaceManager::AppendCardDelta(const std::string& requestId, std::uint64_t generation,
                                     const std::string& deltaUtf8) {
    if (unpinnedCard_ && unpinnedCard_->requestId() == requestId &&
        unpinnedCard_->generation() == generation) {
        unpinnedCard_->AppendDeltaUtf8(deltaUtf8);
    }
    for (auto& c : pinnedCards_) {
        if (c && c->requestId() == requestId && c->generation() == generation) {
            c->AppendDeltaUtf8(deltaUtf8);
        }
    }
}

void SurfaceManager::CompleteCard(const std::string& requestId, std::uint64_t generation,
                                  const std::string& fullTextUtf8, bool truncated,
                                  bool interrupted) {
    if (unpinnedCard_ && unpinnedCard_->requestId() == requestId &&
        unpinnedCard_->generation() == generation) {
        unpinnedCard_->SetCompletedUtf8(fullTextUtf8, truncated, interrupted);
    }
    for (auto& c : pinnedCards_) {
        if (c && c->requestId() == requestId && c->generation() == generation) {
            c->SetCompletedUtf8(fullTextUtf8, truncated, interrupted);
        }
    }
}

void SurfaceManager::FailCard(const std::string& requestId, std::uint64_t generation,
                              const std::wstring& errorText) {
    if (unpinnedCard_ && unpinnedCard_->requestId() == requestId &&
        unpinnedCard_->generation() == generation) {
        unpinnedCard_->SetErrorText(errorText);
    }
    for (auto& c : pinnedCards_) {
        if (c && c->requestId() == requestId && c->generation() == generation) {
            c->SetErrorText(errorText);
        }
    }
}

void SurfaceManager::NotifyCursorMoved(POINT cursorScreenPt) {
    if (unpinnedCard_) {
        unpinnedCard_->NotifyGlobalCursorMoved(cursorScreenPt);
    }
    for (auto& c : pinnedCards_) {
        if (c && !c->isPinned()) {
            c->NotifyGlobalCursorMoved(cursorScreenPt);
        }
    }
}

bool SurfaceManager::HasUnpinnedCard() const noexcept {
    if (unpinnedCard_ && !unpinnedCard_->isPinned()) {
        return true;
    }
    for (const auto& c : pinnedCards_) {
        if (c && !c->isPinned()) {
            return true;
        }
    }
    return false;
}

void SurfaceManager::SyncUnpinnedCardWatch() {
    const bool has = HasUnpinnedCard();
    if (has == lastReportedHasUnpinned_) {
        return;
    }
    lastReportedHasUnpinned_ = has;
    if (callbacks_.onUnpinnedCardStateChanged) {
        callbacks_.onUnpinnedCardStateChanged(has);
    }
}

bool SurfaceManager::HandleOutsideClick(POINT screenPt) {
    if (unpinnedCard_ && unpinnedCard_->ContainsScreenPoint(screenPt)) {
        return false;
    }
    for (const auto& c : pinnedCards_) {
        if (c && c->ContainsScreenPoint(screenPt)) {
            return false;
        }
    }
    return CloseUnpinnedCards();
}

bool SurfaceManager::CloseUnpinnedCards() {
    bool anyClosed = false;
    auto closeOne = [&](std::unique_ptr<CardSurface> c) {
        if (!c) {
            return;
        }
        anyClosed = true;
        c->BeginFadeOutAndClose(90);
        if (c->isOpen()) {
            closingCards_.push_back(std::move(c));
        }
    };
    if (unpinnedCard_ && !unpinnedCard_->isPinned()) {
        closeOne(std::move(unpinnedCard_));
    }
    for (auto it = pinnedCards_.begin(); it != pinnedCards_.end();) {
        if (*it && !(*it)->isPinned()) {
            auto c = std::move(*it);
            it = pinnedCards_.erase(it);
            closeOne(std::move(c));
        } else {
            ++it;
        }
    }
    SyncUnpinnedCardWatch();
    return anyClosed;
}

void SurfaceManager::CloseAllCards() {
    // A05: lock-screen privacy clears ALL cards immediately (both unpinned AND pinned).
    auto destroyCard = [&](std::unique_ptr<CardSurface> c) {
        if (!c) {
            return;
        }
        if (callbacks_.onCancelRequest && !c->requestId().empty()) {
            callbacks_.onCancelRequest(c->requestId());
        }
        c->DestroyImmediate();
    };
    if (unpinnedCard_) {
        destroyCard(std::move(unpinnedCard_));
    }
    for (auto& c : pinnedCards_) {
        destroyCard(std::move(c));
    }
    pinnedCards_.clear();
    for (auto& c : closingCards_) {
        destroyCard(std::move(c));
    }
    closingCards_.clear();
    SyncUnpinnedCardWatch();
}

void SurfaceManager::CloseUnpinnedHoverCards() {
    auto closeHover = [&](std::unique_ptr<CardSurface> c) {
        if (!c) {
            return;
        }
        c->BeginFadeOutAndClose(90);
        if (c->isOpen()) {
            closingCards_.push_back(std::move(c));
        }
    };
    if (unpinnedCard_ && !unpinnedCard_->isPinned() && unpinnedCard_->isHoverCard()) {
        closeHover(std::move(unpinnedCard_));
    }
    for (auto it = pinnedCards_.begin(); it != pinnedCards_.end();) {
        if (*it && !(*it)->isPinned() && (*it)->isHoverCard()) {
            auto c = std::move(*it);
            it = pinnedCards_.erase(it);
            closeHover(std::move(c));
        } else {
            ++it;
        }
    }
    SyncUnpinnedCardWatch();
}

void SurfaceManager::SetOverlayActive(bool active) {
    overlayActive_ = active;
    if (active) {
        CancelDeviceReleaseTimer();
    } else if (!unpinnedCard_ && pinnedCards_.empty() && closingCards_.empty()) {
        ScheduleDeviceReleaseTimer();
    }
}

void SurfaceManager::OnCardClosed(CardSurface* card) {
    if (unpinnedCard_.get() == card) {
        unpinnedCard_.reset();
    } else {
        std::erase_if(pinnedCards_, [card](const auto& p) { return p.get() == card; });
        std::erase_if(closingCards_, [card](const auto& p) { return p.get() == card; });
    }
    SyncUnpinnedCardWatch();

    if (!overlayActive_ && !unpinnedCard_ && pinnedCards_.empty() && closingCards_.empty()) {
        ScheduleDeviceReleaseTimer();
    }
}

void SurfaceManager::ScheduleDeviceReleaseTimer() {
    if (messageHwnd_) {
        ::SetTimer(messageHwnd_, kReleaseDevicesTimerId, 3000, &SurfaceManager::ReleaseTimerProc);
    }
}

void SurfaceManager::CancelDeviceReleaseTimer() {
    if (messageHwnd_) {
        ::KillTimer(messageHwnd_, kReleaseDevicesTimerId);
    }
}

void CALLBACK SurfaceManager::ReleaseTimerProc(HWND hwnd, UINT, UINT_PTR, DWORD) {
    ::KillTimer(hwnd, kReleaseDevicesTimerId);
    if (auto it = SurfaceTimerRegistry().find(hwnd); it != SurfaceTimerRegistry().end()) {
        auto* mgr = it->second;
        if (!mgr->overlayActive_ && !mgr->unpinnedCard_ &&
            mgr->pinnedCards_.empty() && mgr->closingCards_.empty()) {
            st::domain::log_debug("graphics", "devices_released_idle",
                                  "Released shared D3D11/D2D/DComp devices after idle timeout");
            mgr->ReleaseDevices();
        }
    }
}

}  // namespace st::platform::windows::ui
