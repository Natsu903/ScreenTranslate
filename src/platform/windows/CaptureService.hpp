#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <wil/com.h>

#include <cstdint>
#include <vector>

namespace st::platform::windows {

struct CapturedMonitorFrame {
    HMONITOR monitor{nullptr};
    RECT monitorRectPx{};  // Physical pixel rect in virtual desktop coordinates
    UINT widthPx{0};
    UINT heightPx{0};
    UINT dpi{96};
    bool usedWgc{false};
    wil::com_ptr<ID3D11Texture2D> gpuTexture;  // BGRA8 GPU texture (zero-copy WGC or BitBlt upload)
};

/// Captures a frozen static frame per active monitor using Windows.Graphics.Capture
/// (zero-copy GPU texture, IsCursorCaptureEnabled=false, IsBorderRequired=false, 800ms timeout)
/// with conditional single-frame BitBlt fallback (§8.1).
class CaptureService {
public:
    static constexpr DWORD kFirstFrameTimeoutMs = 800;

    /// Captures all active monitors into GPU textures owned by `d3dDevice`.
    /// Never displays any overlay; returns empty vector if capture failed/denied.
    static std::vector<CapturedMonitorFrame> CaptureAllMonitors(
        ID3D11Device* d3dDevice,
        std::size_t* outUnavailableMonitors = nullptr);

    /// Crops `cropRectVirtualPx` across the captured monitor textures on the GPU
    /// (CopySubresourceRegion) and maps ONLY the cropped pixels into a BGRA8 buffer
    /// ready for OCR shared memory (§8.1 #6).
    static bool CropToBgra8(ID3D11Device* d3dDevice,
                            const std::vector<CapturedMonitorFrame>& frames,
                            RECT cropRectVirtualPx,
                            std::uint32_t& outWidth,
                            std::uint32_t& outHeight,
                            std::uint32_t& outStrideBytes,
                            std::vector<std::uint8_t>& outPixels);
};

}  // namespace st::platform::windows
