#include "adapters/ocr/OcrIpcProtocol.hpp"

#include <gtest/gtest.h>

namespace st::adapters::ocr::ipc {
namespace {

TEST(OcrIpcProtocolTests, ValidatesShmHeaderAndRejectsOverflow) {
    ShmHeader hdr;
    hdr.width = 640;
    hdr.height = 480;
    hdr.strideBytes = 640 * 4;
    hdr.generation = 42;

    std::string err;
    const size_t exactBytes = sizeof(ShmHeader) + static_cast<size_t>(hdr.height) * hdr.strideBytes;
    EXPECT_TRUE(validate_shm_header(hdr, exactBytes, 640, 480, 640 * 4, 42, err)) << err;

    // Truncated mapping
    EXPECT_FALSE(validate_shm_header(hdr, exactBytes - 1, 640, 480, 640 * 4, 42, err));

    // Bad magic
    ShmHeader badMagic = hdr;
    badMagic.magic = 0x12345678u;
    EXPECT_FALSE(validate_shm_header(badMagic, exactBytes, 640, 480, 640 * 4, 42, err));

    // Generation mismatch
    EXPECT_FALSE(validate_shm_header(hdr, exactBytes, 640, 480, 640 * 4, 43, err));

    // Stride smaller than width * 4
    ShmHeader badStride = hdr;
    badStride.strideBytes = 640 * 4 - 4;
    EXPECT_FALSE(validate_shm_header(badStride, exactBytes, 640, 480, badStride.strideBytes, 42, err));

    // Exceeds 64 MiB cap
    ShmHeader huge = hdr;
    huge.width = 8192;
    huge.height = 4096;
    huge.strideBytes = 8192 * 4;
    EXPECT_FALSE(validate_shm_header(huge, kMaxShmBytes * 2, 8192, 4096, 8192 * 4, 42, err));
}

TEST(OcrIpcProtocolTests, JsonRoundTrip) {
    const auto reqJson = serialize_request(RecognizeRequest{
        .generation = 7,
        .shmName = R"(Local\ScreenTranslate_OcrShm_100_1)",
        .width = 800,
        .height = 600,
        .strideBytes = 3200,
    });
    const auto reqParsed = parse_request(reqJson);
    ASSERT_TRUE(reqParsed.has_value());
    ASSERT_TRUE(std::holds_alternative<RecognizeRequest>(reqParsed.value()));
    const auto& r = std::get<RecognizeRequest>(reqParsed.value());
    EXPECT_EQ(r.generation, 7u);
    EXPECT_EQ(r.width, 800u);
    EXPECT_EQ(r.height, 600u);
    EXPECT_EQ(r.strideBytes, 3200u);

    const auto tdJson = serialize_response(TextDetectedResponse{.generation = 7, .boxCount = 3});
    const auto tdParsed = parse_response(tdJson);
    ASSERT_TRUE(tdParsed.has_value());
    ASSERT_TRUE(std::holds_alternative<TextDetectedResponse>(tdParsed.value()));
    EXPECT_EQ(std::get<TextDetectedResponse>(tdParsed.value()).boxCount, 3u);

    const auto recJson = serialize_response(RecognizedResponse{
        .generation = 7,
        .lines = {OcrLine{.text = "Hello 世界", .box = {10.0f, 20.0f, 100.0f, 24.0f}, .confidence = 0.94f, .lowConfidence = false}},
        .elapsedMs = 45,
    });
    const auto recParsed = parse_response(recJson);
    ASSERT_TRUE(recParsed.has_value());
    ASSERT_TRUE(std::holds_alternative<RecognizedResponse>(recParsed.value()));
    const auto& rr = std::get<RecognizedResponse>(recParsed.value());
    ASSERT_EQ(rr.lines.size(), 1u);
    EXPECT_EQ(rr.lines[0].text, "Hello 世界");
    EXPECT_NEAR(rr.lines[0].confidence, 0.94f, 1e-4f);
    EXPECT_FALSE(rr.lines[0].lowConfidence);
}

TEST(OcrIpcProtocolTests, B11_IsRegionWithinOcrBudget) {
    EXPECT_FALSE(is_region_within_ocr_budget(7u, 100u));
    EXPECT_FALSE(is_region_within_ocr_budget(100u, 7u));
    EXPECT_TRUE(is_region_within_ocr_budget(8u, 8u));
    // 4096 x 4096 x 4 = 67,108,864 bytes > kMaxShmBytes - sizeof(ShmHeader)
    EXPECT_FALSE(is_region_within_ocr_budget(4096u, 4096u));
    // 7680 x 4320 x 4 >> 64 MiB
    EXPECT_FALSE(is_region_within_ocr_budget(7680u, 4320u));
    // Exact boundary check: (kMaxShmBytes - sizeof(ShmHeader)) / 4 pixels
    constexpr uint32_t kWidth = 4096u;
    constexpr uint32_t kExactFitHeight =
        static_cast<uint32_t>(((kMaxShmBytes - sizeof(ShmHeader)) / 4ull) / kWidth);
    EXPECT_TRUE(is_region_within_ocr_budget(kWidth, kExactFitHeight));
    EXPECT_FALSE(is_region_within_ocr_budget(kWidth, kExactFitHeight + 1u));
}

}  // namespace
}  // namespace st::adapters::ocr::ipc
