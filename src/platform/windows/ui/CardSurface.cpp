#include "CardSurface.hpp"
#include "DesignTokens.generated.h"
#include "../PathUtils.hpp"
#include "domain/card_layout.hpp"
#include "domain/selection.hpp"
#include "domain/sentence_align.hpp"

#include <UIAutomation.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <windowsx.h>

#include <algorithm>

#pragma comment(lib, "uiautomationcore.lib")

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

namespace st::platform::windows::ui {

namespace {

constexpr const wchar_t* kCardWindowClass = L"ScreenTranslate_CardSurface_v1";
constexpr UINT_PTR kAutoDismissTimerId = 8101;
constexpr UINT_PTR kStreamBatchTimerId = 8102;
constexpr UINT_PTR kHoverLeaveTimerId = 8103;
constexpr UINT_PTR kCloseAnimTimerId = 8104;
constexpr UINT_PTR kEnterAnimDoneTimerId = 8105;
constexpr UINT_PTR kCopyFeedbackTimerId = 8106;
constexpr wchar_t kSentenceCompareGlyph = L'\uE8FD';

D2D1_COLOR_F ToD2D(const screentranslate::tokens::ColorRgba& c) {
    return D2D1::ColorF(c.r, c.g, c.b, c.a);
}

const screentranslate::tokens::ColorPalette& GetPalette(bool dark) {
    return dark ? screentranslate::tokens::DarkColors : screentranslate::tokens::LightColors;
}

bool IsHighContrast() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return ::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
           (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

bool IsSystemReducedMotion() {
    BOOL clientAnim = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &clientAnim, 0)) {
        return clientAnim == FALSE;
    }
    return false;
}

// Consumes all complete leading UTF-8 codepoints from `buf`, leaving any trailing
// incomplete multi-byte sequence buffered for the next streaming chunk.
std::string ConsumeCompleteUtf8Prefix(std::string& buf) {
    if (buf.empty()) {
        return {};
    }
    std::size_t validEnd = buf.size();
    // Walk back at most 3 continuation bytes to check if the last codepoint is incomplete.
    std::size_t back = 0;
    while (back < 3 && back < buf.size()) {
        const auto ch = static_cast<unsigned char>(buf[buf.size() - 1 - back]);
        if ((ch & 0xC0u) == 0x80u) {
            ++back;
            continue;
        }
        std::size_t expectedLen = 1;
        if ((ch & 0xE0u) == 0xC0u) expectedLen = 2;
        else if ((ch & 0xF0u) == 0xE0u) expectedLen = 3;
        else if ((ch & 0xF8u) == 0xF0u) expectedLen = 4;
        const std::size_t available = back + 1;
        if (expectedLen > available) {
            validEnd = buf.size() - available;
        }
        break;
    }
    if (validEnd == 0) {
        return {};
    }
    std::string out = buf.substr(0, validEnd);
    buf.erase(0, validEnd);
    return out;
}

}  // namespace

struct CardSurface::CardUiaProvider final : public IRawElementProviderSimple,
                                            public IRawElementProviderFragment,
                                            public IRawElementProviderFragmentRoot {
public:
    struct ButtonChild final : public IRawElementProviderSimple,
                               public IRawElementProviderFragment,
                               public IInvokeProvider,
                               public IToggleProvider {
    public:
        ButtonChild(CardUiaProvider* parent, int btnIdx, std::wstring name, bool isToggle)
            : parent_(parent), btnIdx_(btnIdx), name_(std::move(name)), isToggle_(isToggle) {
            parent_->AddRef();
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) {
                *ppv = static_cast<IRawElementProviderSimple*>(this);
            } else if (riid == __uuidof(IRawElementProviderFragment)) {
                *ppv = static_cast<IRawElementProviderFragment*>(this);
            } else if (!isToggle_ && riid == __uuidof(IInvokeProvider)) {
                *ppv = static_cast<IInvokeProvider*>(this);
            } else if (isToggle_ && riid == __uuidof(IToggleProvider)) {
                *ppv = static_cast<IToggleProvider*>(this);
            } else {
                *ppv = nullptr;
                return E_NOINTERFACE;
            }
            AddRef();
            return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }
        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG c = --refCount_;
            if (c == 0) {
                if (parent_) parent_->Release();
                delete this;
            }
            return c;
        }

        HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
            if (!pRetVal) return E_POINTER;
            *pRetVal = ProviderOptions_ServerSideProvider;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID patternId, IUnknown** pRetVal) override {
            if (!pRetVal) return E_POINTER;
            *pRetVal = nullptr;
            if (!isToggle_ && patternId == UIA_InvokePatternId) {
                *pRetVal = static_cast<IInvokeProvider*>(this);
                AddRef();
            } else if (isToggle_ && patternId == UIA_TogglePatternId) {
                *pRetVal = static_cast<IToggleProvider*>(this);
                AddRef();
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal) override {
            if (!pRetVal) return E_POINTER;
            ::VariantInit(pRetVal);
            if (propertyId == UIA_ControlTypePropertyId) {
                pRetVal->vt = VT_I4;
                pRetVal->lVal = UIA_ButtonControlTypeId;
            } else if (propertyId == UIA_NamePropertyId) {
                pRetVal->vt = VT_BSTR;
                pRetVal->bstrVal = ::SysAllocString(name_.c_str());
            } else if (propertyId == UIA_IsKeyboardFocusablePropertyId) {
                pRetVal->vt = VT_BOOL;
                pRetVal->boolVal = VARIANT_TRUE;
            } else if (propertyId == UIA_IsEnabledPropertyId) {
                pRetVal->vt = VT_BOOL;
                const bool enabled = !(btnIdx_ == 2 && parent_->owner_ && parent_->owner_->request_.fullSourceUtf8.empty());
                pRetVal->boolVal = enabled ? VARIANT_TRUE : VARIANT_FALSE;
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(
            IRawElementProviderSimple** pRetVal) override {
            if (pRetVal) *pRetVal = nullptr;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,
                                           IRawElementProviderFragment** pRetVal) override {
            if (!pRetVal) return E_POINTER;
            *pRetVal = nullptr;
            if (!parent_ || !parent_->owner_) return S_OK;
            if (direction == NavigateDirection_Parent) {
                *pRetVal = static_cast<IRawElementProviderFragment*>(parent_);
                parent_->AddRef();
                return S_OK;
            }
            const auto ids = parent_->GetVisibleButtonIds();
            int pos = -1;
            for (int i = 0; i < static_cast<int>(ids.size()); ++i) {
                if (ids[i] == btnIdx_) {
                    pos = i;
                    break;
                }
            }
            if (pos < 0) return S_OK;
            if (direction == NavigateDirection_NextSibling && pos + 1 < static_cast<int>(ids.size())) {
                *pRetVal = parent_->CreateButtonChild(ids[pos + 1]);
            } else if (direction == NavigateDirection_PreviousSibling && pos > 0) {
                *pRetVal = parent_->CreateButtonChild(ids[pos - 1]);
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
            if (!pRetVal) return E_POINTER;
            *pRetVal = ::SafeArrayCreateVector(VT_I4, 0, 3);
            if (*pRetVal) {
                LONG idx = 0;
                int id0 = UiaAppendRuntimeId;
                int id1 = static_cast<int>(reinterpret_cast<uintptr_t>(parent_->hwnd_));
                int id2 = 100 + btnIdx_;
                ::SafeArrayPutElement(*pRetVal, &idx, &id0);
                idx = 1;
                ::SafeArrayPutElement(*pRetVal, &idx, &id1);
                idx = 2;
                ::SafeArrayPutElement(*pRetVal, &idx, &id2);
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override {
            if (!pRetVal) return E_POINTER;
            *pRetVal = UiaRect{};
            if (!parent_ || !parent_->owner_ || !parent_->hwnd_) return S_OK;
            const RECT dip = parent_->owner_->GetButtonRectDip(btnIdx_);
            if (::IsRectEmpty(&dip)) return S_OK;
            POINT tl{parent_->owner_->DipToPx(dip.left), parent_->owner_->DipToPx(dip.top)};
            POINT br{parent_->owner_->DipToPx(dip.right), parent_->owner_->DipToPx(dip.bottom)};
            ::ClientToScreen(parent_->hwnd_, &tl);
            ::ClientToScreen(parent_->hwnd_, &br);
            pRetVal->left = static_cast<double>(tl.x);
            pRetVal->top = static_cast<double>(tl.y);
            pRetVal->width = static_cast<double>(br.x - tl.x);
            pRetVal->height = static_cast<double>(br.y - tl.y);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override {
            if (pRetVal) *pRetVal = nullptr;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE SetFocus() override {
            if (parent_ && parent_->owner_) {
                parent_->owner_->focusedBtnIndex_ = btnIdx_;
                parent_->owner_->keyboardFocusVisible_ = true;
                parent_->owner_->Render();
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) override {
            if (!pRetVal) return E_POINTER;
            if (!parent_) {
                *pRetVal = nullptr;
                return S_OK;
            }
            *pRetVal = static_cast<IRawElementProviderFragmentRoot*>(parent_);
            parent_->AddRef();
            return S_OK;
        }

        // IInvokeProvider
        HRESULT STDMETHODCALLTYPE Invoke() override {
            if (parent_ && parent_->owner_) {
                parent_->owner_->focusedBtnIndex_ = btnIdx_;
                parent_->owner_->ActivateFocusedButton();
            }
            return S_OK;
        }

        // IToggleProvider
        HRESULT STDMETHODCALLTYPE Toggle() override {
            if (parent_ && parent_->owner_) {
                parent_->owner_->focusedBtnIndex_ = btnIdx_;
                parent_->owner_->ActivateFocusedButton();
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* pRetVal) override {
            if (!pRetVal) return E_POINTER;
            *pRetVal = ToggleState_Off;
            if (!parent_ || !parent_->owner_) return S_OK;
            if (btnIdx_ == 1 && parent_->owner_->pinned_) *pRetVal = ToggleState_On;
            else if (btnIdx_ == 4 && parent_->owner_->compareMode_) *pRetVal = ToggleState_On;
            else if (btnIdx_ == 5 && parent_->owner_->interleavedCompare_) *pRetVal = ToggleState_On;
            return S_OK;
        }

    private:
        ~ButtonChild() = default;
        std::atomic<ULONG> refCount_{1};
        CardUiaProvider* parent_{nullptr};
        int btnIdx_{0};
        std::wstring name_;
        bool isToggle_{false};
    };

    explicit CardUiaProvider(CardSurface* owner, HWND hwnd, std::wstring name, std::wstring value)
        : owner_(owner), hwnd_(hwnd), name_(std::move(name)), value_(std::move(value)) {}

    void UpdateText(std::wstring text) { value_ = std::move(text); }
    void Detach() {
        owner_ = nullptr;
        hwnd_ = nullptr;
    }

    std::vector<int> GetVisibleButtonIds() const {
        std::vector<int> ids;
        if (!owner_) return ids;
        if (!::IsRectEmpty(&owner_->compareBtnDip_)) ids.push_back(4);
        if (owner_->compareMode_ && !::IsRectEmpty(&owner_->sentenceBtnDip_)) ids.push_back(5);
        if (!::IsRectEmpty(&owner_->pinBtnDip_)) ids.push_back(1);
        if (!::IsRectEmpty(&owner_->mainBtnDip_)) ids.push_back(2);
        if (!::IsRectEmpty(&owner_->copyBtnDip_)) ids.push_back(0);
        if (!::IsRectEmpty(&owner_->closeBtnDip_)) ids.push_back(3);
        return ids;
    }

    ButtonChild* CreateButtonChild(int btnIdx) {
        std::wstring label;
        bool isToggle = false;
        switch (btnIdx) {
            case 0: label = L"复制译文"; break;
            case 1: label = L"固定卡片"; isToggle = true; break;
            case 2: label = (owner_ && owner_->request_.isScreenshotCard) ? L"编辑原文" : L"在主窗打开"; break;
            case 3: label = L"关闭卡片"; break;
            case 4: label = L"对照模式"; isToggle = true; break;
            case 5: label = L"逐句对照"; isToggle = true; break;
            default: label = L"按钮"; break;
        }
        return new ButtonChild(this, btnIdx, std::move(label), isToggle);
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) {
            *ppv = static_cast<IRawElementProviderSimple*>(this);
        } else if (riid == __uuidof(IRawElementProviderFragment)) {
            *ppv = static_cast<IRawElementProviderFragment*>(this);
        } else if (riid == __uuidof(IRawElementProviderFragmentRoot)) {
            *ppv = static_cast<IRawElementProviderFragmentRoot*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG c = --refCount_;
        if (c == 0) delete this;
        return c;
    }

    // IRawElementProviderSimple
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
        if (!pRetVal) return E_POINTER;
        *pRetVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** pRetVal) override {
        if (pRetVal) *pRetVal = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal) override {
        if (!pRetVal) return E_POINTER;
        ::VariantInit(pRetVal);
        if (propertyId == UIA_ControlTypePropertyId) {
            pRetVal->vt = VT_I4;
            pRetVal->lVal = UIA_PaneControlTypeId;
        } else if (propertyId == UIA_NamePropertyId) {
            pRetVal->vt = VT_BSTR;
            pRetVal->bstrVal = ::SysAllocString(value_.empty() ? name_.c_str() : value_.c_str());
        } else if (propertyId == UIA_IsKeyboardFocusablePropertyId) {
            pRetVal->vt = VT_BOOL;
            pRetVal->boolVal = VARIANT_TRUE;
        } else if (propertyId == UIA_LiveSettingPropertyId) {
            pRetVal->vt = VT_I4;
            pRetVal->lVal = Polite;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(
        IRawElementProviderSimple** pRetVal) override {
        if (!pRetVal) return E_POINTER;
        if (!hwnd_) {
            *pRetVal = nullptr;
            return S_OK;
        }
        return ::UiaHostProviderFromHwnd(hwnd_, pRetVal);
    }

    // IRawElementProviderFragment
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,
                                       IRawElementProviderFragment** pRetVal) override {
        if (!pRetVal) return E_POINTER;
        *pRetVal = nullptr;
        const auto ids = GetVisibleButtonIds();
        if (ids.empty()) return S_OK;
        if (direction == NavigateDirection_FirstChild) {
            *pRetVal = CreateButtonChild(ids.front());
        } else if (direction == NavigateDirection_LastChild) {
            *pRetVal = CreateButtonChild(ids.back());
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override {
        if (pRetVal) *pRetVal = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override {
        if (!pRetVal) return E_POINTER;
        RECT rc{};
        if (hwnd_ && ::GetWindowRect(hwnd_, &rc)) {
            pRetVal->left = static_cast<double>(rc.left);
            pRetVal->top = static_cast<double>(rc.top);
            pRetVal->width = static_cast<double>(rc.right - rc.left);
            pRetVal->height = static_cast<double>(rc.bottom - rc.top);
        } else {
            *pRetVal = UiaRect{};
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override {
        if (pRetVal) *pRetVal = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFocus() override {
        if (hwnd_) ::SetFocus(hwnd_);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) override {
        if (!pRetVal) return E_POINTER;
        *pRetVal = static_cast<IRawElementProviderFragmentRoot*>(this);
        AddRef();
        return S_OK;
    }

    // IRawElementProviderFragmentRoot
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y,
                                                       IRawElementProviderFragment** pRetVal) override {
        if (!pRetVal) return E_POINTER;
        *pRetVal = nullptr;
        if (!owner_ || !hwnd_) return S_OK;
        POINT pt{static_cast<LONG>(x), static_cast<LONG>(y)};
        ::ScreenToClient(hwnd_, &pt);
        const POINT ptDip{::MulDiv(pt.x, 96, static_cast<int>(owner_->dpi_)),
                          ::MulDiv(pt.y, 96, static_cast<int>(owner_->dpi_))};
        for (int id : GetVisibleButtonIds()) {
            const RECT r = owner_->GetButtonRectDip(id);
            if (!::IsRectEmpty(&r) && ::PtInRect(&r, ptDip)) {
                *pRetVal = CreateButtonChild(id);
                return S_OK;
            }
        }
        *pRetVal = static_cast<IRawElementProviderFragment*>(this);
        AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** pRetVal) override {
        if (!pRetVal) return E_POINTER;
        *pRetVal = nullptr;
        if (owner_ && owner_->keyboardFocusVisible_ && owner_->focusedBtnIndex_ >= 0) {
            *pRetVal = CreateButtonChild(owner_->focusedBtnIndex_);
            return S_OK;
        }
        *pRetVal = static_cast<IRawElementProviderFragment*>(this);
        AddRef();
        return S_OK;
    }

private:
    ~CardUiaProvider() = default;
    std::atomic<ULONG> refCount_{1};
    CardSurface* owner_{nullptr};
    HWND hwnd_{nullptr};
    std::wstring name_;
    std::wstring value_;
};

CardSurface::CardSurface(SurfaceManager& manager, HINSTANCE hInstance, const CardRequest& request,
                         Callbacks callbacks)
    : manager_(manager),
      hInstance_(hInstance ? hInstance : ::GetModuleHandleW(nullptr)),
      request_(request),
      callbacks_(std::move(callbacks)) {
    sourceText_ = Utf8ToWide(request_.fullSourceUtf8);
    if (sourceText_.empty()) {
        sourceText_ = request_.sourcePreview;
    }
    cachedSourceSentences_ = st::domain::split_sentences_wide(sourceText_);
}

CardSurface::~CardSurface() {
    DestroyImmediate();
}

int CardSurface::DipToPx(int dip) const noexcept {
    return ::MulDiv(dip, static_cast<int>(dpi_), 96);
}

float CardSurface::DipToPxF(float dip) const noexcept {
    return dip * static_cast<float>(dpi_) / 96.0f;
}

bool CardSurface::CreateAndShow() {
    if (hwnd_) {
        return true;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &CardSurface::WindowProc;
    wc.hInstance = hInstance_;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kCardWindowClass;
    ::RegisterClassExW(&wc);

    HMONITOR mon = ::MonitorFromRect(&request_.anchorRectPx, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    ::GetMonitorInfoW(mon, &mi);

    if (HDC dc = ::GetDC(nullptr)) {
        dpi_ = static_cast<UINT>(::GetDeviceCaps(dc, LOGPIXELSX));
        ::ReleaseDC(nullptr, dc);
    }
    if (dpi_ == 0) dpi_ = 96;

    const DWORD exStyle =
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE |
        (manager_.isGdiFallback() ? 0 : WS_EX_NOREDIRECTIONBITMAP);

    hwnd_ = ::CreateWindowExW(
        exStyle, kCardWindowClass, L"ScreenTranslateCard", WS_POPUP,
        mi.rcWork.left, mi.rcWork.top, DipToPx(300), DipToPx(110),
        nullptr, nullptr, hInstance_, this);

    if (!hwnd_) {
        return false;
    }

    dpi_ = ::GetDpiForWindow(hwnd_);

    // System rounded corners (§9.4); avoid DwmExtendFrameIntoClientArea on WS_EX_NOREDIRECTIONBITMAP
    // to prevent DWM composition flicker on hover/resize.
    const DWORD cornerPref = DWMWCP_ROUND;
    ::DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));

    if (!manager_.isGdiFallback() && manager_.dcompDevice()) {
        if (SUCCEEDED(manager_.dcompDevice()->CreateTargetForHwnd(hwnd_, TRUE, &dcompTarget_)) &&
            SUCCEEDED(manager_.dcompDevice()->CreateVisual(&rootVisual_))) {
            dcompTarget_->SetRoot(rootVisual_.get());
        }
    }

    MeasureAndResize(true);
    ::ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    return true;
}

void CardSurface::DestroyImmediate() {
    if (!hwnd_) {
        return;
    }
    ::KillTimer(hwnd_, kAutoDismissTimerId);
    ::KillTimer(hwnd_, kStreamBatchTimerId);
    ::KillTimer(hwnd_, kHoverLeaveTimerId);
    hoverLeaveTimerActive_ = false;
    ::KillTimer(hwnd_, kCloseAnimTimerId);
    ::KillTimer(hwnd_, kEnterAnimDoneTimerId);
    ::KillTimer(hwnd_, kCopyFeedbackTimerId);

    surface_.reset();
    surfaceWidthPx_ = 0;
    surfaceHeightPx_ = 0;
    rootVisual_.reset();
    dcompTarget_.reset();

    if (uiaProvider_) {
        uiaProvider_->Detach();
        uiaProvider_->Release();
        uiaProvider_ = nullptr;
    }

    HWND h = hwnd_;
    hwnd_ = nullptr;
    ::DestroyWindow(h);
}

void CardSurface::BeginFadeOutAndClose(UINT durationMs) {
    if (closing_ || !hwnd_) {
        return;
    }
    closing_ = true;
    PauseAutoDismissTimer();
    ::KillTimer(hwnd_, kStreamBatchTimerId);
    ::KillTimer(hwnd_, kHoverLeaveTimerId);
    hoverLeaveTimerActive_ = false;
    ::KillTimer(hwnd_, kEnterAnimDoneTimerId);
    ::KillTimer(hwnd_, kCopyFeedbackTimerId);

    if (!completed_ && callbacks_.onCancel && !request_.requestId.empty()) {
        callbacks_.onCancel(request_.requestId);
    }

    if (!request_.reduceMotion && dcompTarget_ && rootVisual_ && manager_.dcompDevice()) {
        CommitDCompOpacityAnimation(1.0f, 0.0f, durationMs, false);
        ::SetTimer(hwnd_, kCloseAnimTimerId, durationMs + 16, nullptr);
        return;
    }

    auto cb = callbacks_.onClosed;
    DestroyImmediate();
    if (cb) {
        cb(this);
    }
}

void CardSurface::UpdateSource(const std::wstring& sourcePreview, const std::string& fullSourceUtf8,
                               bool hasLowConfidenceOcr) {
    if (closing_ || !hwnd_) {
        return;
    }
    request_.sourcePreview = sourcePreview;
    request_.fullSourceUtf8 = fullSourceUtf8;
    request_.hasLowConfidenceOcr = hasLowConfidenceOcr;
    sourceText_ = Utf8ToWide(fullSourceUtf8);
    if (sourceText_.empty()) {
        sourceText_ = sourcePreview;
    }
    cachedSourceSentences_ = st::domain::split_sentences_wide(sourceText_);
    interleavedBlocks_.clear();
    stageLabel_ = L"正在翻译…";
    MeasureAndResize(false);
}

void CardSurface::RecreateDCompResources() {
    if (closing_ || !hwnd_) {
        return;
    }
    surface_.reset();
    surfaceWidthPx_ = 0;
    surfaceHeightPx_ = 0;
    rootVisual_.reset();
    dcompTarget_.reset();
    if (!manager_.isGdiFallback() && manager_.dcompDevice()) {
        if (SUCCEEDED(manager_.dcompDevice()->CreateTargetForHwnd(hwnd_, TRUE, &dcompTarget_)) &&
            SUCCEEDED(manager_.dcompDevice()->CreateVisual(&rootVisual_))) {
            dcompTarget_->SetRoot(rootVisual_.get());
        }
    }
    MeasureAndResize(false);
}

void CardSurface::SetStageLabel(const std::wstring& stageLabel) {
    if (closing_ || !hwnd_) {
        return;
    }
    stageLabel_ = stageLabel;
    if (waitingSkeleton_) {
        Render();
    }
}

void CardSurface::AppendDeltaUtf8(const std::string& deltaUtf8) {
    if (closing_ || !hwnd_ || deltaUtf8.empty()) {
        return;
    }
    waitingSkeleton_ = false;
    translatedUtf8_.append(deltaUtf8);
    pendingUtf8Bytes_.append(deltaUtf8);
    const std::string readyUtf8 = ConsumeCompleteUtf8Prefix(pendingUtf8Bytes_);
    if (!readyUtf8.empty()) {
        translatedText_.append(Utf8ToWide(readyUtf8));
    }

    if (!hasPendingResize_) {
        hasPendingResize_ = true;
        // Batch streaming layout & resize <= 30 Hz (33ms) (§9.4)
        ::SetTimer(hwnd_, kStreamBatchTimerId, 33, nullptr);
    }
}

void CardSurface::SetCompletedUtf8(const std::string& fullTextUtf8, bool truncated,
                                   bool interrupted) {
    if (closing_ || !hwnd_) {
        return;
    }
    waitingSkeleton_ = false;
    completed_ = true;
    truncated_ = truncated;
    interrupted_ = interrupted;
    pendingUtf8Bytes_.clear();
    translatedUtf8_ = fullTextUtf8;
    translatedText_ = Utf8ToWide(fullTextUtf8);
    ::KillTimer(hwnd_, kStreamBatchTimerId);
    hasPendingResize_ = false;
    MeasureAndResize(false);
    RaiseUiaCompletionNotification();
    StartAutoDismissTimer();
}

void CardSurface::SetErrorText(const std::wstring& errorText) {
    if (closing_ || !hwnd_) {
        return;
    }
    waitingSkeleton_ = false;
    completed_ = true;
    failed_ = true;
    translatedText_ = errorText;
    ::KillTimer(hwnd_, kStreamBatchTimerId);
    hasPendingResize_ = false;
    MeasureAndResize(false);
    StartAutoDismissTimer();
}

void CardSurface::MeasureAndResize(bool animateEnter) {
    if (!hwnd_) {
        return;
    }

    int targetWidthDip = compareMode_ ? kCompareMinWidthDip : 350;
    int bodyHeightDip = waitingSkeleton_ ? 76 : 44;
    sourceContentHeightDip_ = 0;

    HMONITOR mon = ::MonitorFromRect(&request_.anchorRectPx, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    ::GetMonitorInfoW(mon, &mi);
    const RECT work = mi.rcWork;
    const int maxMonitorWidthDip = std::max(
        kMinWidthDip, ::MulDiv(work.right - work.left - 24, 96, static_cast<int>(dpi_)));

    auto* dw = manager_.dwriteFactory();
    std::vector<InterleavedBlock> prevBlocks;
    if (!completed_ && compareMode_ && interleavedCompare_) {
        prevBlocks = std::move(interleavedBlocks_);
    } else {
        interleavedBlocks_.clear();
    }
    if (dw) {
        const std::wstring& bodyStr = waitingSkeleton_ ? stageLabel_ : translatedText_;
        wil::com_ptr<IDWriteTextFormat> fmt;
        if (SUCCEEDED(dw->CreateTextFormat(
                screentranslate::tokens::fonts::kPrimarySans, nullptr,
                DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                14.5f, L"zh-CN", &fmt))) {
            if (auto* ff = manager_.fontFallback()) {
                wil::com_ptr<IDWriteTextFormat1> fmt1;
                if (SUCCEEDED(fmt->QueryInterface(IID_PPV_ARGS(&fmt1))) && fmt1) {
                    fmt1->SetFontFallback(ff);
                }
            }
            wil::com_ptr<IDWriteTextFormat3> fmt3;
            if (SUCCEEDED(fmt->QueryInterface(IID_PPV_ARGS(&fmt3))) && fmt3) {
                DWRITE_LINE_SPACING spacing{};
                spacing.method = DWRITE_LINE_SPACING_METHOD_PROPORTIONAL;
                spacing.height = 1.42f;
                spacing.baseline = 1.12f;
                fmt3->SetLineSpacing(&spacing);
            }

            if (compareMode_ && interleavedCompare_) {
                sourceLayout_.reset();
                bodyLayout_.reset();
                sourceScrollOffsetDip_ = 0;
                sourceLeftDip_ = 0.0f;
                sourceRightDip_ = 0.0f;

                wil::com_ptr<IDWriteTextFormat> srcFmt;
                if (SUCCEEDED(dw->CreateTextFormat(
                        screentranslate::tokens::fonts::kPrimarySans, nullptr,
                        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"zh-CN", &srcFmt))) {
                    if (auto* ff = manager_.fontFallback()) {
                        wil::com_ptr<IDWriteTextFormat1> sf1;
                        if (SUCCEEDED(srcFmt->QueryInterface(IID_PPV_ARGS(&sf1))) && sf1) {
                            sf1->SetFontFallback(ff);
                        }
                    }
                    wil::com_ptr<IDWriteTextFormat3> sf3;
                    if (SUCCEEDED(srcFmt->QueryInterface(IID_PPV_ARGS(&sf3))) && sf3) {
                        DWRITE_LINE_SPACING spacing{};
                        spacing.method = DWRITE_LINE_SPACING_METHOD_PROPORTIONAL;
                        spacing.height = 1.38f;
                        spacing.baseline = 1.08f;
                        sf3->SetLineSpacing(&spacing);
                    }
                }

                std::vector<st::domain::AlignedSegment> aligned;
                if (!completed_ && !waitingSkeleton_ && !cachedSourceSentences_.empty()) {
                    // C04: during streaming, avoid expensive full DP alignment; pair cached source
                    // sentences with streamed translated sentences directly.
                    const auto dstSents = st::domain::split_sentences_wide(translatedText_);
                    const std::size_t pairCount =
                        std::max(cachedSourceSentences_.size(), dstSents.size());
                    aligned.reserve(pairCount);
                    for (std::size_t i = 0; i < pairCount; ++i) {
                        st::domain::AlignedSegment seg;
                        if (i < cachedSourceSentences_.size()) {
                            seg.source = cachedSourceSentences_[i];
                        }
                        if (i < dstSents.size()) {
                            seg.translated = dstSents[i];
                        }
                        aligned.push_back(std::move(seg));
                    }
                } else {
                    aligned = st::domain::align_sentence_pairs(
                        sourceText_,
                        waitingSkeleton_ ? std::wstring_view{} : std::wstring_view(translatedText_),
                        !completed_);
                }
                if (aligned.empty() && !waitingSkeleton_ &&
                    (!sourceText_.empty() || !translatedText_.empty())) {
                    aligned.push_back(st::domain::AlignedSegment{sourceText_, translatedText_});
                }

                const float maxProbeTextW =
                    static_cast<float>(kInterleavedMaxWidthDip - 2 * kPadXDip) - 30.0f;
                float widestLine = 260.0f;
                for (const auto& seg : aligned) {
                    if (!seg.source.empty() && srcFmt) {
                        wil::com_ptr<IDWriteTextLayout> probe;
                        if (SUCCEEDED(dw->CreateTextLayout(
                                seg.source.c_str(), static_cast<UINT32>(seg.source.size()),
                                srcFmt.get(), maxProbeTextW, 100000.0f, &probe))) {
                            DWRITE_TEXT_METRICS pm{};
                            if (SUCCEEDED(probe->GetMetrics(&pm))) {
                                widestLine = std::max(
                                    widestLine,
                                    static_cast<float>(std::ceil(pm.widthIncludingTrailingWhitespace)) +
                                        8.0f);
                            }
                        }
                    }
                    if (!seg.translated.empty()) {
                        wil::com_ptr<IDWriteTextLayout> probe;
                        if (SUCCEEDED(dw->CreateTextLayout(
                                seg.translated.c_str(), static_cast<UINT32>(seg.translated.size()),
                                fmt.get(), maxProbeTextW, 100000.0f, &probe))) {
                            DWRITE_TEXT_METRICS pm{};
                            if (SUCCEEDED(probe->GetMetrics(&pm))) {
                                widestLine = std::max(
                                    widestLine,
                                    static_cast<float>(std::ceil(pm.widthIncludingTrailingWhitespace)) +
                                        8.0f);
                            }
                        }
                    }
                }

                const int desiredW = static_cast<int>(std::ceil(widestLine + 30.0f)) + 2 * kPadXDip;
                const int maxIntW = std::min(kInterleavedMaxWidthDip, maxMonitorWidthDip);
                const int minIntW = std::min(kInterleavedMinWidthDip, maxIntW);
                targetWidthDip = std::clamp(desiredW, minIntW, maxIntW);

                bodyLeftDip_ = static_cast<float>(kPadXDip);
                bodyRightDip_ = static_cast<float>(targetWidthDip - kPadXDip);

                if (!waitingSkeleton_) {
                    const float textW = std::max(120.0f, (bodyRightDip_ - bodyLeftDip_) - 30.0f);
                    constexpr float kBlockPadY = 9.0f;
                    constexpr float kInnerGap = 6.0f;
                    constexpr float kBlockGap = 8.0f;
                    float cursorY = 0.0f;

                    for (std::size_t bi = 0; bi < aligned.size(); ++bi) {
                        const auto& seg = aligned[bi];
                        const bool canReuse =
                            !completed_ && bi < prevBlocks.size() &&
                            std::abs(prevBlocks[bi].cachedTextWidthDip - textW) < 0.5f &&
                            prevBlocks[bi].source == seg.source &&
                            prevBlocks[bi].translated == seg.translated;
                        if (canReuse) {
                            InterleavedBlock blk = std::move(prevBlocks[bi]);
                            blk.topDip = cursorY;
                            cursorY += blk.totalHeightDip + kBlockGap;
                            interleavedBlocks_.push_back(std::move(blk));
                            continue;
                        }

                        InterleavedBlock blk;
                        blk.source = seg.source;
                        blk.translated = seg.translated;
                        blk.topDip = cursorY;
                        blk.cachedTextWidthDip = textW;

                        float y = kBlockPadY;
                        const bool hasSrc = !blk.source.empty() && srcFmt;
                        const bool hasDst = !blk.translated.empty();

                        if (hasSrc && SUCCEEDED(dw->CreateTextLayout(
                                          blk.source.c_str(), static_cast<UINT32>(blk.source.size()),
                                          srcFmt.get(), textW, 100000.0f, &blk.sourceLayout))) {
                            DWRITE_TEXT_METRICS sm{};
                            if (SUCCEEDED(blk.sourceLayout->GetMetrics(&sm))) {
                                blk.sourceYDip = y;
                                blk.sourceHeightDip = std::max(16.0f, std::ceil(sm.height));
                                y += blk.sourceHeightDip;
                            }
                        }

                        if (hasSrc) {
                            y += kInnerGap;
                        }

                        if (hasDst && SUCCEEDED(dw->CreateTextLayout(
                                          blk.translated.c_str(),
                                          static_cast<UINT32>(blk.translated.size()), fmt.get(),
                                          textW, 100000.0f, &blk.translatedLayout))) {
                            DWRITE_TEXT_METRICS tm{};
                            if (SUCCEEDED(blk.translatedLayout->GetMetrics(&tm))) {
                                blk.transYDip = y;
                                blk.transHeightDip = std::max(18.0f, std::ceil(tm.height));
                                y += blk.transHeightDip;
                            }
                        } else if (!completed_) {
                            blk.transYDip = y;
                            blk.transHeightDip = 18.0f;
                            y += blk.transHeightDip;
                        }

                        y += kBlockPadY;
                        blk.totalHeightDip = std::max(36.0f, y);
                        cursorY += blk.totalHeightDip + kBlockGap;
                        interleavedBlocks_.push_back(std::move(blk));
                    }

                    if (!interleavedBlocks_.empty()) {
                        bodyHeightDip = std::max(44, static_cast<int>(std::ceil(cursorY - kBlockGap)));
                    }
                }
            } else if (compareMode_) {
                const float colGap = 20.0f;
                const float insetPad = 10.0f;
                const float maxColProbeWidth =
                    static_cast<float>(kCompareMaxWidthDip - 2 * kPadXDip) * 0.5f - colGap * 0.5f -
                    insetPad * 2.0f;
                float widestCol = 200.0f;
                const std::wstring* cols[2] = {&sourceText_, &bodyStr};
                for (const std::wstring* sPtr : cols) {
                    if (sPtr->empty()) continue;
                    wil::com_ptr<IDWriteTextLayout> probe;
                    if (SUCCEEDED(dw->CreateTextLayout(sPtr->c_str(),
                                                       static_cast<UINT32>(sPtr->size()),
                                                       fmt.get(), maxColProbeWidth, 100000.0f,
                                                       &probe))) {
                        DWRITE_TEXT_METRICS metrics{};
                        if (SUCCEEDED(probe->GetMetrics(&metrics))) {
                            widestCol = std::max(
                                widestCol,
                                static_cast<float>(std::ceil(metrics.widthIncludingTrailingWhitespace)) +
                                    10.0f);
                        }
                    }
                }
                const int desiredW = static_cast<int>(std::ceil((widestCol + insetPad * 2.0f) * 2.0f +
                                                                colGap)) +
                                     2 * kPadXDip;
                const int maxCmpW = std::min(kCompareMaxWidthDip, maxMonitorWidthDip);
                const int minCmpW = std::min(kCompareMinWidthDip, maxCmpW);
                targetWidthDip = std::clamp(desiredW, minCmpW, maxCmpW);

                const float totalInner = static_cast<float>(targetWidthDip - 2 * kPadXDip) - colGap;
                const float halfW = std::max(140.0f, totalInner * 0.5f);
                sourceLeftDip_ = static_cast<float>(kPadXDip) + insetPad;
                sourceRightDip_ = static_cast<float>(kPadXDip) + halfW - insetPad;
                bodyLeftDip_ = static_cast<float>(kPadXDip) + halfW + colGap;
                bodyRightDip_ = static_cast<float>(targetWidthDip - kPadXDip);

                const float srcColW = std::max(100.0f, sourceRightDip_ - sourceLeftDip_);
                const float dstColW = std::max(100.0f, bodyRightDip_ - bodyLeftDip_);

                sourceLayout_.reset();
                if (SUCCEEDED(dw->CreateTextLayout(
                        sourceText_.c_str(), static_cast<UINT32>(sourceText_.size()), fmt.get(),
                        srcColW, 100000.0f, &sourceLayout_))) {
                    DWRITE_TEXT_METRICS metrics{};
                    if (SUCCEEDED(sourceLayout_->GetMetrics(&metrics))) {
                        sourceContentHeightDip_ =
                            std::max(32, static_cast<int>(std::ceil(metrics.height)));
                    }
                }

                bodyLayout_.reset();
                if (SUCCEEDED(dw->CreateTextLayout(
                        bodyStr.c_str(), static_cast<UINT32>(bodyStr.size()), fmt.get(), dstColW,
                        100000.0f, &bodyLayout_))) {
                    DWRITE_TEXT_METRICS metrics{};
                    if (SUCCEEDED(bodyLayout_->GetMetrics(&metrics))) {
                        bodyHeightDip = std::max(32, static_cast<int>(std::ceil(metrics.height)));
                    }
                }
            } else {
                sourceLayout_.reset();
                sourceScrollOffsetDip_ = 0;
                sourceLeftDip_ = 0.0f;
                sourceRightDip_ = 0.0f;

                const float maxBodyWidth = static_cast<float>(kMaxWidthDip - 2 * kPadXDip);
                wil::com_ptr<IDWriteTextLayout> probe;
                if (SUCCEEDED(dw->CreateTextLayout(
                        bodyStr.c_str(), static_cast<UINT32>(bodyStr.size()), fmt.get(),
                        maxBodyWidth, 100000.0f, &probe))) {
                    DWRITE_TEXT_METRICS metrics{};
                    if (SUCCEEDED(probe->GetMetrics(&metrics))) {
                        const int desiredW =
                            static_cast<int>(std::ceil(metrics.widthIncludingTrailingWhitespace)) +
                            2 * kPadXDip + 10;
                        targetWidthDip = std::clamp(desiredW, kMinWidthDip,
                                                    std::min(kMaxWidthDip, maxMonitorWidthDip));
                    }
                }

                const float finalBodyWidth = static_cast<float>(targetWidthDip - 2 * kPadXDip);
                bodyLeftDip_ = static_cast<float>(kPadXDip);
                bodyRightDip_ = static_cast<float>(targetWidthDip - kPadXDip);
                bodyLayout_.reset();
                if (SUCCEEDED(dw->CreateTextLayout(
                        bodyStr.c_str(), static_cast<UINT32>(bodyStr.size()), fmt.get(),
                        finalBodyWidth, 100000.0f, &bodyLayout_))) {
                    DWRITE_TEXT_METRICS metrics{};
                    if (SUCCEEDED(bodyLayout_->GetMetrics(&metrics))) {
                        bodyHeightDip = std::max(waitingSkeleton_ ? 76 : 36,
                                                 static_cast<int>(std::ceil(metrics.height)));
                    }
                }
            }
        }
    }

    headerHeightDip_ = 42.0f;
    footerHeightDip_ = 44.0f;
    const bool showCallout =
        !waitingSkeleton_ &&
        (request_.hasLowConfidenceOcr || truncated_ || interrupted_ || request_.tooLongForCard);
    calloutHeightDip_ = showCallout ? 26.0f : 0.0f;
    const int colLabelDip = (compareMode_ && !interleavedCompare_) ? 24 : 0;
    const int bodyPadTopDip = 12;
    const int bodyPadBottomDip = 12;
    const int calloutGapDip = showCallout ? 8 : 0;
    bodyContentHeightDip_ = waitingSkeleton_ ? std::max(76, bodyHeightDip) : bodyHeightDip;
    const int maxPaneHeightDip =
        compareMode_ ? std::max(sourceContentHeightDip_, bodyContentHeightDip_)
                     : bodyContentHeightDip_;
    contentHeightDip_ = static_cast<int>(headerHeightDip_) + bodyPadTopDip + colLabelDip +
                        maxPaneHeightDip + calloutGapDip + static_cast<int>(calloutHeightDip_) +
                        bodyPadBottomDip + static_cast<int>(footerHeightDip_);
    currentWidthDip_ = targetWidthDip;
    currentHeightDip_ = std::min(kMaxHeightDip, std::max(146, contentHeightDip_));

    bodyAreaTopDip_ = headerHeightDip_ + static_cast<float>(bodyPadTopDip + colLabelDip);
    calloutTopDip_ = static_cast<float>(currentHeightDip_) - footerHeightDip_ -
                     static_cast<float>(bodyPadBottomDip) - calloutHeightDip_;
    bodyAreaBottomDip_ =
        showCallout ? (calloutTopDip_ - static_cast<float>(calloutGapDip))
                    : (static_cast<float>(currentHeightDip_) - footerHeightDip_ -
                       static_cast<float>(bodyPadBottomDip));
    bodyViewportHeightDip_ = std::max(28, static_cast<int>(bodyAreaBottomDip_ - bodyAreaTopDip_));
    const int maxBodyScroll = std::max(0, bodyContentHeightDip_ - bodyViewportHeightDip_);
    if (!completed_ && !userScrolledUp_) {
        scrollOffsetDip_ = maxBodyScroll;
    } else {
        scrollOffsetDip_ = std::clamp(scrollOffsetDip_, 0, maxBodyScroll);
    }
    sourceScrollOffsetDip_ = std::clamp(
        sourceScrollOffsetDip_, 0, std::max(0, sourceContentHeightDip_ - bodyViewportHeightDip_));

    const int widthPx = DipToPx(currentWidthDip_);
    const int heightPx = DipToPx(currentHeightDip_);
    const int offsetPx = DipToPx(12);

    int x = std::clamp<int>(request_.anchorRectPx.left, work.left,
                            std::max<int>(work.left, work.right - widthPx));
    int y = request_.anchorRectPx.bottom + offsetPx;

    if (userMoved_) {
        HMONITOR curMon = ::MonitorFromRect(&cardScreenRect_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO curMi{};
        curMi.cbSize = sizeof(curMi);
        ::GetMonitorInfoW(curMon, &curMi);
        const RECT curWork = curMi.rcWork;
        x = std::clamp<int>(cardScreenRect_.left, curWork.left,
                            std::max<int>(curWork.left, curWork.right - widthPx));
        y = std::clamp<int>(cardScreenRect_.top, curWork.top,
                            std::max<int>(curWork.top, curWork.bottom - heightPx));
    } else if (animateEnter) {
        if (y + heightPx > work.bottom &&
            request_.anchorRectPx.top - offsetPx - heightPx >= work.top) {
            placedAbove_ = true;
            y = request_.anchorRectPx.top - offsetPx - heightPx;
        } else {
            placedAbove_ = false;
            y = std::min<int>(y, std::max<int>(work.top, work.bottom - heightPx));
        }
    } else if (placedAbove_) {
        // Anchor bottom edge when card is above selection (§9.4)
        y = std::max<int>(work.top, cardScreenRect_.bottom - heightPx);
    } else {
        y = std::min<int>(cardScreenRect_.top, std::max<int>(work.top, work.bottom - heightPx));
        if (y < request_.anchorRectPx.bottom &&
            request_.anchorRectPx.top - offsetPx - heightPx >= work.top) {
            placedAbove_ = true;
            y = request_.anchorRectPx.top - offsetPx - heightPx;
        }
    }

    cardScreenRect_ = RECT{x, y, x + widthPx, y + heightPx};

    UpdateButtonRects();

    ::SetWindowPos(hwnd_, HWND_TOPMOST, x, y, widthPx, heightPx, SWP_NOACTIVATE | SWP_NOREDRAW);

    if (!manager_.isGdiFallback() && manager_.dcompDevice() && rootVisual_) {
        if (!surface_ || widthPx != surfaceWidthPx_ || heightPx != surfaceHeightPx_) {
            wil::com_ptr<IDCompositionSurface> newSurf;
            if (SUCCEEDED(manager_.dcompDevice()->CreateSurface(
                    static_cast<UINT>(widthPx), static_cast<UINT>(heightPx),
                    DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &newSurf)) &&
                newSurf) {
                if (RenderToSurface(newSurf.get())) {
                    surface_ = std::move(newSurf);
                    surfaceWidthPx_ = widthPx;
                    surfaceHeightPx_ = heightPx;
                    rootVisual_->SetContent(surface_.get());
                    manager_.dcompDevice()->Commit();
                }
            }
        } else {
            Render();
        }
    } else {
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }

    if (animateEnter && !request_.reduceMotion && !IsSystemReducedMotion() && dcompTarget_ &&
        rootVisual_ && manager_.dcompDevice()) {
        CommitDCompOpacityAnimation(0.0f, 1.0f, screentranslate::tokens::motion::cardEnter.durationMs,
                                    true);
    }
}

void CardSurface::UpdateButtonRects() {
    st::domain::CardLayoutInput input;
    input.contentMinWidthDip = currentWidthDip_;
    input.maxWidthDip = compareMode_ ? (interleavedCompare_ ? kInterleavedMaxWidthDip : kCompareMaxWidthDip)
                                     : kMaxWidthDip;
    input.cardHeightDip = currentHeightDip_;
    input.isScreenshotCard = request_.isScreenshotCard;
    input.compareMode = compareMode_;
    input.interleavedCompare = interleavedCompare_;
    input.pinned = pinned_;
    input.copiedFeedback = copiedFeedback_;
    input.hasSourceText = !request_.fullSourceUtf8.empty();

    const auto layout = st::domain::ComputeCardToolbarLayout(input);
    if (layout.minCardWidthDip > currentWidthDip_) {
        currentWidthDip_ = layout.minCardWidthDip;
    }

    auto toRect = [](st::domain::RectDip r) {
        return RECT{r.left, r.top, r.right, r.bottom};
    };

    closeBtnDip_ = toRect(layout.closeBtn);
    compareBtnDip_ = layout.showCompareBtn ? toRect(layout.compareBtn) : RECT{0, 0, 0, 0};
    sentenceBtnDip_ = layout.showSentenceBtn ? toRect(layout.sentenceBtn) : RECT{0, 0, 0, 0};
    pinBtnDip_ = toRect(layout.pinBtn);
    mainBtnDip_ = toRect(layout.mainBtn);
    copyBtnDip_ = toRect(layout.copyBtn);

    if (hovered_ && hwnd_) {
        POINT curPt{};
        ::GetCursorPos(&curPt);
        ::ScreenToClient(hwnd_, &curPt);
        const POINT ptDip{::MulDiv(curPt.x, 96, static_cast<int>(dpi_)),
                          ::MulDiv(curPt.y, 96, static_cast<int>(dpi_))};
        int nextHover = -1;
        if (!::IsRectEmpty(&compareBtnDip_) && ::PtInRect(&compareBtnDip_, ptDip)) nextHover = 4;
        else if (compareMode_ && !::IsRectEmpty(&sentenceBtnDip_) && ::PtInRect(&sentenceBtnDip_, ptDip)) nextHover = 5;
        else if (::PtInRect(&copyBtnDip_, ptDip)) nextHover = 0;
        else if (::PtInRect(&pinBtnDip_, ptDip)) nextHover = 1;
        else if (::PtInRect(&mainBtnDip_, ptDip)) nextHover = 2;
        else if (::PtInRect(&closeBtnDip_, ptDip)) nextHover = 3;
        hoveredBtnIndex_ = nextHover;
    }
}

void CardSurface::Render() {
    if (!hwnd_) {
        return;
    }
    if (manager_.isGdiFallback() || !surface_ || !manager_.d2dContext() || !manager_.dcompDevice()) {
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (RenderToSurface(surface_.get())) {
        manager_.dcompDevice()->Commit();
    }
}

bool CardSurface::RenderToSurface(IDCompositionSurface* targetSurface) {
    if (!hwnd_ || !targetSurface || !manager_.d2dContext() || !manager_.dcompDevice()) {
        return false;
    }

    auto* dc = manager_.d2dContext();
    wil::com_ptr<IDXGISurface> dxgiSurface;
    POINT offset{};
    HRESULT hr = targetSurface->BeginDraw(nullptr, IID_PPV_ARGS(&dxgiSurface), &offset);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        if (manager_.RebuildDevicesOnReset()) {
            MeasureAndResize(false);
        } else {
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return false;
    }
    if (FAILED(hr) || !dxgiSurface) {
        return false;
    }

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_), static_cast<float>(dpi_));
    wil::com_ptr<ID2D1Bitmap1> targetBitmap;
    if (SUCCEEDED(dc->CreateBitmapFromDxgiSurface(dxgiSurface.get(), &props, &targetBitmap))) {
        const auto& pal = GetPalette(request_.darkMode);
        const bool hc = IsHighContrast();

        dc->SetTarget(targetBitmap.get());
        dc->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Translation(
            static_cast<float>(offset.x) * 96.0f / static_cast<float>(dpi_),
            static_cast<float>(offset.y) * 96.0f / static_cast<float>(dpi_)));

        D2D1_COLOR_F bgTopColor = request_.darkMode
                                      ? D2D1::ColorF(0.149f, 0.165f, 0.204f, 1.0f)
                                      : D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f);
        D2D1_COLOR_F bgBottomColor = request_.darkMode
                                         ? D2D1::ColorF(0.118f, 0.129f, 0.165f, 1.0f)
                                         : D2D1::ColorF(0.969f, 0.973f, 0.988f, 1.0f);
        D2D1_COLOR_F borderColor = request_.darkMode
                                       ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f)
                                       : D2D1::ColorF(0.059f, 0.090f, 0.165f, 0.11f);
        D2D1_COLOR_F primaryColor = ToD2D(pal.textPrimary);
        D2D1_COLOR_F secondaryColor = ToD2D(pal.textSecondary);
        D2D1_COLOR_F tertiaryColor = ToD2D(pal.textTertiary);
        D2D1_COLOR_F accentColor = ToD2D(pal.accent);
        if (hc) {
            const COLORREF winRgb = ::GetSysColor(COLOR_WINDOW);
            const COLORREF textRgb = ::GetSysColor(COLOR_WINDOWTEXT);
            bgTopColor = D2D1::ColorF(GetRValue(winRgb) / 255.0f, GetGValue(winRgb) / 255.0f,
                                      GetBValue(winRgb) / 255.0f, 1.0f);
            bgBottomColor = bgTopColor;
            primaryColor = D2D1::ColorF(GetRValue(textRgb) / 255.0f, GetGValue(textRgb) / 255.0f,
                                        GetBValue(textRgb) / 255.0f, 1.0f);
            secondaryColor = primaryColor;
            tertiaryColor = primaryColor;
            borderColor = primaryColor;
        }

        dc->Clear(bgTopColor);

        const float w = static_cast<float>(currentWidthDip_);
        const float h = static_cast<float>(currentHeightDip_);

        wil::com_ptr<ID2D1SolidColorBrush> borderBrush;
        wil::com_ptr<ID2D1SolidColorBrush> primaryBrush;
        wil::com_ptr<ID2D1SolidColorBrush> secondaryBrush;
        wil::com_ptr<ID2D1SolidColorBrush> tertiaryBrush;
        wil::com_ptr<ID2D1SolidColorBrush> accentBrush;
        wil::com_ptr<ID2D1SolidColorBrush> onAccentBrush;
        dc->CreateSolidColorBrush(borderColor, &borderBrush);
        dc->CreateSolidColorBrush(primaryColor, &primaryBrush);
        dc->CreateSolidColorBrush(secondaryColor, &secondaryBrush);
        dc->CreateSolidColorBrush(tertiaryColor, &tertiaryBrush);
        dc->CreateSolidColorBrush(accentColor, &accentBrush);
        dc->CreateSolidColorBrush(ToD2D(pal.onAccent), &onAccentBrush);

        // Subtle vertical surface gradient
        {
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, bgTopColor},
                {1.0f, bgBottomColor},
            };
            wil::com_ptr<ID2D1GradientStopCollection> stopCol;
            wil::com_ptr<ID2D1LinearGradientBrush> gradBrush;
            if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &stopCol)) && stopCol &&
                SUCCEEDED(dc->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f),
                                                        D2D1::Point2F(0.0f, h)),
                    stopCol.get(), &gradBrush)) &&
                gradBrush) {
                dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, h), gradBrush.get());
            }
        }

        // Header & footer subtle tinted bands
        if (!hc) {
            const D2D1_COLOR_F bandCol = request_.darkMode
                                             ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.025f)
                                             : D2D1::ColorF(0.059f, 0.090f, 0.165f, 0.024f);
            wil::com_ptr<ID2D1SolidColorBrush> bandBrush;
            dc->CreateSolidColorBrush(bandCol, &bandBrush);
            if (bandBrush) {
                dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, headerHeightDip_), bandBrush.get());
                dc->FillRectangle(D2D1::RectF(0.0f, h - footerHeightDip_, w, h), bandBrush.get());
            }
        }

        if (borderBrush) {
            const D2D1_COLOR_F divCol = request_.darkMode
                                            ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f)
                                            : D2D1::ColorF(0.059f, 0.090f, 0.165f, 0.07f);
            wil::com_ptr<ID2D1SolidColorBrush> divBrush;
            dc->CreateSolidColorBrush(hc ? borderColor : divCol, &divBrush);
            if (divBrush) {
                dc->DrawLine(D2D1::Point2F(0.0f, headerHeightDip_),
                             D2D1::Point2F(w, headerHeightDip_), divBrush.get(), 1.0f);
                dc->DrawLine(D2D1::Point2F(0.0f, h - footerHeightDip_),
                             D2D1::Point2F(w, h - footerHeightDip_), divBrush.get(), 1.0f);
            }
            dc->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), 11.5f, 11.5f),
                borderBrush.get(), 1.0f);
            if (!hc) {
                wil::com_ptr<ID2D1SolidColorBrush> topHi;
                dc->CreateSolidColorBrush(
                    request_.darkMode ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f)
                                      : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.85f),
                    &topHi);
                if (topHi) {
                    dc->DrawLine(D2D1::Point2F(12.0f, 1.0f), D2D1::Point2F(w - 12.0f, 1.0f),
                                 topHi.get(), 1.0f);
                }
            }
        }

        // Subtle centered drag-grip pill at top edge
        if (tertiaryBrush) {
            auto gripCol = ToD2D(pal.textTertiary);
            gripCol.a = hovered_ ? 0.60f : 0.32f;
            wil::com_ptr<ID2D1SolidColorBrush> gripBrush;
            dc->CreateSolidColorBrush(gripCol, &gripBrush);
            if (gripBrush) {
                const float gx = (w - 30.0f) * 0.5f;
                dc->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(gx, 4.0f, gx + 30.0f, 7.0f), 1.5f, 1.5f),
                    gripBrush.get());
            }
        }

        auto* dw = manager_.dwriteFactory();
        if (dw && secondaryBrush && accentBrush) {
            // Left language badge pill
            const std::wstring langText =
                request_.sourceLangLabel + L" → " + request_.targetLangLabel;
            wil::com_ptr<IDWriteTextFormat> pillFmt;
            float pillRight = static_cast<float>(kPadXDip);
            if (SUCCEEDED(dw->CreateTextFormat(
                    screentranslate::tokens::fonts::kPrimarySans, nullptr,
                    DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"zh-CN", &pillFmt))) {
                wil::com_ptr<IDWriteTextLayout> pillLayout;
                float textW = 72.0f;
                if (SUCCEEDED(dw->CreateTextLayout(langText.c_str(),
                                                   static_cast<UINT32>(langText.size()),
                                                   pillFmt.get(), 220.0f, 22.0f, &pillLayout))) {
                    DWRITE_TEXT_METRICS pm{};
                    if (SUCCEEDED(pillLayout->GetMetrics(&pm))) {
                        textW = std::ceil(pm.widthIncludingTrailingWhitespace);
                    }
                }
                const float pillLeft = 14.0f;
                const float pillW = std::min(168.0f, textW + 16.0f);
                const float pillTop = 10.0f;
                const float pillH = 22.0f;
                pillRight = pillLeft + pillW;

                auto pillBgCol = ToD2D(pal.accent);
                pillBgCol.a = request_.darkMode ? 0.16f : 0.11f;
                wil::com_ptr<ID2D1SolidColorBrush> pillBg;
                dc->CreateSolidColorBrush(pillBgCol, &pillBg);
                if (pillBg && !hc) {
                    dc->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(pillLeft, pillTop, pillRight, pillTop + pillH),
                                          11.0f, 11.0f),
                        pillBg.get());
                }
                pillFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                pillFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                dc->DrawTextW(langText.c_str(), static_cast<UINT32>(langText.size()), pillFmt.get(),
                              D2D1::RectF(pillLeft, pillTop, pillRight, pillTop + pillH),
                              hc ? primaryBrush.get() : accentBrush.get());
            }

            // Source preview snippet next to language pill
            const float previewLeft = pillRight + 8.0f;
            const float previewRight = static_cast<float>(closeBtnDip_.left) - 6.0f;
            if (previewRight > previewLeft + 24.0f) {
                wil::com_ptr<IDWriteTextFormat> capFmt;
                if (SUCCEEDED(dw->CreateTextFormat(
                        screentranslate::tokens::fonts::kPrimarySans, nullptr,
                        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"zh-CN", &capFmt))) {
                    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                    wil::com_ptr<IDWriteInlineObject> ellipsis;
                    dw->CreateEllipsisTrimmingSign(capFmt.get(), &ellipsis);
                    capFmt->SetTrimming(&trim, ellipsis.get());
                    capFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                    capFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

                    const std::wstring_view previewStr =
                        compareMode_
                            ? (interleavedCompare_ ? std::wstring_view(L"原文译文逐句对照")
                                                   : std::wstring_view(L"原文译文双栏对照"))
                            : std::wstring_view(request_.sourcePreview);
                    dc->DrawTextW(previewStr.data(), static_cast<UINT32>(previewStr.size()),
                                  capFmt.get(),
                                  D2D1::RectF(previewLeft, 10.0f, previewRight, 32.0f),
                                  tertiaryBrush ? tertiaryBrush.get() : secondaryBrush.get());
                }
            }
        }

        auto drawScrollbar = [&](float colRight, int paneContentH, int paneScrollOff) {
            if (paneContentH <= bodyViewportHeightDip_ || bodyViewportHeightDip_ <= 0) {
                return;
            }
            const float trackH = bodyAreaBottomDip_ - bodyAreaTopDip_;
            const float thumbH = std::max(
                20.0f, trackH * static_cast<float>(bodyViewportHeightDip_) /
                           static_cast<float>(paneContentH));
            const int maxScroll = std::max(1, paneContentH - bodyViewportHeightDip_);
            const float thumbTop =
                bodyAreaTopDip_ +
                (trackH - thumbH) * static_cast<float>(paneScrollOff) / static_cast<float>(maxScroll);
            auto sbCol = ToD2D(pal.textSecondary);
            sbCol.a = hovered_ ? 0.50f : 0.24f;
            wil::com_ptr<ID2D1SolidColorBrush> sbBrush;
            dc->CreateSolidColorBrush(sbCol, &sbBrush);
            if (sbBrush) {
                dc->FillRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(colRight - 4.0f, thumbTop, colRight, thumbTop + thumbH),
                        2.0f, 2.0f),
                    sbBrush.get());
            }
        };

        // Side-by-side source inset panel when compareMode_ is active without interleaved mode
        if (compareMode_ && !interleavedCompare_ && dw && secondaryBrush) {
            const float panelLeft = static_cast<float>(kPadXDip);
            const float panelRight = sourceRightDip_ + 10.0f;
            const float panelTop = headerHeightDip_ + 8.0f;
            const float panelBottom = bodyAreaBottomDip_ + 4.0f;
            if (!hc) {
                wil::com_ptr<ID2D1SolidColorBrush> insetBg;
                dc->CreateSolidColorBrush(ToD2D(pal.surfaceSubtle), &insetBg);
                if (insetBg) {
                    dc->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(panelLeft, panelTop, panelRight, panelBottom),
                                          8.0f, 8.0f),
                        insetBg.get());
                }
            }
            if (borderBrush) {
                dc->DrawRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(panelLeft, panelTop, panelRight, panelBottom),
                                      8.0f, 8.0f),
                    borderBrush.get(), 1.0f);
            }

            wil::com_ptr<IDWriteTextFormat> colCapFmt;
            if (SUCCEEDED(dw->CreateTextFormat(
                    screentranslate::tokens::fonts::kPrimarySans, nullptr,
                    DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, 11.0f, L"zh-CN", &colCapFmt))) {
                const float capTop = headerHeightDip_ + 13.0f;
                dc->DrawTextW(L"原文", 2, colCapFmt.get(),
                              D2D1::RectF(sourceLeftDip_, capTop, sourceRightDip_, capTop + 16.0f),
                              tertiaryBrush ? tertiaryBrush.get() : secondaryBrush.get());
                dc->DrawTextW(L"译文", 2, colCapFmt.get(),
                              D2D1::RectF(bodyLeftDip_, capTop, bodyRightDip_, capTop + 16.0f),
                              accentBrush ? accentBrush.get() : secondaryBrush.get());
            }

            if (sourceLayout_) {
                const float srcTop = bodyAreaTopDip_ - static_cast<float>(sourceScrollOffsetDip_);
                dc->PushAxisAlignedClip(
                    D2D1::RectF(sourceLeftDip_, bodyAreaTopDip_, sourceRightDip_, bodyAreaBottomDip_),
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                dc->DrawTextLayout(D2D1::Point2F(sourceLeftDip_, srcTop), sourceLayout_.get(),
                                   secondaryBrush.get());
                dc->PopAxisAlignedClip();
                drawScrollbar(sourceRightDip_, sourceContentHeightDip_, sourceScrollOffsetDip_);
            }
        }

        // Body text or modern skeleton shimmer
        if (waitingSkeleton_) {
            const float skelLeft = compareMode_ ? bodyLeftDip_ : static_cast<float>(kPadXDip);
            const float skelRight = compareMode_ ? bodyRightDip_ : (w - static_cast<float>(kPadXDip));
            const float skelW = std::max(80.0f, skelRight - skelLeft);
            const float skelTop = bodyAreaTopDip_;

            if (accentBrush) {
                dc->FillEllipse(
                    D2D1::Ellipse(D2D1::Point2F(skelLeft + 4.0f, skelTop + 9.0f), 3.5f, 3.5f),
                    accentBrush.get());
            }
            if (dw && secondaryBrush) {
                wil::com_ptr<IDWriteTextFormat> stFmt;
                if (SUCCEEDED(dw->CreateTextFormat(
                        screentranslate::tokens::fonts::kPrimarySans, nullptr,
                        DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"zh-CN", &stFmt))) {
                    dc->DrawTextW(stageLabel_.c_str(), static_cast<UINT32>(stageLabel_.size()),
                                  stFmt.get(),
                                  D2D1::RectF(skelLeft + 14.0f, skelTop, skelRight, skelTop + 20.0f),
                                  secondaryBrush.get());
                }
            }
            const D2D1_COLOR_F barCol = request_.darkMode
                                            ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f)
                                            : D2D1::ColorF(0.059f, 0.090f, 0.165f, 0.07f);
            wil::com_ptr<ID2D1SolidColorBrush> barBrush;
            dc->CreateSolidColorBrush(hc ? borderColor : barCol, &barBrush);
            if (barBrush) {
                const float widths[3] = {skelW * 0.94f, skelW * 0.78f, skelW * 0.54f};
                for (int i = 0; i < 3; ++i) {
                    const float by = skelTop + 26.0f + static_cast<float>(i) * 16.0f;
                    dc->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(skelLeft, by, skelLeft + widths[i], by + 9.0f),
                                          4.5f, 4.5f),
                        barBrush.get());
                }
            }
        } else if (compareMode_ && interleavedCompare_ && primaryBrush && secondaryBrush) {
            dc->PushAxisAlignedClip(
                D2D1::RectF(bodyLeftDip_, bodyAreaTopDip_, bodyRightDip_, bodyAreaBottomDip_),
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

            wil::com_ptr<ID2D1SolidColorBrush> blockBgBrush;
            dc->CreateSolidColorBrush(ToD2D(pal.surfaceSubtle), &blockBgBrush);

            auto srcRailCol = ToD2D(pal.textTertiary);
            srcRailCol.a = 0.42f;
            wil::com_ptr<ID2D1SolidColorBrush> srcRailBrush;
            dc->CreateSolidColorBrush(srcRailCol, &srcRailBrush);

            const D2D1_COLOR_F pairDivCol = request_.darkMode
                                                ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f)
                                                : D2D1::ColorF(0.059f, 0.090f, 0.165f, 0.06f);
            wil::com_ptr<ID2D1SolidColorBrush> pairDivBrush;
            dc->CreateSolidColorBrush(hc ? borderColor : pairDivCol, &pairDivBrush);

            const float cardRight = std::max(bodyLeftDip_ + 40.0f, bodyRightDip_ - 6.0f);
            const float textX = bodyLeftDip_ + 16.0f;
            const float railX = bodyLeftDip_ + 8.0f;

            for (const auto& blk : interleavedBlocks_) {
                const float y0 = bodyAreaTopDip_ - static_cast<float>(scrollOffsetDip_) + blk.topDip;
                const float y1 = y0 + blk.totalHeightDip;
                if (y1 < bodyAreaTopDip_ - 4.0f || y0 > bodyAreaBottomDip_ + 4.0f) {
                    continue;
                }

                const D2D1_ROUNDED_RECT blkRc =
                    D2D1::RoundedRect(D2D1::RectF(bodyLeftDip_, y0, cardRight, y1), 8.0f, 8.0f);
                if (blockBgBrush && !hc) {
                    dc->FillRoundedRectangle(blkRc, blockBgBrush.get());
                }
                if (borderBrush) {
                    dc->DrawRoundedRectangle(blkRc, borderBrush.get(), 1.0f);
                }

                if (blk.sourceLayout) {
                    if (srcRailBrush) {
                        dc->FillRoundedRectangle(
                            D2D1::RoundedRect(
                                D2D1::RectF(railX, y0 + blk.sourceYDip + 2.0f, railX + 2.0f,
                                            y0 + blk.sourceYDip + blk.sourceHeightDip - 2.0f),
                                1.0f, 1.0f),
                            srcRailBrush.get());
                    }
                    dc->DrawTextLayout(D2D1::Point2F(textX, y0 + blk.sourceYDip),
                                       blk.sourceLayout.get(), secondaryBrush.get());
                }

                if (blk.sourceLayout && (blk.translatedLayout || !completed_) && pairDivBrush) {
                    const float divY = y0 + blk.transYDip - 3.0f;
                    dc->DrawLine(D2D1::Point2F(textX, divY),
                                 D2D1::Point2F(cardRight - 10.0f, divY), pairDivBrush.get(), 1.0f);
                }

                if (blk.translatedLayout) {
                    if (accentBrush) {
                        dc->FillRoundedRectangle(
                            D2D1::RoundedRect(
                                D2D1::RectF(railX, y0 + blk.transYDip + 2.0f, railX + 2.5f,
                                            y0 + blk.transYDip + blk.transHeightDip - 2.0f),
                                1.25f, 1.25f),
                            accentBrush.get());
                    }
                    dc->DrawTextLayout(D2D1::Point2F(textX, y0 + blk.transYDip),
                                       blk.translatedLayout.get(), primaryBrush.get());
                } else if (!completed_ && dw && tertiaryBrush) {
                    wil::com_ptr<IDWriteTextFormat> waitFmt;
                    if (SUCCEEDED(dw->CreateTextFormat(
                            screentranslate::tokens::fonts::kPrimarySans, nullptr,
                            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC,
                            DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"zh-CN", &waitFmt))) {
                        dc->DrawTextW(L"等待译文…", 5, waitFmt.get(),
                                      D2D1::RectF(textX, y0 + blk.transYDip, cardRight - 10.0f,
                                                  y0 + blk.transYDip + blk.transHeightDip),
                                      tertiaryBrush.get());
                    }
                }
            }

            dc->PopAxisAlignedClip();
            drawScrollbar(bodyRightDip_, bodyContentHeightDip_, scrollOffsetDip_);
        } else if (bodyLayout_ && primaryBrush && secondaryBrush) {
            const float bodyTop = bodyAreaTopDip_ - static_cast<float>(scrollOffsetDip_);
            dc->PushAxisAlignedClip(
                D2D1::RectF(bodyLeftDip_, bodyAreaTopDip_, bodyRightDip_, bodyAreaBottomDip_),
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

            if (hasTextSelection_()) {
                const UINT32 selStart = std::min(selAnchorPos_, selActivePos_);
                const UINT32 selLen = std::max(selAnchorPos_, selActivePos_) - selStart;
                UINT32 actualCount = 0;
                bodyLayout_->HitTestTextRange(selStart, selLen, bodyLeftDip_,
                                              bodyTop, nullptr, 0, &actualCount);
                if (actualCount > 0) {
                    std::vector<DWRITE_HIT_TEST_METRICS> htm(actualCount);
                    if (SUCCEEDED(bodyLayout_->HitTestTextRange(
                            selStart, selLen, bodyLeftDip_, bodyTop, htm.data(),
                            actualCount, &actualCount))) {
                        wil::com_ptr<ID2D1SolidColorBrush> selBrush;
                        auto selCol = ToD2D(pal.accent);
                        selCol.a = 0.28f;
                        dc->CreateSolidColorBrush(selCol, &selBrush);
                        if (selBrush) {
                            for (UINT32 i = 0; i < actualCount; ++i) {
                                dc->FillRectangle(
                                    D2D1::RectF(htm[i].left, htm[i].top,
                                                htm[i].left + htm[i].width,
                                                htm[i].top + htm[i].height),
                                    selBrush.get());
                            }
                        }
                    }
                }
            }

            dc->DrawTextLayout(D2D1::Point2F(bodyLeftDip_, bodyTop),
                               bodyLayout_.get(), primaryBrush.get());
            dc->PopAxisAlignedClip();
            drawScrollbar(bodyRightDip_, bodyContentHeightDip_, scrollOffsetDip_);
        }

        // Non-destructive OCR low-confidence / truncation callout pill
        if (calloutHeightDip_ > 0.0f && dw) {
            const float cLeft = static_cast<float>(kPadXDip);
            const float cRight = w - static_cast<float>(kPadXDip);
            const D2D1_RECT_F cRect = D2D1::RectF(cLeft, calloutTopDip_, cRight,
                                                  calloutTopDip_ + calloutHeightDip_);
            auto warnBg = ToD2D(pal.warning);
            warnBg.a = request_.darkMode ? 0.16f : 0.12f;
            wil::com_ptr<ID2D1SolidColorBrush> callBg;
            wil::com_ptr<ID2D1SolidColorBrush> callFg;
            dc->CreateSolidColorBrush(warnBg, &callBg);
            dc->CreateSolidColorBrush(ToD2D(pal.warning), &callFg);
            if (callBg && !hc) {
                dc->FillRoundedRectangle(D2D1::RoundedRect(cRect, 6.0f, 6.0f), callBg.get());
            }
            wil::com_ptr<IDWriteTextFormat> callFmt;
            if (callFg && SUCCEEDED(dw->CreateTextFormat(
                              screentranslate::tokens::fonts::kPrimarySans, nullptr,
                              DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
                              DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"zh-CN", &callFmt))) {
                callFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                const wchar_t* callMsg =
                    interrupted_
                        ? L"生成中断，内容可能不完整"
                        : (request_.tooLongForCard
                               ? L"仅能读取部分选区，请分段或在主窗粘贴"
                               : ((request_.hasLowConfidenceOcr && truncated_)
                                      ? L"OCR 置信度偏低且译文已截断，可转主窗编辑或拆分重译"
                                      : (request_.hasLowConfidenceOcr
                                             ? L"OCR 置信度偏低，可点下方“编辑原文”核对"
                                             : L"译文已达单次长度上限，可转“主窗”拆分重译")));
                dc->DrawTextW(callMsg, static_cast<UINT32>(std::wcslen(callMsg)), callFmt.get(),
                              D2D1::RectF(cLeft + 10.0f, cRect.top, cRight - 8.0f, cRect.bottom),
                              hc ? primaryBrush.get() : callFg.get());
            }
        }

        // Top-right close icon button + bottom Fluent pill toolbar
        if (dw && secondaryBrush && accentBrush) {
            wil::com_ptr<IDWriteTextFormat> iconFmt;
            (void)dw->CreateTextFormat(
                screentranslate::tokens::fonts::kIconPrimary, nullptr,
                DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                11.5f, L"en-US", &iconFmt);
            if (iconFmt) {
                iconFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                iconFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }

            wil::com_ptr<IDWriteTextFormat> btnFmt;
            (void)dw->CreateTextFormat(
                screentranslate::tokens::fonts::kPrimarySans, nullptr,
                DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                12.0f, L"zh-CN", &btnFmt);
            if (btnFmt) {
                btnFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                btnFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }

            // Close button (top-right)
            {
                const D2D1_RECT_F cr = D2D1::RectF(
                    static_cast<float>(closeBtnDip_.left), static_cast<float>(closeBtnDip_.top),
                    static_cast<float>(closeBtnDip_.right), static_cast<float>(closeBtnDip_.bottom));
                const bool closeHover = (hoveredBtnIndex_ == 3);
                if (closeHover && !hc) {
                    auto dCol = ToD2D(pal.danger);
                    dCol.a = 0.16f;
                    wil::com_ptr<ID2D1SolidColorBrush> closeBg;
                    dc->CreateSolidColorBrush(dCol, &closeBg);
                    if (closeBg) {
                        dc->FillRoundedRectangle(D2D1::RoundedRect(cr, 6.0f, 6.0f), closeBg.get());
                    }
                }
                wil::com_ptr<ID2D1SolidColorBrush> closeFg;
                dc->CreateSolidColorBrush(closeHover ? ToD2D(pal.danger) : secondaryColor,
                                          &closeFg);
                const wchar_t closeGlyph[2] = {screentranslate::tokens::icons::close, L'\0'};
                if (iconFmt && closeFg) {
                    dc->DrawTextW(closeGlyph, 1, iconFmt.get(), cr, closeFg.get());
                } else if (btnFmt && closeFg) {
                    dc->DrawTextW(L"×", 1, btnFmt.get(), cr, closeFg.get());
                }
            }

            auto drawActionPill = [&](const RECT& r, wchar_t glyph, const wchar_t* label, int idx,
                                      bool active, bool isPrimary, bool isSuccess) {
                const D2D1_RECT_F rf = D2D1::RectF(
                    static_cast<float>(r.left), static_cast<float>(r.top),
                    static_cast<float>(r.right), static_cast<float>(r.bottom));
                const bool isHovered = (hoveredBtnIndex_ == idx);

                if (isSuccess) {
                    wil::com_ptr<ID2D1SolidColorBrush> bg;
                    dc->CreateSolidColorBrush(ToD2D(pal.success), &bg);
                    if (bg) dc->FillRoundedRectangle(D2D1::RoundedRect(rf, 6.0f, 6.0f), bg.get());
                } else if (isPrimary) {
                    wil::com_ptr<ID2D1SolidColorBrush> bg;
                    dc->CreateSolidColorBrush(
                        isHovered ? ToD2D(pal.accentHover) : ToD2D(pal.accent), &bg);
                    if (bg) dc->FillRoundedRectangle(D2D1::RoundedRect(rf, 6.0f, 6.0f), bg.get());
                } else if (active) {
                    auto actBgCol = ToD2D(pal.accent);
                    actBgCol.a = request_.darkMode ? 0.18f : 0.12f;
                    auto actStrokeCol = ToD2D(pal.accent);
                    actStrokeCol.a = 0.40f;
                    wil::com_ptr<ID2D1SolidColorBrush> bg;
                    wil::com_ptr<ID2D1SolidColorBrush> st;
                    dc->CreateSolidColorBrush(actBgCol, &bg);
                    dc->CreateSolidColorBrush(actStrokeCol, &st);
                    if (bg && !hc) {
                        dc->FillRoundedRectangle(D2D1::RoundedRect(rf, 6.0f, 6.0f), bg.get());
                    }
                    if (st) {
                        dc->DrawRoundedRectangle(D2D1::RoundedRect(rf, 6.0f, 6.0f), st.get(), 1.0f);
                    }
                } else if (isHovered && !hc) {
                    wil::com_ptr<ID2D1SolidColorBrush> bg;
                    dc->CreateSolidColorBrush(ToD2D(pal.surfaceSubtle), &bg);
                    if (bg) dc->FillRoundedRectangle(D2D1::RoundedRect(rf, 6.0f, 6.0f), bg.get());
                    if (borderBrush) {
                        dc->DrawRoundedRectangle(D2D1::RoundedRect(rf, 6.0f, 6.0f),
                                                 borderBrush.get(), 1.0f);
                    }
                }

                ID2D1SolidColorBrush* fg = secondaryBrush.get();
                if (isSuccess || isPrimary) {
                    fg = onAccentBrush ? onAccentBrush.get() : primaryBrush.get();
                } else if (active) {
                    fg = accentBrush.get();
                } else if (isHovered) {
                    fg = primaryBrush.get();
                }

                if (glyph != 0 && iconFmt && btnFmt && fg) {
                    const float iconW = 14.0f;
                    const float padL = 7.0f;
                    const D2D1_RECT_F ir = D2D1::RectF(rf.left + padL, rf.top, rf.left + padL + iconW,
                                                       rf.bottom);
                    const D2D1_RECT_F tr = D2D1::RectF(rf.left + padL + iconW + 2.0f, rf.top,
                                                       rf.right - 6.0f, rf.bottom);
                    dc->DrawTextW(&glyph, 1, iconFmt.get(), ir, fg);
                    dc->DrawTextW(label, static_cast<UINT32>(std::wcslen(label)), btnFmt.get(), tr,
                                  fg);
                } else if (btnFmt && fg) {
                    dc->DrawTextW(label, static_cast<UINT32>(std::wcslen(label)), btnFmt.get(), rf,
                                  fg);
                }

                if (keyboardFocusVisible_ && focusedBtnIndex_ == idx) {
                    wil::com_ptr<ID2D1SolidColorBrush> focusBrush;
                    dc->CreateSolidColorBrush(ToD2D(pal.accent), &focusBrush);
                    if (focusBrush) {
                        const D2D1_RECT_F focusRf =
                            D2D1::RectF(rf.left - 1.5f, rf.top - 1.5f, rf.right + 1.5f,
                                        rf.bottom + 1.5f);
                        dc->DrawRoundedRectangle(D2D1::RoundedRect(focusRf, 7.0f, 7.0f),
                                                 focusBrush.get(), 1.5f);
                    }
                }
            };

            if (!::IsRectEmpty(&compareBtnDip_)) {
                drawActionPill(compareBtnDip_, screentranslate::tokens::icons::swap, L"对比", 4,
                               compareMode_, false, false);
            }
            if (compareMode_ && !::IsRectEmpty(&sentenceBtnDip_)) {
                drawActionPill(sentenceBtnDip_, kSentenceCompareGlyph, L"逐句", 5,
                               interleavedCompare_, false, false);
            }
            drawActionPill(pinBtnDip_, screentranslate::tokens::icons::pin,
                           pinned_ ? L"已固定" : L"固定", 1, pinned_, false, false);
            drawActionPill(mainBtnDip_, 0, request_.isScreenshotCard ? L"编辑原文" : L"主窗", 2,
                           false, false, false);
            if (request_.fullSourceUtf8.empty()) {
                wil::com_ptr<ID2D1SolidColorBrush> disabledVeil;
                const D2D1_COLOR_F veilCol = request_.darkMode
                                                 ? D2D1::ColorF(0.10f, 0.11f, 0.13f, 0.55f)
                                                 : D2D1::ColorF(0.98f, 0.98f, 0.99f, 0.55f);
                if (SUCCEEDED(dc->CreateSolidColorBrush(veilCol, &disabledVeil)) && disabledVeil) {
                    dc->FillRoundedRectangle(
                        D2D1::RoundedRect(
                            D2D1::RectF(static_cast<float>(mainBtnDip_.left),
                                        static_cast<float>(mainBtnDip_.top),
                                        static_cast<float>(mainBtnDip_.right),
                                        static_cast<float>(mainBtnDip_.bottom)),
                            6.0f, 6.0f),
                        disabledVeil.get());
                }
            }
            drawActionPill(copyBtnDip_,
                           copiedFeedback_ ? screentranslate::tokens::icons::check
                                           : screentranslate::tokens::icons::copy,
                           copiedFeedback_ ? L"已复制" : L"复制", 0, false, true, copiedFeedback_);
        }

        dc->EndDraw();
        dc->SetTarget(nullptr);
    }

    targetSurface->EndDraw();
    return true;
}

void CardSurface::RenderGdiFallback(HDC hdc) {
    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    ::FillRect(hdc, &rc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    ::SetBkMode(hdc, TRANSPARENT);
    ::SetTextColor(hdc, ::GetSysColor(COLOR_WINDOWTEXT));

    const int bottomReserve = DipToPx(44);
    RECT textRc{DipToPx(12), DipToPx(38), rc.right - DipToPx(12),
                std::max<LONG>(DipToPx(44), rc.bottom - bottomReserve)};
    const std::wstring& body = waitingSkeleton_ ? stageLabel_ : translatedText_;
    ::DrawTextW(hdc, body.c_str(), static_cast<int>(body.size()), &textRc, DT_WORDBREAK);

    auto drawGdiBtn = [&](const RECT& dipRc, const wchar_t* label, int btnIdx) {
        if (::IsRectEmpty(&dipRc)) return;
        RECT pxRc{DipToPx(dipRc.left), DipToPx(dipRc.top), DipToPx(dipRc.right),
                  DipToPx(dipRc.bottom)};
        ::FillRect(hdc, &pxRc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
        const UINT edge = (keyboardFocusVisible_ && focusedBtnIndex_ == btnIdx) ? EDGE_RAISED : EDGE_ETCHED;
        ::DrawEdge(hdc, &pxRc, edge, BF_RECT);
        ::DrawTextW(hdc, label, -1, &pxRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    drawGdiBtn(closeBtnDip_, L"×", 3);
    drawGdiBtn(mainBtnDip_, request_.isScreenshotCard ? L"编辑原文" : L"主窗", 2);
    drawGdiBtn(copyBtnDip_, copiedFeedback_ ? L"已复制" : L"复制", 0);
}

void CardSurface::CommitDCompOpacityAnimation(float from, float to, UINT durationMs, bool enterSlide) {
    if (!manager_.dcompDevice() || !rootVisual_) {
        return;
    }
    wil::com_ptr<IDCompositionVisual2> v2;
    if (FAILED(rootVisual_->QueryInterface(IID_PPV_ARGS(&v2)))) {
        return;
    }
    wil::com_ptr<IDCompositionEffectGroup> eg;
    if (FAILED(manager_.dcompDevice()->CreateEffectGroup(&eg))) {
        return;
    }

    const float T = static_cast<float>(durationMs) / 1000.0f;
    wil::com_ptr<IDCompositionAnimation> opAnim;
    if (SUCCEEDED(manager_.dcompDevice()->CreateAnimation(&opAnim))) {
        if (to > from) {
            const auto& c = screentranslate::tokens::motion::cardEnter;
            opAnim->AddCubic(0.0, c.a0, c.a1, c.a2, c.a3);
            opAnim->End(T, to);
        } else {
            const auto& c = screentranslate::tokens::motion::cardExit;
            opAnim->AddCubic(0.0, 1.0f, 0.0f, 0.0f, -c.a3);
            opAnim->End(T, to);
        }
        eg->SetOpacity(opAnim.get());
    }

    if (enterSlide) {
        wil::com_ptr<IDCompositionAnimation> yAnim;
        if (SUCCEEDED(manager_.dcompDevice()->CreateAnimation(&yAnim))) {
            const float slidePx = DipToPxF(8.0f);
            yAnim->AddCubic(0.0, slidePx, -3.0f * slidePx / T, 3.0f * slidePx / (T * T),
                            -slidePx / (T * T * T));
            yAnim->End(T, 0.0f);
            rootVisual_->SetOffsetY(yAnim.get());
        }
    }

    v2->SetEffect(eg.get());
    manager_.dcompDevice()->Commit();
    if (enterSlide && hwnd_) {
        ::SetTimer(hwnd_, kEnterAnimDoneTimerId, durationMs + 20, nullptr);
    }
}

void CardSurface::StartAutoDismissTimer() {
    if (!hwnd_ || !request_.isHoverCard || pinned_ || userMoved_ || hovered_ ||
        hasTextSelection_() || !completed_) {
        return;
    }
    const int ms = st::domain::compute_card_auto_dismiss_ms(translatedText_.size());
    ::SetTimer(hwnd_, kAutoDismissTimerId, static_cast<UINT>(ms), nullptr);
}

std::string CardSurface::GetSelectedOrFullUtf8() const {
    if (hasTextSelection_() && !translatedText_.empty()) {
        const UINT32 start = std::min(selAnchorPos_, selActivePos_);
        const UINT32 end = std::min<UINT32>(static_cast<UINT32>(translatedText_.size()),
                                            std::max(selAnchorPos_, selActivePos_));
        if (end > start) {
            return WideToUtf8(std::wstring_view(translatedText_).substr(start, end - start));
        }
    }
    return translatedUtf8_;
}

void CardSurface::RaiseUiaCompletionNotification() {
    if (!hwnd_ || translatedText_.empty()) {
        return;
    }
    if (!uiaProvider_) {
        uiaProvider_ = new CardUiaProvider(this, hwnd_, L"截屏翻译结果卡片", translatedText_);
    } else {
        uiaProvider_->UpdateText(translatedText_);
    }
    ::UiaRaiseNotificationEvent(
        static_cast<IRawElementProviderSimple*>(uiaProvider_),
        NotificationKind_ActionCompleted, NotificationProcessing_MostRecent,
        wil::make_bstr(translatedText_.c_str()).get(),
        wil::make_bstr(L"ScreenTranslateCard").get());
}

void CardSurface::PauseAutoDismissTimer() {
    if (hwnd_) {
        ::KillTimer(hwnd_, kAutoDismissTimerId);
    }
}

void CardSurface::ActivateForSelection() {
    if (!hwnd_) {
        return;
    }
    LONG_PTR ex = ::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if (ex & WS_EX_NOACTIVATE) {
        ::SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex & ~WS_EX_NOACTIVATE);
    }
    ::SetForegroundWindow(hwnd_);
}

void CardSurface::TogglePin() {
    pinned_ = !pinned_;
    if (pinned_) {
        PauseAutoDismissTimer();
        ::KillTimer(hwnd_, kHoverLeaveTimerId);
        hoverLeaveTimerActive_ = false;
        ActivateForSelection();
    } else {
        StartAutoDismissTimer();
    }
    UpdateButtonRects();
    Render();
    if (callbacks_.onPinChanged) {
        callbacks_.onPinChanged();
    }
}

void CardSurface::CycleButtonFocus(int delta) {
    std::vector<int> order;
    if (!::IsRectEmpty(&compareBtnDip_)) order.push_back(4);
    if (compareMode_ && !::IsRectEmpty(&sentenceBtnDip_)) order.push_back(5);
    if (!::IsRectEmpty(&pinBtnDip_)) order.push_back(1);
    if (!::IsRectEmpty(&mainBtnDip_) && !request_.fullSourceUtf8.empty()) order.push_back(2);
    if (!::IsRectEmpty(&copyBtnDip_)) order.push_back(0);
    if (!::IsRectEmpty(&closeBtnDip_)) order.push_back(3);
    if (order.empty()) {
        return;
    }
    int pos = -1;
    for (int i = 0; i < static_cast<int>(order.size()); ++i) {
        if (order[i] == focusedBtnIndex_) {
            pos = i;
            break;
        }
    }
    const int n = static_cast<int>(order.size());
    if (pos < 0) {
        pos = (delta >= 0) ? 0 : (n - 1);
    } else {
        pos = (pos + delta + n) % n;
    }
    focusedBtnIndex_ = order[pos];
    keyboardFocusVisible_ = true;
    Render();
}

void CardSurface::ActivateFocusedButton() {
    switch (focusedBtnIndex_) {
        case 4:  // Compare
            if (!request_.fullSourceUtf8.empty()) {
                compareMode_ = !compareMode_;
                scrollOffsetDip_ = 0;
                sourceScrollOffsetDip_ = 0;
                MeasureAndResize(false);
            }
            break;
        case 5:  // Sentence
            if (compareMode_) {
                interleavedCompare_ = !interleavedCompare_;
                scrollOffsetDip_ = 0;
                sourceScrollOffsetDip_ = 0;
                MeasureAndResize(false);
            }
            break;
        case 1:  // Pin
            TogglePin();
            break;
        case 0: {  // Copy
            const std::string textToCopy = GetSelectedOrFullUtf8();
            if (callbacks_.onCopy && !textToCopy.empty() && callbacks_.onCopy(textToCopy)) {
                copiedFeedback_ = true;
                UpdateButtonRects();
                ::SetTimer(hwnd_, kCopyFeedbackTimerId, 1200, nullptr);
                Render();
            }
            break;
        }
        case 2: {  // Open in main
            if (!request_.fullSourceUtf8.empty()) {
                CardTransferPayload transfer;
                transfer.requestId = request_.requestId;
                transfer.sourceUtf8 = request_.fullSourceUtf8;
                transfer.translatedUtf8 = translatedUtf8_;
                transfer.sourceLang =
                    request_.sourceLangUtf8.empty() ? "自动检测" : request_.sourceLangUtf8;
                transfer.targetLang =
                    request_.targetLangUtf8.empty() ? "简体中文" : request_.targetLangUtf8;
                transfer.lowConfidenceOcr = request_.hasLowConfidenceOcr;
                transfer.truncated = truncated_;
                if (!completed_ && !failed_) {
                    if (callbacks_.onCancel && !request_.requestId.empty()) {
                        callbacks_.onCancel(request_.requestId);
                    }
                    transfer.status = "cancelled";
                    transfer.finishReason = "cancelled";
                } else if (failed_) {
                    transfer.status = "error";
                    transfer.finishReason = "error";
                } else if (interrupted_) {
                    transfer.status = "done";
                    transfer.finishReason = "interrupted";
                } else if (truncated_) {
                    transfer.status = "done";
                    transfer.finishReason = "length";
                } else {
                    transfer.status = translatedUtf8_.empty() ? "idle" : "done";
                    transfer.finishReason = translatedUtf8_.empty() ? "" : "stop";
                }
                if (callbacks_.onOpenInMain) {
                    callbacks_.onOpenInMain(transfer);
                }
                BeginFadeOutAndClose(90);
            }
            break;
        }
        case 3:  // Close
            if (callbacks_.onUserDismissed) {
                callbacks_.onUserDismissed();
            }
            BeginFadeOutAndClose(screentranslate::tokens::motion::cardExit.durationMs);
            break;
        default:
            break;
    }
}

bool CardSurface::ContainsScreenPoint(POINT screenPt) const noexcept {
    if (!hwnd_ || closing_) {
        return false;
    }
    RECT rc{};
    return ::GetWindowRect(hwnd_, &rc) != FALSE && ::PtInRect(&rc, screenPt) != FALSE;
}

void CardSurface::NotifyGlobalCursorMoved(POINT pt) {
    if (!hwnd_ || !request_.isHoverCard || pinned_ || userMoved_ || closing_) {
        return;
    }
    const int expandPx = DipToPx(24);
    RECT combined{};
    ::UnionRect(&combined, &request_.anchorRectPx, &cardScreenRect_);
    ::InflateRect(&combined, expandPx, expandPx);
    if (::PtInRect(&combined, pt)) {
        if (hoverLeaveTimerActive_) {
            ::KillTimer(hwnd_, kHoverLeaveTimerId);
            hoverLeaveTimerActive_ = false;
        }
    } else if (!hoverLeaveTimerActive_) {
        ::SetTimer(hwnd_, kHoverLeaveTimerId, 400, nullptr);
        hoverLeaveTimerActive_ = true;
    }
}

LRESULT CALLBACK CardSurface::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CardSurface* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<CardSurface*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<CardSurface*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleMessage(msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CardSurface::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            if (!manager_.isGdiFallback()) {
                return 1;
            }
            break;

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                if (draggingWindow_) {
                    ::SetCursor(::LoadCursorW(nullptr, IDC_SIZEALL));
                    return TRUE;
                }
                POINT curPt{};
                ::GetCursorPos(&curPt);
                ::ScreenToClient(hwnd_, &curPt);
                const int xDip = ::MulDiv(curPt.x, 96, static_cast<int>(dpi_));
                const int yDip = ::MulDiv(curPt.y, 96, static_cast<int>(dpi_));
                const POINT ptDip{xDip, yDip};
                if (::PtInRect(&compareBtnDip_, ptDip) ||
                    (compareMode_ && ::PtInRect(&sentenceBtnDip_, ptDip)) ||
                    ::PtInRect(&copyBtnDip_, ptDip) ||
                    ::PtInRect(&pinBtnDip_, ptDip) ||
                    (!request_.fullSourceUtf8.empty() && ::PtInRect(&mainBtnDip_, ptDip)) ||
                    ::PtInRect(&closeBtnDip_, ptDip)) {
                    ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
                if (yDip < static_cast<int>(headerHeightDip_)) {
                    ::SetCursor(::LoadCursorW(nullptr, IDC_SIZEALL));
                    return TRUE;
                }
                if (bodyLayout_ && !waitingSkeleton_ &&
                    static_cast<float>(yDip) >= bodyAreaTopDip_ &&
                    static_cast<float>(yDip) < bodyAreaBottomDip_ &&
                    static_cast<float>(xDip) >= bodyLeftDip_ &&
                    static_cast<float>(xDip) <= bodyRightDip_) {
                    const float xDipF =
                        static_cast<float>(curPt.x) * 96.0f / static_cast<float>(dpi_);
                    const float yDipF =
                        static_cast<float>(curPt.y) * 96.0f / static_cast<float>(dpi_);
                    const float bodyTop = bodyAreaTopDip_ - static_cast<float>(scrollOffsetDip_);
                    BOOL isTrailing = FALSE;
                    BOOL isInside = FALSE;
                    DWRITE_HIT_TEST_METRICS htm{};
                    if (SUCCEEDED(bodyLayout_->HitTestPoint(xDipF - bodyLeftDip_,
                                                            yDipF - bodyTop, &isTrailing, &isInside,
                                                            &htm)) &&
                        isInside) {
                        ::SetCursor(::LoadCursorW(nullptr, IDC_IBEAM));
                        return TRUE;
                    }
                }
                ::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = ::BeginPaint(hwnd_, &ps);
            if (manager_.isGdiFallback()) {
                RenderGdiFallback(hdc);
            }
            ::EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_GETOBJECT: {
            if (static_cast<LONG>(lParam) == UiaRootObjectId) {
                if (!uiaProvider_) {
                    uiaProvider_ =
                        new CardUiaProvider(this, hwnd_, L"截屏翻译结果卡片", translatedText_);
                }
                return ::UiaReturnRawElementProvider(
                    hwnd_, wParam, lParam,
                    static_cast<IRawElementProviderSimple*>(uiaProvider_));
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            PauseAutoDismissTimer();
            ::KillTimer(hwnd_, kHoverLeaveTimerId);
            hoverLeaveTimerActive_ = false;

            const int xDip = ::MulDiv(GET_X_LPARAM(lParam), 96, static_cast<int>(dpi_));
            const int yDip = ::MulDiv(GET_Y_LPARAM(lParam), 96, static_cast<int>(dpi_));
            const POINT ptDip{xDip, yDip};
            int hitBtn = -1;
            if (::PtInRect(&compareBtnDip_, ptDip)) hitBtn = 4;
            else if (compareMode_ && ::PtInRect(&sentenceBtnDip_, ptDip)) hitBtn = 5;
            else if (::PtInRect(&copyBtnDip_, ptDip)) hitBtn = 0;
            else if (::PtInRect(&pinBtnDip_, ptDip)) hitBtn = 1;
            else if (::PtInRect(&mainBtnDip_, ptDip)) hitBtn = 2;
            else if (::PtInRect(&closeBtnDip_, ptDip)) hitBtn = 3;
            if (hitBtn >= 0) {
                pressedBtnIndex_ = hitBtn;
                ::SetCapture(hwnd_);
                return 0;
            }

            const float xDipF = static_cast<float>(GET_X_LPARAM(lParam)) * 96.0f / static_cast<float>(dpi_);
            const float yDipF = static_cast<float>(GET_Y_LPARAM(lParam)) * 96.0f / static_cast<float>(dpi_);
            const float bodyTop = bodyAreaTopDip_ - static_cast<float>(scrollOffsetDip_);
            if (bodyLayout_ && !waitingSkeleton_ && yDipF >= bodyAreaTopDip_ &&
                yDipF < bodyAreaBottomDip_ && xDipF >= bodyLeftDip_ && xDipF <= bodyRightDip_) {
                BOOL isTrailing = FALSE;
                BOOL isInside = FALSE;
                DWRITE_HIT_TEST_METRICS htm{};
                if (SUCCEEDED(bodyLayout_->HitTestPoint(xDipF - bodyLeftDip_,
                                                        yDipF - bodyTop, &isTrailing, &isInside,
                                                        &htm)) &&
                    isInside) {
                    const UINT32 pos = htm.textPosition + (isTrailing ? 1u : 0u);
                    selectingText_ = true;
                    selAnchorPos_ = pos;
                    selActivePos_ = pos;
                    ActivateForSelection();
                    ::SetCapture(hwnd_);
                    Render();
                    return 0;
                }
            }

            // Anywhere else (header, drag grip, margins, blank area): start free window drag
            // without stealing foreground focus from the user's active window.
            if (hasTextSelection_()) {
                selAnchorPos_ = 0;
                selActivePos_ = 0;
                Render();
            }
            draggingWindow_ = true;
            ::GetCursorPos(&dragStartCursorPx_);
            RECT winRc{};
            ::GetWindowRect(hwnd_, &winRc);
            dragStartWinOriginPx_ = POINT{winRc.left, winRc.top};
            ::SetCapture(hwnd_);
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (draggingWindow_) {
                POINT curScreen{};
                ::GetCursorPos(&curScreen);
                const int dx = curScreen.x - dragStartCursorPx_.x;
                const int dy = curScreen.y - dragStartCursorPx_.y;
                if (std::abs(dx) >= 3 || std::abs(dy) >= 3) {
                    userMoved_ = true;
                    PauseAutoDismissTimer();
                    ::KillTimer(hwnd_, kHoverLeaveTimerId);
                    hoverLeaveTimerActive_ = false;
                }
                const int vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
                const int vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
                const int vw = std::max(320, ::GetSystemMetrics(SM_CXVIRTUALSCREEN));
                const int vh = std::max(240, ::GetSystemMetrics(SM_CYVIRTUALSCREEN));
                const int winW = std::max(1, static_cast<int>(cardScreenRect_.right - cardScreenRect_.left));
                const int minX = vx - winW + DipToPx(64);
                const int maxX = vx + vw - DipToPx(64);
                const int minY = vy;
                const int maxY = vy + vh - DipToPx(36);
                const int newX = std::clamp<int>(dragStartWinOriginPx_.x + dx, minX, std::max(minX, maxX));
                const int newY = std::clamp<int>(dragStartWinOriginPx_.y + dy, minY, std::max(minY, maxY));
                ::SetWindowPos(hwnd_, HWND_TOPMOST, newX, newY, 0, 0,
                               SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
                ::GetWindowRect(hwnd_, &cardScreenRect_);
                return 0;
            }

            bool needsRender = false;
            if (!hovered_) {
                hovered_ = true;
                PauseAutoDismissTimer();
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                ::TrackMouseEvent(&tme);
                needsRender = true;
            }
            const float xDipF = static_cast<float>(GET_X_LPARAM(lParam)) * 96.0f / static_cast<float>(dpi_);
            const float yDipF = static_cast<float>(GET_Y_LPARAM(lParam)) * 96.0f / static_cast<float>(dpi_);
            if (selectingText_ && bodyLayout_) {
                const float bodyTop = bodyAreaTopDip_ - static_cast<float>(scrollOffsetDip_);
                BOOL isTrailing = FALSE;
                BOOL isInside = FALSE;
                DWRITE_HIT_TEST_METRICS htm{};
                if (SUCCEEDED(bodyLayout_->HitTestPoint(xDipF - bodyLeftDip_,
                                                        yDipF - bodyTop, &isTrailing, &isInside,
                                                        &htm))) {
                    const UINT32 nextPos = htm.textPosition + (isTrailing ? 1u : 0u);
                    if (nextPos != selActivePos_) {
                        selActivePos_ = nextPos;
                        needsRender = true;
                    }
                }
                if (needsRender) {
                    Render();
                }
                return 0;
            }
            const int xDip = static_cast<int>(xDipF);
            const int yDip = static_cast<int>(yDipF);
            const POINT ptDip{xDip, yDip};
            int nextHover = -1;
            if (::PtInRect(&compareBtnDip_, ptDip)) nextHover = 4;
            else if (compareMode_ && ::PtInRect(&sentenceBtnDip_, ptDip)) nextHover = 5;
            else if (::PtInRect(&copyBtnDip_, ptDip)) nextHover = 0;
            else if (::PtInRect(&pinBtnDip_, ptDip)) nextHover = 1;
            else if (::PtInRect(&mainBtnDip_, ptDip)) nextHover = 2;
            else if (::PtInRect(&closeBtnDip_, ptDip)) nextHover = 3;
            if (nextHover != hoveredBtnIndex_) {
                hoveredBtnIndex_ = nextHover;
                needsRender = true;
            }
            if (needsRender) {
                Render();
            }
            return 0;
        }

        case WM_MOUSELEAVE: {
            hovered_ = false;
            hoveredBtnIndex_ = -1;
            StartAutoDismissTimer();
            Render();
            return 0;
        }

        case WM_CAPTURECHANGED: {
            draggingWindow_ = false;
            selectingText_ = false;
            pressedBtnIndex_ = -1;
            return 0;
        }

        case WM_LBUTTONUP: {
            if (draggingWindow_) {
                draggingWindow_ = false;
                ::ReleaseCapture();
                ::GetWindowRect(hwnd_, &cardScreenRect_);
                Render();
                return 0;
            }
            if (selectingText_) {
                selectingText_ = false;
                ::ReleaseCapture();
                if (!hasTextSelection_()) {
                    StartAutoDismissTimer();
                }
                Render();
                return 0;
            }
            const int pressedBtn = pressedBtnIndex_;
            if (pressedBtn >= 0) {
                pressedBtnIndex_ = -1;
                ::ReleaseCapture();
            }
            const int xDip = ::MulDiv(GET_X_LPARAM(lParam), 96, static_cast<int>(dpi_));
            const int yDip = ::MulDiv(GET_Y_LPARAM(lParam), 96, static_cast<int>(dpi_));
            const POINT ptDip{xDip, yDip};
            if (pressedBtn == 4 && ::PtInRect(&compareBtnDip_, ptDip)) {
                compareMode_ = !compareMode_;
                if (!compareMode_) {
                    interleavedCompare_ = false;
                }
                scrollOffsetDip_ = 0;
                sourceScrollOffsetDip_ = 0;
                selAnchorPos_ = 0;
                selActivePos_ = 0;
                MeasureAndResize(false);
                return 0;
            }
            if (pressedBtn == 5 && compareMode_ && ::PtInRect(&sentenceBtnDip_, ptDip)) {
                interleavedCompare_ = !interleavedCompare_;
                scrollOffsetDip_ = 0;
                sourceScrollOffsetDip_ = 0;
                selAnchorPos_ = 0;
                selActivePos_ = 0;
                MeasureAndResize(false);
                return 0;
            }
            if (pressedBtn == 0 && ::PtInRect(&copyBtnDip_, ptDip)) {
                const std::string textToCopy = GetSelectedOrFullUtf8();
                if (callbacks_.onCopy && !textToCopy.empty() && callbacks_.onCopy(textToCopy)) {
                    copiedFeedback_ = true;
                    UpdateButtonRects();
                    ::SetTimer(hwnd_, kCopyFeedbackTimerId, 1200, nullptr);
                    Render();
                }
                return 0;
            }
            if (pressedBtn == 1 && ::PtInRect(&pinBtnDip_, ptDip)) {
                TogglePin();
                return 0;
            }
            if (pressedBtn == 2 && ::PtInRect(&mainBtnDip_, ptDip)) {
                if (request_.fullSourceUtf8.empty()) {
                    // Disable edit/transfer while OCR has not produced source text yet (B05).
                    return 0;
                }
                CardTransferPayload transfer;
                transfer.requestId = request_.requestId;
                transfer.sourceUtf8 = request_.fullSourceUtf8;
                transfer.translatedUtf8 = translatedUtf8_;
                transfer.sourceLang =
                    request_.sourceLangUtf8.empty() ? "自动检测" : request_.sourceLangUtf8;
                transfer.targetLang =
                    request_.targetLangUtf8.empty() ? "简体中文" : request_.targetLangUtf8;
                transfer.lowConfidenceOcr = request_.hasLowConfidenceOcr;
                transfer.truncated = truncated_;

                if (!completed_ && !failed_) {
                    // Explicitly cancel in-flight card translation and mark cancelled (no fake done/stop).
                    if (callbacks_.onCancel && !request_.requestId.empty()) {
                        callbacks_.onCancel(request_.requestId);
                    }
                    transfer.status = "cancelled";
                    transfer.finishReason = "cancelled";
                } else if (failed_) {
                    transfer.status = "error";
                    transfer.finishReason = "error";
                } else if (interrupted_) {
                    transfer.status = "done";
                    transfer.finishReason = "interrupted";
                } else if (truncated_) {
                    transfer.status = "done";
                    transfer.finishReason = "length";
                } else {
                    transfer.status = translatedUtf8_.empty() ? "idle" : "done";
                    transfer.finishReason = translatedUtf8_.empty() ? "" : "stop";
                }

                if (callbacks_.onOpenInMain) {
                    callbacks_.onOpenInMain(transfer);
                }
                BeginFadeOutAndClose(90);
                return 0;
            }
            if (pressedBtn == 3 && ::PtInRect(&closeBtnDip_, ptDip)) {
                if (callbacks_.onUserDismissed) {
                    callbacks_.onUserDismissed();
                }
                BeginFadeOutAndClose(screentranslate::tokens::motion::cardExit.durationMs);
                return 0;
            }
            if (pressedBtn < 0) {
                ActivateForSelection();
            }
            return 0;
        }

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            POINT curPt{};
            ::GetCursorPos(&curPt);
            ::ScreenToClient(hwnd_, &curPt);
            const float xDip = static_cast<float>(curPt.x) * 96.0f / static_cast<float>(dpi_);
            if (compareMode_ && !interleavedCompare_ && xDip < bodyLeftDip_) {
                const int maxSrcScroll = std::max(0, sourceContentHeightDip_ - bodyViewportHeightDip_);
                if (maxSrcScroll > 0) {
                    sourceScrollOffsetDip_ =
                        std::clamp(sourceScrollOffsetDip_ - (delta / 4), 0, maxSrcScroll);
                    Render();
                }
            } else {
                const int maxBodyScroll = std::max(0, bodyContentHeightDip_ - bodyViewportHeightDip_);
                if (maxBodyScroll > 0) {
                    scrollOffsetDip_ = std::clamp(scrollOffsetDip_ - (delta / 4), 0, maxBodyScroll);
                    userScrolledUp_ = (scrollOffsetDip_ < maxBodyScroll - 8);
                    Render();
                }
            }
            return 0;
        }

        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            MeasureAndResize(false);
            return 0;
        }

        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE) {
                if (callbacks_.onUserDismissed) {
                    callbacks_.onUserDismissed();
                }
                BeginFadeOutAndClose(screentranslate::tokens::motion::cardExit.durationMs);
                return 0;
            }
            if (wParam == VK_TAB) {
                const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
                CycleButtonFocus(shift ? -1 : 1);
                return 0;
            }
            if ((wParam == VK_RETURN || wParam == VK_SPACE) && keyboardFocusVisible_ &&
                focusedBtnIndex_ >= 0) {
                ActivateFocusedButton();
                return 0;
            }
            if (wParam == VK_UP || wParam == VK_DOWN) {
                const int maxBodyScroll = std::max(0, bodyContentHeightDip_ - bodyViewportHeightDip_);
                if (maxBodyScroll > 0) {
                    const int step = (wParam == VK_DOWN) ? 32 : -32;
                    scrollOffsetDip_ = std::clamp(scrollOffsetDip_ + step, 0, maxBodyScroll);
                    userScrolledUp_ = (scrollOffsetDip_ < maxBodyScroll - 8);
                    Render();
                }
                return 0;
            }
            if (wParam == 'C' && (::GetKeyState(VK_CONTROL) & 0x8000)) {
                const std::string textToCopy = GetSelectedOrFullUtf8();
                if (callbacks_.onCopy && !textToCopy.empty() && callbacks_.onCopy(textToCopy)) {
                    copiedFeedback_ = true;
                    UpdateButtonRects();
                    ::SetTimer(hwnd_, kCopyFeedbackTimerId, 1200, nullptr);
                    Render();
                }
                return 0;
            }
            break;
        }

        case WM_TIMER: {
            if (wParam == kStreamBatchTimerId) {
                ::KillTimer(hwnd_, kStreamBatchTimerId);
                hasPendingResize_ = false;
                MeasureAndResize(false);
                return 0;
            }
            if (wParam == kAutoDismissTimerId) {
                ::KillTimer(hwnd_, kAutoDismissTimerId);
                BeginFadeOutAndClose(screentranslate::tokens::motion::cardExit.durationMs);
                return 0;
            }
            if (wParam == kHoverLeaveTimerId) {
                ::KillTimer(hwnd_, kHoverLeaveTimerId);
                hoverLeaveTimerActive_ = false;
                if (request_.isHoverCard && !pinned_ && !userMoved_) {
                    BeginFadeOutAndClose(90);
                }
                return 0;
            }
            if (wParam == kCopyFeedbackTimerId) {
                ::KillTimer(hwnd_, kCopyFeedbackTimerId);
                copiedFeedback_ = false;
                UpdateButtonRects();
                Render();
                return 0;
            }
            if (wParam == kCloseAnimTimerId) {
                ::KillTimer(hwnd_, kCloseAnimTimerId);
                auto cb = callbacks_.onClosed;
                DestroyImmediate();
                if (cb) {
                    cb(this);
                }
                return 0;
            }
            if (wParam == kEnterAnimDoneTimerId) {
                ::KillTimer(hwnd_, kEnterAnimDoneTimerId);
                if (rootVisual_ && manager_.dcompDevice()) {
                    wil::com_ptr<IDCompositionVisual2> v2;
                    if (SUCCEEDED(rootVisual_->QueryInterface(IID_PPV_ARGS(&v2))) && v2) {
                        v2->SetEffect(nullptr);
                    }
                    rootVisual_->SetOffsetY(0.0f);
                    manager_.dcompDevice()->Commit();
                }
                return 0;
            }
            break;
        }

        case WM_NCDESTROY:
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            return 0;
    }

    return ::DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace st::platform::windows::ui
