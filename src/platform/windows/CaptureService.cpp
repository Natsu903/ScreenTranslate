#include "CaptureService.hpp"
#include "adapters/ocr/OcrIpcProtocol.hpp"
#include "domain/logger.hpp"

#include <d3d10.h>
#include <roapi.h>
#include <shellscalingapi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winstring.h>
#include <wrl.h>
#include <wrl/implements.h>
#include <wil/resource.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>

#pragma comment(lib, "runtimeobject.lib")
#pragma comment(lib, "shcore.lib")

namespace st::platform::windows {

namespace {

using ABI::Windows::Graphics::Capture::Direct3D11CaptureFrame;
using ABI::Windows::Graphics::Capture::Direct3D11CaptureFramePool;
using ABI::Windows::Graphics::Capture::GraphicsCaptureSession;
using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame;
using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool;
using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2;
using ABI::Windows::Graphics::Capture::IGraphicsCaptureItem;
using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession;
using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2;
using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession3;
using ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;
using ABI::Windows::Graphics::SizeInt32;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

std::string FormatHrHex(HRESULT hr) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
    return std::string(buf);
}

class SharedManualEvent {
public:
    SharedManualEvent() noexcept : handle_(::CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~SharedManualEvent() {
        if (handle_) {
            ::CloseHandle(handle_);
            handle_ = nullptr;
        }
    }
    SharedManualEvent(const SharedManualEvent&) = delete;
    SharedManualEvent& operator=(const SharedManualEvent&) = delete;

    void Signal() const noexcept {
        if (handle_) {
            ::SetEvent(handle_);
        }
    }

    [[nodiscard]] HANDLE get() const noexcept { return handle_; }

private:
    HANDLE handle_{nullptr};
};

using BorderlessCompletedHandlerBase = ABI::Windows::Foundation::IAsyncOperationCompletedHandler<
    ABI::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus>;

class BorderlessAccessCompletedHandler final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, BorderlessCompletedHandlerBase, FtmBase> {
public:
    explicit BorderlessAccessCompletedHandler(std::shared_ptr<SharedManualEvent> evt)
        : evt_(std::move(evt)) {}

    HRESULT STDMETHODCALLTYPE Invoke(
        ABI::Windows::Foundation::IAsyncOperation<
            ABI::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus>*,
        ABI::Windows::Foundation::AsyncStatus) override {
        if (evt_) {
            evt_->Signal();
        }
        return S_OK;
    }

private:
    std::shared_ptr<SharedManualEvent> evt_;
};

using FrameArrivedHandlerBase =
    ABI::Windows::Foundation::ITypedEventHandler<Direct3D11CaptureFramePool*, IInspectable*>;

class FrameArrivedEventHandler final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, FrameArrivedHandlerBase, FtmBase> {
public:
    explicit FrameArrivedEventHandler(std::shared_ptr<SharedManualEvent> evt)
        : evt_(std::move(evt)) {}

    HRESULT STDMETHODCALLTYPE Invoke(IDirect3D11CaptureFramePool*, IInspectable*) override {
        if (evt_) {
            evt_->Signal();
        }
        return S_OK;
    }

private:
    std::shared_ptr<SharedManualEvent> evt_;
};

void RequestBorderlessCaptureAccessOnce() {
    static std::once_flag once;
    std::call_once(once, []() {
        HSTRING_HEADER accessHdr{};
        HSTRING accessStr = nullptr;
        const wchar_t* kAccessClass = RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureAccess;
        if (FAILED(::WindowsCreateStringReference(
                kAccessClass, static_cast<UINT32>(std::wcslen(kAccessClass)), &accessHdr,
                &accessStr))) {
            return;
        }
        wil::com_ptr<ABI::Windows::Graphics::Capture::IGraphicsCaptureAccessStatics> accessStatics;
        if (FAILED(::RoGetActivationFactory(accessStr, IID_PPV_ARGS(&accessStatics))) ||
            !accessStatics) {
            return;
        }
        using ABI::Windows::Graphics::Capture::GraphicsCaptureAccessKind_Borderless;
        using ABI::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus;
        wil::com_ptr<ABI::Windows::Foundation::IAsyncOperation<AppCapabilityAccessStatus>> op;
        const HRESULT reqHr =
            accessStatics->RequestAccessAsync(GraphicsCaptureAccessKind_Borderless, &op);
        if (FAILED(reqHr) || !op) {
            st::domain::log_debug("capture", "wgc_borderless_request",
                                  "RequestAccessAsync(Borderless) unavailable: " + FormatHrHex(reqHr));
            return;
        }
        auto evt = std::make_shared<SharedManualEvent>();
        if (!evt->get()) {
            return;
        }
        auto handler = Make<BorderlessAccessCompletedHandler>(evt);
        if (SUCCEEDED(op->put_Completed(handler.Get()))) {
            const DWORD wr = ::WaitForSingleObject(evt->get(), 200);
            if (wr == WAIT_TIMEOUT) {
                st::domain::log_debug("capture", "wgc_borderless_timeout",
                                      "RequestAccessAsync(Borderless) timed out after 200ms");
            }
        }
    });
}

BOOL CALLBACK EnumMonitorProc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
    auto* list = reinterpret_cast<std::vector<HMONITOR>*>(lParam);
    list->push_back(hMon);
    return TRUE;
}

bool TryCaptureMonitorWgc(ID3D11Device* d3dDevice, HMONITOR hMon, const RECT& monRect,
                          std::mutex& ctxMutex, wil::com_ptr<ID3D11Texture2D>& outTex) {
    if (!d3dDevice || !hMon) {
        return false;
    }

    const int width = monRect.right - monRect.left;
    const int height = monRect.bottom - monRect.top;
    if (width <= 0 || height <= 0) {
        return false;
    }

    wil::com_ptr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        return false;
    }

    wil::com_ptr<IInspectable> inspDevice;
    if (FAILED(::CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.get(), &inspDevice)) || !inspDevice) {
        return false;
    }
    wil::com_ptr<IDirect3DDevice> winrtD3dDevice;
    if (FAILED(inspDevice->QueryInterface(IID_PPV_ARGS(&winrtD3dDevice)))) {
        return false;
    }

    HSTRING_HEADER itemClassHdr{};
    HSTRING itemClassStr = nullptr;
    const wchar_t* kItemClass = RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem;
    if (FAILED(::WindowsCreateStringReference(
            kItemClass, static_cast<UINT32>(std::wcslen(kItemClass)), &itemClassHdr, &itemClassStr))) {
        return false;
    }

    wil::com_ptr<IGraphicsCaptureItemInterop> itemInterop;
    HRESULT hr = ::RoGetActivationFactory(itemClassStr, IID_PPV_ARGS(&itemInterop));
    if (FAILED(hr) || !itemInterop) {
        st::domain::log_warn("capture", "wgc_item_factory_failed",
                             "RoGetActivationFactory(GraphicsCaptureItem) failed: " + FormatHrHex(hr));
        return false;
    }

    wil::com_ptr<IGraphicsCaptureItem> item;
    hr = itemInterop->CreateForMonitor(hMon, IID_PPV_ARGS(&item));
    if (FAILED(hr) || !item) {
        st::domain::log_warn("capture", "wgc_create_for_monitor_failed",
                             "CreateForMonitor failed: " + FormatHrHex(hr));
        return false;
    }

    HSTRING_HEADER poolClassHdr{};
    HSTRING poolClassStr = nullptr;
    const wchar_t* kPoolClass = RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool;
    if (FAILED(::WindowsCreateStringReference(
            kPoolClass, static_cast<UINT32>(std::wcslen(kPoolClass)), &poolClassHdr, &poolClassStr))) {
        return false;
    }

    wil::com_ptr<IDirect3D11CaptureFramePoolStatics2> poolStatics;
    hr = ::RoGetActivationFactory(poolClassStr, IID_PPV_ARGS(&poolStatics));
    if (FAILED(hr) || !poolStatics) {
        st::domain::log_warn("capture", "wgc_pool_factory_failed",
                             "RoGetActivationFactory(FramePool) failed: " + FormatHrHex(hr));
        return false;
    }

    SizeInt32 itemSize{width, height};
    wil::com_ptr<IDirect3D11CaptureFramePool> framePool;
    hr = poolStatics->CreateFreeThreaded(
        winrtD3dDevice.get(), DirectXPixelFormat_B8G8R8A8UIntNormalized, 1, itemSize, &framePool);
    if (FAILED(hr) || !framePool) {
        st::domain::log_warn("capture", "wgc_create_pool_failed",
                             "CreateFreeThreaded failed: " + FormatHrHex(hr));
        return false;
    }

    wil::com_ptr<IGraphicsCaptureSession> session;
    hr = framePool->CreateCaptureSession(item.get(), &session);
    if (FAILED(hr) || !session) {
        st::domain::log_warn("capture", "wgc_create_session_failed",
                             "CreateCaptureSession failed: " + FormatHrHex(hr));
        return false;
    }

    wil::com_ptr<IGraphicsCaptureSession2> session2;
    if (SUCCEEDED(session->QueryInterface(IID_PPV_ARGS(&session2))) && session2) {
        session2->put_IsCursorCaptureEnabled(FALSE);
    }
    wil::com_ptr<IGraphicsCaptureSession3> session3;
    if (SUCCEEDED(session->QueryInterface(IID_PPV_ARGS(&session3))) && session3) {
        RequestBorderlessCaptureAccessOnce();
        session3->put_IsBorderRequired(FALSE);
    }

    auto frameArrivedEvt = std::make_shared<SharedManualEvent>();
    if (!frameArrivedEvt->get()) {
        return false;
    }
    auto frameHandler = Make<FrameArrivedEventHandler>(frameArrivedEvt);
    EventRegistrationToken token{};
    hr = framePool->add_FrameArrived(frameHandler.Get(), &token);
    if (FAILED(hr)) {
        st::domain::log_warn("capture", "wgc_add_frame_arrived_failed",
                             "add_FrameArrived failed: " + FormatHrHex(hr));
        return false;
    }

    hr = session->StartCapture();
    if (FAILED(hr)) {
        framePool->remove_FrameArrived(token);
        st::domain::log_warn("capture", "wgc_start_capture_failed",
                             "StartCapture failed: " + FormatHrHex(hr));
        return false;
    }

    const DWORD waitRes =
        ::WaitForSingleObject(frameArrivedEvt->get(), CaptureService::kFirstFrameTimeoutMs);
    framePool->remove_FrameArrived(token);
    if (waitRes != WAIT_OBJECT_0) {
        st::domain::log_warn("capture", "wgc_first_frame_timeout",
                             "WGC first frame wait result=" + std::to_string(waitRes));
    }

    bool ok = false;
    if (waitRes == WAIT_OBJECT_0) {
        wil::com_ptr<IDirect3D11CaptureFrame> frame;
        if (SUCCEEDED(framePool->TryGetNextFrame(&frame)) && frame) {
            wil::com_ptr<IDirect3DSurface> surface;
            if (SUCCEEDED(frame->get_Surface(&surface)) && surface) {
                wil::com_ptr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>
                    access;
                if (SUCCEEDED(surface->QueryInterface(IID_PPV_ARGS(&access))) && access) {
                    wil::com_ptr<ID3D11Texture2D> srcTex;
                    if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&srcTex))) && srcTex) {
                        D3D11_TEXTURE2D_DESC desc{};
                        srcTex->GetDesc(&desc);
                        desc.Usage = D3D11_USAGE_DEFAULT;
                        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                        desc.CPUAccessFlags = 0;
                        desc.MiscFlags = 0;

                        if (SUCCEEDED(d3dDevice->CreateTexture2D(&desc, nullptr, &outTex)) &&
                            outTex) {
                            std::lock_guard ctxLock(ctxMutex);
                            wil::com_ptr<ID3D11DeviceContext> ctx;
                            d3dDevice->GetImmediateContext(&ctx);
                            if (ctx) {
                                ctx->CopyResource(outTex.get(), srcTex.get());
                                ok = true;
                            }
                        }
                    }
                }
            }
        }
    }

    wil::com_ptr<ABI::Windows::Foundation::IClosable> closableSession;
    if (SUCCEEDED(session->QueryInterface(IID_PPV_ARGS(&closableSession))) && closableSession) {
        closableSession->Close();
    }
    wil::com_ptr<ABI::Windows::Foundation::IClosable> closablePool;
    if (SUCCEEDED(framePool->QueryInterface(IID_PPV_ARGS(&closablePool))) && closablePool) {
        closablePool->Close();
    }

    return ok;
}

bool CaptureMonitorBitBlt(ID3D11Device* d3dDevice, const RECT& monRect,
                          wil::com_ptr<ID3D11Texture2D>& outTex) {
    if (!d3dDevice) {
        return false;
    }
    const int width = monRect.right - monRect.left;
    const int height = monRect.bottom - monRect.top;
    if (width <= 0 || height <= 0) {
        return false;
    }

    HDC screenDc = ::GetDC(nullptr);
    if (!screenDc) {
        return false;
    }
    HDC memDc = ::CreateCompatibleDC(screenDc);
    if (!memDc) {
        ::ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;  // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = ::CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) ::DeleteObject(dib);
        ::DeleteDC(memDc);
        ::ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ oldObj = ::SelectObject(memDc, dib);
    const BOOL bltOk = ::BitBlt(memDc, 0, 0, width, height, screenDc, monRect.left, monRect.top,
                                SRCCOPY | CAPTUREBLT);
    ::SelectObject(memDc, oldObj);

    bool ok = false;
    if (bltOk) {
        // Ensure alpha channel is 255 for premultiplied/opaque DComp presentation
        auto* px = static_cast<std::uint8_t*>(bits);
        const std::size_t totalBytes = static_cast<std::size_t>(width) * height * 4;
        for (std::size_t i = 3; i < totalBytes; i += 4) {
            px[i] = 0xFF;
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(width);
        desc.Height = static_cast<UINT>(height);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA initData{};
        initData.pSysMem = bits;
        initData.SysMemPitch = static_cast<UINT>(width * 4);
        ok = SUCCEEDED(d3dDevice->CreateTexture2D(&desc, &initData, &outTex)) && outTex;
    }

    ::DeleteObject(dib);
    ::DeleteDC(memDc);
    ::ReleaseDC(nullptr, screenDc);
    return ok;
}

}  // namespace

std::vector<CapturedMonitorFrame> CaptureService::CaptureAllMonitors(
    ID3D11Device* d3dDevice, std::size_t* outUnavailableMonitors) {
    if (outUnavailableMonitors) {
        *outUnavailableMonitors = 0;
    }
    std::vector<CapturedMonitorFrame> result;
    if (!d3dDevice) {
        return result;
    }

    wil::com_ptr<ID3D10Multithread> mt;
    if (SUCCEEDED(d3dDevice->QueryInterface(IID_PPV_ARGS(&mt))) && mt) {
        (void)mt->SetMultithreadProtected(TRUE);
    }

    std::vector<HMONITOR> monitors;
    ::EnumDisplayMonitors(nullptr, nullptr, &EnumMonitorProc, reinterpret_cast<LPARAM>(&monitors));
    if (monitors.empty()) {
        return result;
    }

    std::mutex ctxMutex;
    auto captureOne = [&](HMONITOR hMon) -> std::optional<CapturedMonitorFrame> {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!::GetMonitorInfoW(hMon, &mi)) {
            return std::nullopt;
        }

        UINT dpiX = 96;
        UINT dpiY = 96;
        ::GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);

        CapturedMonitorFrame frame;
        frame.monitor = hMon;
        frame.monitorRectPx = mi.rcMonitor;
        frame.widthPx = static_cast<UINT>(mi.rcMonitor.right - mi.rcMonitor.left);
        frame.heightPx = static_cast<UINT>(mi.rcMonitor.bottom - mi.rcMonitor.top);
        frame.dpi = dpiX ? dpiX : 96;

        if (TryCaptureMonitorWgc(d3dDevice, hMon, mi.rcMonitor, ctxMutex, frame.gpuTexture)) {
            frame.usedWgc = true;
            return frame;
        }
        if (CaptureMonitorBitBlt(d3dDevice, mi.rcMonitor, frame.gpuTexture)) {
            frame.usedWgc = false;
            st::domain::log_info("capture", "bitblt_fallback",
                                 "Captured monitor via BitBlt fallback (" +
                                     std::to_string(frame.widthPx) + "x" +
                                     std::to_string(frame.heightPx) + ")");
            return frame;
        }
        st::domain::log_error("capture", "monitor_capture_failed",
                              "Both WGC and BitBlt failed for monitor");
        return std::nullopt;
    };

    if (monitors.size() == 1) {
        if (auto f = captureOne(monitors[0]); f.has_value()) {
            result.push_back(std::move(*f));
        }
    } else {
        std::vector<std::future<std::optional<CapturedMonitorFrame>>> futures;
        futures.reserve(monitors.size());
        for (HMONITOR hMon : monitors) {
            futures.push_back(std::async(std::launch::async, [&, hMon]() {
                return captureOne(hMon);
            }));
        }
        for (auto& fut : futures) {
            if (auto f = fut.get(); f.has_value()) {
                result.push_back(std::move(*f));
            }
        }
    }

    const std::size_t unavailable =
        monitors.size() > result.size() ? (monitors.size() - result.size()) : 0;
    if (outUnavailableMonitors) {
        *outUnavailableMonitors = unavailable;
    }

    st::domain::log_debug("capture", "capture_all_done",
                          "Captured " + std::to_string(result.size()) + "/" +
                              std::to_string(monitors.size()) + " monitor(s)");
    return result;
}

bool CaptureService::CropToBgra8(ID3D11Device* d3dDevice,
                                 const std::vector<CapturedMonitorFrame>& frames,
                                 RECT cropRectVirtualPx,
                                 std::uint32_t& outWidth,
                                 std::uint32_t& outHeight,
                                 std::uint32_t& outStrideBytes,
                                 std::vector<std::uint8_t>& outPixels) {
    outWidth = 0;
    outHeight = 0;
    outStrideBytes = 0;
    outPixels.clear();

    if (!d3dDevice || frames.empty()) {
        return false;
    }

    const LONG cropW = cropRectVirtualPx.right - cropRectVirtualPx.left;
    const LONG cropH = cropRectVirtualPx.bottom - cropRectVirtualPx.top;
    if (cropW <= 0 || cropH <= 0) {
        return false;
    }
    const auto widthU = static_cast<std::uint32_t>(cropW);
    const auto heightU = static_cast<std::uint32_t>(cropH);
    if (!st::adapters::ocr::ipc::is_region_within_ocr_budget(widthU, heightU)) {
        st::domain::log_warn("capture", "crop_budget_exceeded",
                             "Selected region exceeds 64 MiB OCR budget: " +
                                 std::to_string(widthU) + "x" + std::to_string(heightU));
        return false;
    }

    outWidth = widthU;
    outHeight = heightU;
    outStrideBytes = outWidth * 4;
    outPixels.assign(static_cast<std::size_t>(outHeight) * outStrideBytes, 0);

    wil::com_ptr<ID3D11DeviceContext> ctx;
    d3dDevice->GetImmediateContext(&ctx);
    if (!ctx) {
        return false;
    }

    bool anyCopied = false;
    for (const auto& f : frames) {
        if (!f.gpuTexture) {
            continue;
        }
        RECT inter{};
        if (!::IntersectRect(&inter, &cropRectVirtualPx, &f.monitorRectPx)) {
            continue;
        }

        const UINT iw = static_cast<UINT>(inter.right - inter.left);
        const UINT ih = static_cast<UINT>(inter.bottom - inter.top);
        if (iw == 0 || ih == 0) {
            continue;
        }

        D3D11_TEXTURE2D_DESC stDesc{};
        stDesc.Width = iw;
        stDesc.Height = ih;
        stDesc.MipLevels = 1;
        stDesc.ArraySize = 1;
        stDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        stDesc.SampleDesc.Count = 1;
        stDesc.Usage = D3D11_USAGE_STAGING;
        stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        wil::com_ptr<ID3D11Texture2D> staging;
        if (FAILED(d3dDevice->CreateTexture2D(&stDesc, nullptr, &staging)) || !staging) {
            continue;
        }

        D3D11_BOX srcBox{};
        srcBox.left = static_cast<UINT>(inter.left - f.monitorRectPx.left);
        srcBox.top = static_cast<UINT>(inter.top - f.monitorRectPx.top);
        srcBox.front = 0;
        srcBox.right = srcBox.left + iw;
        srcBox.bottom = srcBox.top + ih;
        srcBox.back = 1;

        ctx->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, f.gpuTexture.get(), 0, &srcBox);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            const UINT dstX = static_cast<UINT>(inter.left - cropRectVirtualPx.left);
            const UINT dstY = static_cast<UINT>(inter.top - cropRectVirtualPx.top);
            const auto* srcBytes = static_cast<const std::uint8_t*>(mapped.pData);
            for (UINT row = 0; row < ih; ++row) {
                std::memcpy(
                    outPixels.data() + static_cast<std::size_t>(dstY + row) * outStrideBytes +
                        static_cast<std::size_t>(dstX) * 4,
                    srcBytes + static_cast<std::size_t>(row) * mapped.RowPitch,
                    static_cast<std::size_t>(iw) * 4);
            }
            ctx->Unmap(staging.get(), 0);
            anyCopied = true;
        }
    }

    if (!anyCopied) {
        st::domain::log_error("capture", "crop_failed",
                              "CropToBgra8 failed to copy any monitor region");
    }
    return anyCopied;
}

}  // namespace st::platform::windows
