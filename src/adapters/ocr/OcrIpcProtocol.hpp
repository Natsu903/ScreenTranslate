#pragma once

#include "domain/error.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace st::adapters::ocr::ipc {

inline constexpr uint32_t kShmMagic = 0x52434F53u;  // 'SOCR'
inline constexpr uint32_t kShmVersion = 1u;
inline constexpr uint32_t kPixelFormatBgra8 = 1u;
inline constexpr uint32_t kMaxImageDim = 16384u;
inline constexpr size_t kMaxShmBytes = 64ull * 1024ull * 1024ull;
inline constexpr uint32_t kMaxPipeMessageBytes = 4u * 1024u * 1024u;
inline constexpr float kDefaultLowConfidenceThreshold = 0.70f;

#pragma pack(push, 1)
struct ShmHeader {
    uint32_t magic{kShmMagic};
    uint32_t version{kShmVersion};
    uint32_t width{0};
    uint32_t height{0};
    uint32_t strideBytes{0};
    uint32_t pixelFormat{kPixelFormatBgra8};
    uint64_t generation{0};
};
#pragma pack(pop)

static_assert(sizeof(ShmHeader) == 32, "ShmHeader must be 32 bytes");

[[nodiscard]] constexpr bool is_region_within_ocr_budget(uint32_t width, uint32_t height) noexcept {
    if (width < 8u || height < 8u || width > kMaxImageDim || height > kMaxImageDim) {
        return false;
    }
    const uint64_t pixelBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4ull;
    return pixelBytes <= (kMaxShmBytes - sizeof(ShmHeader));
}

struct OcrBox {
    float x{0.0f};
    float y{0.0f};
    float w{0.0f};
    float h{0.0f};
};

struct OcrLine {
    std::string text;
    OcrBox box;
    float confidence{0.0f};
    bool lowConfidence{false};
};

struct PingRequest {};

struct RecognizeRequest {
    uint64_t generation{0};
    std::string shmName;
    uint32_t width{0};
    uint32_t height{0};
    uint32_t strideBytes{0};
};

struct ShutdownRequest {};

using IpcRequest = std::variant<PingRequest, RecognizeRequest, ShutdownRequest>;

struct PongResponse {
    std::string model;
    uint64_t initMs{0};
};

struct TextDetectedResponse {
    uint64_t generation{0};
    uint32_t boxCount{0};
};

struct RecognizedResponse {
    uint64_t generation{0};
    std::vector<OcrLine> lines;
    uint64_t elapsedMs{0};
};

struct ErrorResponse {
    uint64_t generation{0};
    std::string code;
    std::string message;
};

using IpcResponse = std::variant<PongResponse, TextDetectedResponse, RecognizedResponse, ErrorResponse>;

[[nodiscard]] std::string make_pipe_name(uint32_t pid, uint64_t seq);
[[nodiscard]] std::string make_shm_name(uint32_t pid, uint64_t seq);

[[nodiscard]] bool validate_shm_header(
    const ShmHeader& hdr,
    size_t mappedBytes,
    uint32_t expectedWidth,
    uint32_t expectedHeight,
    uint32_t expectedStride,
    uint64_t expectedGeneration,
    std::string& outError) noexcept;

[[nodiscard]] std::string serialize_request(const IpcRequest& req);
[[nodiscard]] domain::Outcome<IpcRequest> parse_request(std::string_view jsonText);

[[nodiscard]] std::string serialize_response(const IpcResponse& resp);
[[nodiscard]] domain::Outcome<IpcResponse> parse_response(std::string_view jsonText);

}  // namespace st::adapters::ocr::ipc
