#include "adapters/ocr/OcrEngine.hpp"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <numeric>
#include <queue>
#include <sstream>

namespace st::adapters::ocr {

namespace {

struct Point2f {
    float x{0.0f};
    float y{0.0f};
};

struct QuadBox {
    std::array<Point2f, 4> pts;  // TL, TR, BR, BL
    float score{0.0f};
    float xMin{0.0f};
    float yMin{0.0f};
    float xMax{0.0f};
    float yMax{0.0f};
};

domain::DomainError make_ocr_error(domain::ErrorCode code, std::string msg, bool retryable = false) {
    return domain::DomainError{
        .code = code,
        .stage = "ocr_engine",
        .retryable = retryable,
        .safeMessage = std::move(msg),
    };
}

float dist_pt(Point2f a, Point2f b) noexcept {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

float cross_pt(Point2f o, Point2f a, Point2f b) noexcept {
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

std::vector<Point2f> convex_hull(std::vector<Point2f> pts) {
    if (pts.size() <= 3) return pts;
    std::sort(pts.begin(), pts.end(), [](Point2f a, Point2f b) {
        return a.x < b.x || (a.x == b.x && a.y < b.y);
    });
    pts.erase(std::unique(pts.begin(), pts.end(), [](Point2f a, Point2f b) {
                  return a.x == b.x && a.y == b.y;
              }),
              pts.end());
    if (pts.size() <= 2) return pts;

    std::vector<Point2f> hull;
    hull.reserve(pts.size() * 2);
    for (const auto& p : pts) {
        while (hull.size() >= 2 && cross_pt(hull[hull.size() - 2], hull.back(), p) <= 0.0f) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    const size_t lowerSize = hull.size() + 1;
    for (size_t i = pts.size(); i-- > 0;) {
        const auto& p = pts[i];
        while (hull.size() >= lowerSize && cross_pt(hull[hull.size() - 2], hull.back(), p) <= 0.0f) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    hull.pop_back();
    return hull;
}

// Minimum-area bounding rectangle from convex hull, ordered TL, TR, BR, BL.
std::array<Point2f, 4> min_area_rect(const std::vector<Point2f>& hull) {
    if (hull.empty()) return {};
    if (hull.size() == 1) {
        const auto p = hull[0];
        return {p, {p.x + 1.0f, p.y}, {p.x + 1.0f, p.y + 1.0f}, {p.x, p.y + 1.0f}};
    }
    if (hull.size() == 2) {
        float minX = std::min(hull[0].x, hull[1].x);
        float maxX = std::max(hull[0].x, hull[1].x) + 1.0f;
        float minY = std::min(hull[0].y, hull[1].y);
        float maxY = std::max(hull[0].y, hull[1].y) + 1.0f;
        return {Point2f{minX, minY}, Point2f{maxX, minY}, Point2f{maxX, maxY}, Point2f{minX, maxY}};
    }

    float bestArea = 1e30f;
    std::array<Point2f, 4> bestQuad{};

    const size_t n = hull.size();
    for (size_t i = 0; i < n; ++i) {
        const Point2f p0 = hull[i];
        const Point2f p1 = hull[(i + 1) % n];
        const float edgeLen = dist_pt(p0, p1);
        if (edgeLen < 1e-4f) continue;

        const float ux = (p1.x - p0.x) / edgeLen;
        const float uy = (p1.y - p0.y) / edgeLen;
        const float vx = -uy;
        const float vy = ux;

        float minU = 1e30f, maxU = -1e30f;
        float minV = 1e30f, maxV = -1e30f;
        for (const auto& q : hull) {
            const float dx = q.x - p0.x;
            const float dy = q.y - p0.y;
            const float u = dx * ux + dy * uy;
            const float v = dx * vx + dy * vy;
            minU = std::min(minU, u);
            maxU = std::max(maxU, u);
            minV = std::min(minV, v);
            maxV = std::max(maxV, v);
        }

        const float area = (maxU - minU) * (maxV - minV);
        if (area < bestArea) {
            bestArea = area;
            auto to_world = [&](float u, float v) -> Point2f {
                return {p0.x + u * ux + v * vx, p0.y + u * uy + v * vy};
            };
            bestQuad = {
                to_world(minU, minV),
                to_world(maxU, minV),
                to_world(maxU, maxV),
                to_world(minU, maxV),
            };
        }
    }

    // Order vertices as TL, TR, BR, BL
    std::array<Point2f, 4> sorted = bestQuad;
    std::sort(sorted.begin(), sorted.end(), [](Point2f a, Point2f b) { return a.x < b.x; });
    Point2f tl = sorted[0].y < sorted[1].y ? sorted[0] : sorted[1];
    Point2f bl = sorted[0].y < sorted[1].y ? sorted[1] : sorted[0];
    Point2f tr = sorted[2].y < sorted[3].y ? sorted[2] : sorted[3];
    Point2f br = sorted[2].y < sorted[3].y ? sorted[3] : sorted[2];
    return {tl, tr, br, bl};
}

std::array<Point2f, 4> unclip_quad(const std::array<Point2f, 4>& quad, float unclipRatio) noexcept {
    const float w = 0.5f * (dist_pt(quad[0], quad[1]) + dist_pt(quad[3], quad[2]));
    const float h = 0.5f * (dist_pt(quad[0], quad[3]) + dist_pt(quad[1], quad[2]));
    const float area = w * h;
    const float perim = 2.0f * (w + h);
    if (perim < 1e-4f || area < 1e-4f) return quad;

    const float expand = area * unclipRatio / perim;
    Point2f center{
        0.25f * (quad[0].x + quad[1].x + quad[2].x + quad[3].x),
        0.25f * (quad[0].y + quad[1].y + quad[2].y + quad[3].y),
    };

    // Expand along unit normals of adjacent edges or radial from center
    std::array<Point2f, 4> out{};
    for (size_t i = 0; i < 4; ++i) {
        const Point2f prev = quad[(i + 3) % 4];
        const Point2f curr = quad[i];
        const Point2f next = quad[(i + 1) % 4];
        const float l1 = std::max(1e-4f, dist_pt(curr, prev));
        const float l2 = std::max(1e-4f, dist_pt(curr, next));
        // Outward direction away from center along both edges
        float dx = (curr.x - prev.x) / l1 + (curr.x - next.x) / l2;
        float dy = (curr.y - prev.y) / l1 + (curr.y - next.y) / l2;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len > 1e-4f) {
            dx /= len;
            dy /= len;
            // Ensure outward relative to center
            if (dx * (curr.x - center.x) + dy * (curr.y - center.y) < 0.0f) {
                dx = -dx;
                dy = -dy;
            }
            out[i] = {curr.x + dx * expand * 1.41421356f, curr.y + dy * expand * 1.41421356f};
        } else {
            out[i] = curr;
        }
    }
    return out;
}

struct CropImage {
    uint32_t width{0};
    uint32_t height{0};
    std::vector<uint8_t> bgr;  // 3 bytes per pixel
    QuadBox box;
};

CropImage warp_crop_bgra(
    const uint8_t* bgra,
    uint32_t imgW,
    uint32_t imgH,
    uint32_t strideBytes,
    const QuadBox& box) {
    const float topW = dist_pt(box.pts[0], box.pts[1]);
    const float botW = dist_pt(box.pts[3], box.pts[2]);
    const float leftH = dist_pt(box.pts[0], box.pts[3]);
    const float rightH = dist_pt(box.pts[1], box.pts[2]);

    uint32_t dstW = static_cast<uint32_t>(std::max(4.0f, std::round(std::max(topW, botW))));
    uint32_t dstH = static_cast<uint32_t>(std::max(4.0f, std::round(std::max(leftH, rightH))));

    std::array<Point2f, 4> pts = box.pts;
    // Rotate 90 degrees CCW if vertical text block
    if (dstH > dstW * 3 / 2) {
        std::swap(dstW, dstH);
        pts = {box.pts[1], box.pts[2], box.pts[3], box.pts[0]};
    }

    CropImage out;
    out.width = dstW;
    out.height = dstH;
    out.box = box;
    out.bgr.resize(static_cast<size_t>(dstW) * dstH * 3);

    const float invW = 1.0f / static_cast<float>(dstW);
    const float invH = 1.0f / static_cast<float>(dstH);

    for (uint32_t y = 0; y < dstH; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) * invH;
        const float oneMinusV = 1.0f - v;
        for (uint32_t x = 0; x < dstW; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) * invW;
            const float oneMinusU = 1.0f - u;

            const float sx = oneMinusU * oneMinusV * pts[0].x +
                             u * oneMinusV * pts[1].x +
                             u * v * pts[2].x +
                             oneMinusU * v * pts[3].x;
            const float sy = oneMinusU * oneMinusV * pts[0].y +
                             u * oneMinusV * pts[1].y +
                             u * v * pts[2].y +
                             oneMinusU * v * pts[3].y;

            const float cx = std::clamp(sx, 0.0f, static_cast<float>(imgW - 1));
            const float cy = std::clamp(sy, 0.0f, static_cast<float>(imgH - 1));

            const uint32_t x0 = static_cast<uint32_t>(cx);
            const uint32_t y0 = static_cast<uint32_t>(cy);
            const uint32_t x1 = std::min(x0 + 1, imgW - 1);
            const uint32_t y1 = std::min(y0 + 1, imgH - 1);
            const float fx = cx - static_cast<float>(x0);
            const float fy = cy - static_cast<float>(y0);

            const uint8_t* p00 = bgra + static_cast<size_t>(y0) * strideBytes + static_cast<size_t>(x0) * 4;
            const uint8_t* p10 = bgra + static_cast<size_t>(y0) * strideBytes + static_cast<size_t>(x1) * 4;
            const uint8_t* p01 = bgra + static_cast<size_t>(y1) * strideBytes + static_cast<size_t>(x0) * 4;
            const uint8_t* p11 = bgra + static_cast<size_t>(y1) * strideBytes + static_cast<size_t>(x1) * 4;

            const float w00 = (1.0f - fx) * (1.0f - fy);
            const float w10 = fx * (1.0f - fy);
            const float w01 = (1.0f - fx) * fy;
            const float w11 = fx * fy;

            uint8_t* dst = out.bgr.data() + (static_cast<size_t>(y) * dstW + x) * 3;
            for (int c = 0; c < 3; ++c) {
                const float val = w00 * p00[c] + w10 * p10[c] + w01 * p01[c] + w11 * p11[c];
                dst[c] = static_cast<uint8_t>(std::clamp(std::round(val), 0.0f, 255.0f));
            }
        }
    }
    return out;
}

void sort_reading_order(std::vector<ipc::OcrLine>& lines) {
    if (lines.size() <= 1) return;

    // Check for clear multi-column layout: sort by x, see if there is a clean vertical gap
    // separating two non-trivial groups of lines.
    auto sort_single_column = [](std::vector<ipc::OcrLine>& col) {
        if (col.size() <= 1) return;
        std::sort(col.begin(), col.end(), [](const ipc::OcrLine& a, const ipc::OcrLine& b) {
            const float cyA = a.box.y + 0.5f * a.box.h;
            const float cyB = b.box.y + 0.5f * b.box.h;
            return cyA < cyB;
        });

        // Cluster into horizontal lines by Y-center overlap
        std::vector<std::vector<ipc::OcrLine>> rows;
        for (auto& l : col) {
            const float cy = l.box.y + 0.5f * l.box.h;
            bool placed = false;
            if (!rows.empty()) {
                auto& lastRow = rows.back();
                float rowCy = 0.0f;
                float minH = 1e9f;
                for (const auto& r : lastRow) {
                    rowCy += r.box.y + 0.5f * r.box.h;
                    minH = std::min(minH, r.box.h);
                }
                rowCy /= static_cast<float>(lastRow.size());
                const float tol = 0.5f * std::min(minH, l.box.h);
                if (std::abs(cy - rowCy) <= std::max(4.0f, tol)) {
                    lastRow.push_back(std::move(l));
                    placed = true;
                }
            }
            if (!placed) {
                rows.push_back({std::move(l)});
            }
        }

        col.clear();
        for (auto& row : rows) {
            std::sort(row.begin(), row.end(), [](const ipc::OcrLine& a, const ipc::OcrLine& b) {
                return a.box.x < b.box.x;
            });
            for (auto& item : row) {
                col.push_back(std::move(item));
            }
        }
    };

    // Detect clear column split (no box spans across split X, >= 2 boxes on each side)
    if (lines.size() >= 4) {
        std::vector<float> rightEdges;
        rightEdges.reserve(lines.size());
        for (const auto& l : lines) {
            rightEdges.push_back(l.box.x + l.box.w);
        }
        std::sort(rightEdges.begin(), rightEdges.end());
        float bestSplitX = -1.0f;
        float bestGap = 0.0f;
        for (size_t i = 0; i + 1 < rightEdges.size(); ++i) {
            const float splitX = rightEdges[i] + 1.0f;
            size_t leftCount = 0;
            size_t rightCount = 0;
            bool crosses = false;
            float minRightX = 1e9f;
            for (const auto& l : lines) {
                if (l.box.x + l.box.w <= splitX) {
                    ++leftCount;
                } else if (l.box.x >= splitX) {
                    ++rightCount;
                    minRightX = std::min(minRightX, l.box.x);
                } else {
                    crosses = true;
                    break;
                }
            }
            if (!crosses && leftCount >= 2 && rightCount >= 2) {
                const float gap = minRightX - rightEdges[i];
                if (gap > bestGap && gap > 24.0f) {
                    bestGap = gap;
                    bestSplitX = splitX;
                }
            }
        }

        if (bestSplitX > 0.0f) {
            std::vector<ipc::OcrLine> leftCol;
            std::vector<ipc::OcrLine> rightCol;
            for (auto& l : lines) {
                if (l.box.x + l.box.w <= bestSplitX) {
                    leftCol.push_back(std::move(l));
                } else {
                    rightCol.push_back(std::move(l));
                }
            }
            sort_single_column(leftCol);
            sort_single_column(rightCol);
            lines.clear();
            lines.insert(lines.end(), std::make_move_iterator(leftCol.begin()), std::make_move_iterator(leftCol.end()));
            lines.insert(lines.end(), std::make_move_iterator(rightCol.begin()), std::make_move_iterator(rightCol.end()));
            return;
        }
    }

    sort_single_column(lines);
}

std::vector<std::string> split_dict_lines(const std::string& raw) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < raw.size()) {
        size_t pos = raw.find('\n', start);
        if (pos == std::string::npos) {
            std::string tok = raw.substr(start);
            if (!tok.empty() && tok.back() == '\r') tok.pop_back();
            out.push_back(std::move(tok));
            break;
        }
        std::string tok = raw.substr(start, pos - start);
        if (!tok.empty() && tok.back() == '\r') tok.pop_back();
        out.push_back(std::move(tok));
        start = pos + 1;
    }
    return out;
}

}  // namespace

struct OcrEngine::Impl {
    OcrEngineConfig config;
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> detSession;
    std::unique_ptr<Ort::Session> recSession;
    Ort::MemoryInfo memInfo{nullptr};

    std::string detInputName;
    std::string detOutputName;
    std::string recInputName;
    std::string recOutputName;

    int64_t recInputH{48};
    size_t recNumClasses{0};
    std::vector<std::string> dict;

    bool initialized{false};
    uint64_t initMs{0};
    std::string modelLabel;
};

OcrEngine::OcrEngine() : impl_(std::make_unique<Impl>()) {}
OcrEngine::~OcrEngine() = default;

bool OcrEngine::is_initialized() const noexcept {
    return impl_->initialized;
}

std::string OcrEngine::model_label() const {
    return impl_->modelLabel;
}

uint64_t OcrEngine::init_ms() const noexcept {
    return impl_->initMs;
}

domain::Outcome<void> OcrEngine::init(const OcrEngineConfig& config) {
    const auto t0 = std::chrono::steady_clock::now();
    impl_->initialized = false;
    impl_->config = config;

    if (!std::filesystem::exists(config.detModelPath)) {
        return domain::Outcome<void>::fail(make_ocr_error(
            domain::ErrorCode::OcrModelMissing,
            "Detection model not found: " + config.detModelPath.string()));
    }
    if (!std::filesystem::exists(config.recModelPath)) {
        return domain::Outcome<void>::fail(make_ocr_error(
            domain::ErrorCode::OcrModelMissing,
            "Recognition model not found: " + config.recModelPath.string()));
    }

    try {
        impl_->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "ScreenTranslateOcr");
        impl_->memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(std::clamp(config.intraOpNumThreads, 1, 8));
        opts.SetInterOpNumThreads(1);
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        opts.AddConfigEntry("session.intra_op.allow_spinning", "0");

        impl_->detSession = std::make_unique<Ort::Session>(*impl_->env, config.detModelPath.c_str(), opts);
        impl_->recSession = std::make_unique<Ort::Session>(*impl_->env, config.recModelPath.c_str(), opts);

        Ort::AllocatorWithDefaultOptions alloc;
        if (impl_->detSession->GetInputCount() < 1 || impl_->detSession->GetOutputCount() < 1) {
            return domain::Outcome<void>::fail(make_ocr_error(domain::ErrorCode::ModelInvalid, "Invalid det model IO count"));
        }
        if (impl_->recSession->GetInputCount() < 1 || impl_->recSession->GetOutputCount() < 1) {
            return domain::Outcome<void>::fail(make_ocr_error(domain::ErrorCode::ModelInvalid, "Invalid rec model IO count"));
        }

        impl_->detInputName = impl_->detSession->GetInputNameAllocated(0, alloc).get();
        impl_->detOutputName = impl_->detSession->GetOutputNameAllocated(0, alloc).get();
        impl_->recInputName = impl_->recSession->GetInputNameAllocated(0, alloc).get();
        impl_->recOutputName = impl_->recSession->GetOutputNameAllocated(0, alloc).get();

        const auto recInInfo = impl_->recSession->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo();
        const auto recInShape = recInInfo.GetShape();
        if (recInShape.size() != 4 || recInShape[1] != 3) {
            return domain::Outcome<void>::fail(make_ocr_error(domain::ErrorCode::ModelInvalid, "Unexpected rec input shape"));
        }
        if (recInShape[2] > 0) {
            impl_->recInputH = recInShape[2];
        }

        const auto recOutInfo = impl_->recSession->GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo();
        const auto recOutShape = recOutInfo.GetShape();
        if (recOutShape.size() != 3 || recOutShape[2] <= 0) {
            return domain::Outcome<void>::fail(make_ocr_error(domain::ErrorCode::ModelInvalid, "Unexpected rec output shape"));
        }
        impl_->recNumClasses = static_cast<size_t>(recOutShape[2]);

        // Load character dict (prefer embedded metadata, fallback to dictPath)
        std::string rawDict;
        if (!config.dictPath.empty() && std::filesystem::exists(config.dictPath)) {
            std::ifstream ifs(config.dictPath, std::ios::binary);
            std::ostringstream oss;
            oss << ifs.rdbuf();
            rawDict = oss.str();
        } else {
            auto meta = impl_->recSession->GetModelMetadata();
            auto charVal = meta.LookupCustomMetadataMapAllocated("character", alloc);
            if (!charVal) {
                return domain::Outcome<void>::fail(make_ocr_error(
                    domain::ErrorCode::OcrModelMissing,
                    "No embedded character dictionary and no dictPath provided"));
            }
            rawDict = charVal.get();
        }

        auto lines = split_dict_lines(rawDict);
        impl_->dict.clear();
        impl_->dict.reserve(lines.size() + 2);
        impl_->dict.push_back("");  // index 0 = CTC blank
        for (auto& l : lines) {
            impl_->dict.push_back(std::move(l));
        }
        if (impl_->dict.size() + 1 == impl_->recNumClasses) {
            impl_->dict.push_back(" ");  // RapidOCR use_space_char=True
        }
        if (impl_->dict.size() != impl_->recNumClasses) {
            return domain::Outcome<void>::fail(make_ocr_error(
                domain::ErrorCode::ModelInvalid,
                "Character dict size (" + std::to_string(impl_->dict.size()) +
                    ") does not match rec output classes (" + std::to_string(impl_->recNumClasses) + ")"));
        }

        impl_->modelLabel = config.recModelPath.stem().string();
        impl_->initMs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        impl_->initialized = true;
        return domain::Outcome<void>::ok();
    } catch (const Ort::Exception& ex) {
        return domain::Outcome<void>::fail(make_ocr_error(
            domain::ErrorCode::ModelLoadFailed,
            std::string("ONNX Runtime error during init: ") + ex.what()));
    } catch (const std::exception& ex) {
        return domain::Outcome<void>::fail(make_ocr_error(
            domain::ErrorCode::ModelLoadFailed,
            std::string("Exception during init: ") + ex.what()));
    }
}

domain::Outcome<OcrEngineResult> OcrEngine::recognize_bgra(
    const uint8_t* bgra,
    uint32_t width,
    uint32_t height,
    uint32_t strideBytes,
    const std::function<void(uint32_t boxCount)>& onTextDetected,
    const std::atomic<bool>* cancelFlag,
    uint32_t timeoutMs) {
    if (!impl_->initialized) {
        return domain::Outcome<OcrEngineResult>::fail(make_ocr_error(
            domain::ErrorCode::OcrModelMissing, "OcrEngine not initialized"));
    }
    if (!bgra || width == 0 || height == 0 || width > ipc::kMaxImageDim || height > ipc::kMaxImageDim ||
        strideBytes < width * 4u) {
        return domain::Outcome<OcrEngineResult>::fail(make_ocr_error(
            domain::ErrorCode::InvalidArgument, "Invalid image buffer parameters"));
    }

    const auto t0 = std::chrono::steady_clock::now();
    auto check_cancel_or_timeout = [&]() -> domain::DomainError {
        if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
            return make_ocr_error(domain::ErrorCode::Cancelled, "OCR cancelled");
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (elapsed > static_cast<long long>(timeoutMs)) {
            return make_ocr_error(domain::ErrorCode::Timeout, "OCR timed out", true);
        }
        return {};
    };

    try {
        // 1. DB Detection preprocess
        const uint32_t maxDim = std::max(width, height);
        const float ratio = (maxDim > static_cast<uint32_t>(impl_->config.detMaxSideLen))
                                ? (static_cast<float>(impl_->config.detMaxSideLen) / static_cast<float>(maxDim))
                                : 1.0f;
        const int detW = std::max(32, ((static_cast<int>(std::round(width * ratio)) + 31) / 32) * 32);
        const int detH = std::max(32, ((static_cast<int>(std::round(height * ratio)) + 31) / 32) * 32);

        const size_t detPlane = static_cast<size_t>(detW) * static_cast<size_t>(detH);
        std::vector<float> detInput(3 * detPlane);

        constexpr float kMean[3] = {0.485f, 0.456f, 0.406f};
        constexpr float kInvStd[3] = {1.0f / 0.229f, 1.0f / 0.224f, 1.0f / 0.225f};
        constexpr float kInv255 = 1.0f / 255.0f;

        const float scaleX = static_cast<float>(width) / static_cast<float>(detW);
        const float scaleY = static_cast<float>(height) / static_cast<float>(detH);

        for (int y = 0; y < detH; ++y) {
            const float sy = std::clamp((static_cast<float>(y) + 0.5f) * scaleY - 0.5f, 0.0f, static_cast<float>(height - 1));
            const uint32_t y0 = static_cast<uint32_t>(sy);
            const uint32_t y1 = std::min(y0 + 1, height - 1);
            const float fy = sy - static_cast<float>(y0);

            for (int x = 0; x < detW; ++x) {
                const float sx = std::clamp((static_cast<float>(x) + 0.5f) * scaleX - 0.5f, 0.0f, static_cast<float>(width - 1));
                const uint32_t x0 = static_cast<uint32_t>(sx);
                const uint32_t x1 = std::min(x0 + 1, width - 1);
                const float fx = sx - static_cast<float>(x0);

                const uint8_t* p00 = bgra + static_cast<size_t>(y0) * strideBytes + static_cast<size_t>(x0) * 4;
                const uint8_t* p10 = bgra + static_cast<size_t>(y0) * strideBytes + static_cast<size_t>(x1) * 4;
                const uint8_t* p01 = bgra + static_cast<size_t>(y1) * strideBytes + static_cast<size_t>(x0) * 4;
                const uint8_t* p11 = bgra + static_cast<size_t>(y1) * strideBytes + static_cast<size_t>(x1) * 4;

                const float w00 = (1.0f - fx) * (1.0f - fy);
                const float w10 = fx * (1.0f - fy);
                const float w01 = (1.0f - fx) * fy;
                const float w11 = fx * fy;

                const size_t idx = static_cast<size_t>(y) * detW + x;
                for (int c = 0; c < 3; ++c) {
                    const float val = w00 * p00[c] + w10 * p10[c] + w01 * p01[c] + w11 * p11[c];
                    detInput[static_cast<size_t>(c) * detPlane + idx] = (val * kInv255 - kMean[c]) * kInvStd[c];
                }
            }
        }

        if (auto err = check_cancel_or_timeout(); err.is_error()) {
            return domain::Outcome<OcrEngineResult>::fail(std::move(err));
        }

        // Run DB detection
        const std::array<int64_t, 4> detShape{1, 3, detH, detW};
        Ort::Value detTensor = Ort::Value::CreateTensor<float>(
            impl_->memInfo, detInput.data(), detInput.size(), detShape.data(), detShape.size());

        const char* detInNames[] = {impl_->detInputName.c_str()};
        const char* detOutNames[] = {impl_->detOutputName.c_str()};
        auto detOutputs = impl_->detSession->Run(
            Ort::RunOptions{nullptr}, detInNames, &detTensor, 1, detOutNames, 1);

        const float* probMap = detOutputs[0].GetTensorData<float>();

        // 2. Connected components + MinAreaRect + Unclip
        std::vector<uint8_t> visited(detPlane, 0);
        std::vector<QuadBox> boxes;
        std::vector<std::pair<int, int>> queue;

        const float thresh = impl_->config.detThresh;
        for (int y = 0; y < detH; ++y) {
            for (int x = 0; x < detW; ++x) {
                const size_t idx = static_cast<size_t>(y) * detW + x;
                if (visited[idx] || probMap[idx] <= thresh) continue;

                visited[idx] = 1;
                queue.clear();
                queue.emplace_back(x, y);
                size_t head = 0;

                int minX = x, maxX = x, minY = y, maxY = y;
                double probSum = 0.0;
                std::vector<Point2f> boundary;

                while (head < queue.size()) {
                    const auto [cx, cy] = queue[head++];
                    const size_t cidx = static_cast<size_t>(cy) * detW + cx;
                    probSum += probMap[cidx];
                    minX = std::min(minX, cx);
                    maxX = std::max(maxX, cx);
                    minY = std::min(minY, cy);
                    maxY = std::max(maxY, cy);

                    bool isBoundary = false;
                    constexpr int dx4[4] = {-1, 1, 0, 0};
                    constexpr int dy4[4] = {0, 0, -1, 1};
                    for (int d = 0; d < 4; ++d) {
                        const int nx = cx + dx4[d];
                        const int ny = cy + dy4[d];
                        if (nx < 0 || nx >= detW || ny < 0 || ny >= detH) {
                            isBoundary = true;
                            continue;
                        }
                        const size_t nidx = static_cast<size_t>(ny) * detW + nx;
                        if (probMap[nidx] <= thresh) {
                            isBoundary = true;
                        } else if (!visited[nidx]) {
                            visited[nidx] = 1;
                            queue.emplace_back(nx, ny);
                        }
                    }
                    if (isBoundary) {
                        boundary.push_back({static_cast<float>(cx), static_cast<float>(cy)});
                    }
                }

                if (queue.size() < 4 || (maxX - minX + 1) < 3 || (maxY - minY + 1) < 3) continue;

                // Box score over bounding rect
                double rectProbSum = 0.0;
                int rectCount = 0;
                for (int ry = minY; ry <= maxY; ++ry) {
                    for (int rx = minX; rx <= maxX; ++rx) {
                        rectProbSum += probMap[static_cast<size_t>(ry) * detW + rx];
                        ++rectCount;
                    }
                }
                const float boxScore = rectCount > 0 ? static_cast<float>(rectProbSum / rectCount) : 0.0f;
                if (boxScore < impl_->config.detBoxThresh) continue;

                const auto hull = convex_hull(std::move(boundary));
                const auto rect = min_area_rect(hull);
                const auto expanded = unclip_quad(rect, impl_->config.detUnclipRatio);

                QuadBox qb;
                qb.score = boxScore;
                qb.xMin = static_cast<float>(width);
                qb.yMin = static_cast<float>(height);
                qb.xMax = 0.0f;
                qb.yMax = 0.0f;
                for (size_t i = 0; i < 4; ++i) {
                    const float ox = std::clamp(expanded[i].x * scaleX, 0.0f, static_cast<float>(width));
                    const float oy = std::clamp(expanded[i].y * scaleY, 0.0f, static_cast<float>(height));
                    qb.pts[i] = {ox, oy};
                    qb.xMin = std::min(qb.xMin, ox);
                    qb.yMin = std::min(qb.yMin, oy);
                    qb.xMax = std::max(qb.xMax, ox);
                    qb.yMax = std::max(qb.yMax, oy);
                }

                if ((qb.xMax - qb.xMin) >= 4.0f && (qb.yMax - qb.yMin) >= 4.0f) {
                    boxes.push_back(qb);
                }
            }
        }

        OcrEngineResult result;
        result.detectedBoxes = static_cast<uint32_t>(boxes.size());

        if (boxes.empty()) {
            result.elapsedMs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
            return domain::Outcome<OcrEngineResult>::ok(std::move(result));
        }

        if (onTextDetected) {
            onTextDetected(result.detectedBoxes);
        }

        if (auto err = check_cancel_or_timeout(); err.is_error()) {
            return domain::Outcome<OcrEngineResult>::fail(std::move(err));
        }

        // 3. Perspective warp crop + aspect-ratio grouped batch recognition
        std::vector<CropImage> crops;
        crops.reserve(boxes.size());
        for (const auto& qb : boxes) {
            crops.push_back(warp_crop_bgra(bgra, width, height, strideBytes, qb));
        }

        std::vector<size_t> order(crops.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            const float ra = static_cast<float>(crops[a].width) / static_cast<float>(crops[a].height);
            const float rb = static_cast<float>(crops[b].width) / static_cast<float>(crops[b].height);
            return ra < rb;
        });

        constexpr size_t kMaxBatchSize = 8;
        const int imgH = static_cast<int>(impl_->recInputH);
        const char* recInNames[] = {impl_->recInputName.c_str()};
        const char* recOutNames[] = {impl_->recOutputName.c_str()};

        size_t pos = 0;
        while (pos < order.size()) {
            if (auto err = check_cancel_or_timeout(); err.is_error()) {
                return domain::Outcome<OcrEngineResult>::fail(std::move(err));
            }

            const size_t firstIdx = order[pos];
            const float minRatio = static_cast<float>(crops[firstIdx].width) / static_cast<float>(crops[firstIdx].height);
            size_t batchEnd = pos + 1;
            int maxResizedW = std::max(1, static_cast<int>(std::ceil(static_cast<float>(imgH) * minRatio)));

            while (batchEnd < order.size() && (batchEnd - pos) < kMaxBatchSize) {
                const size_t curIdx = order[batchEnd];
                const float curRatio = static_cast<float>(crops[curIdx].width) / static_cast<float>(crops[curIdx].height);
                if (curRatio > minRatio * 1.6f && maxResizedW > 64) {
                    break;
                }
                maxResizedW = std::max(maxResizedW, static_cast<int>(std::ceil(static_cast<float>(imgH) * curRatio)));
                ++batchEnd;
            }

            const size_t batchSize = batchEnd - pos;
            const int batchW = std::max(16, maxResizedW);
            const size_t planeSize = static_cast<size_t>(imgH) * static_cast<size_t>(batchW);
            std::vector<float> recInput(batchSize * 3 * planeSize, 0.0f);

            for (size_t b = 0; b < batchSize; ++b) {
                const auto& crop = crops[order[pos + b]];
                const float ratioCrop = static_cast<float>(crop.width) / static_cast<float>(crop.height);
                const int resizedW = std::clamp(
                    static_cast<int>(std::ceil(static_cast<float>(imgH) * ratioCrop)), 1, batchW);

                const float sxScale = static_cast<float>(crop.width) / static_cast<float>(resizedW);
                const float syScale = static_cast<float>(crop.height) / static_cast<float>(imgH);
                float* bPtr = recInput.data() + b * 3 * planeSize;

                for (int y = 0; y < imgH; ++y) {
                    const float sy = std::clamp((static_cast<float>(y) + 0.5f) * syScale - 0.5f,
                                                0.0f, static_cast<float>(crop.height - 1));
                    const uint32_t y0 = static_cast<uint32_t>(sy);
                    const uint32_t y1 = std::min(y0 + 1, crop.height - 1);
                    const float fy = sy - static_cast<float>(y0);

                    for (int x = 0; x < resizedW; ++x) {
                        const float sx = std::clamp((static_cast<float>(x) + 0.5f) * sxScale - 0.5f,
                                                    0.0f, static_cast<float>(crop.width - 1));
                        const uint32_t x0 = static_cast<uint32_t>(sx);
                        const uint32_t x1 = std::min(x0 + 1, crop.width - 1);
                        const float fx = sx - static_cast<float>(x0);

                        const uint8_t* p00 = crop.bgr.data() + (static_cast<size_t>(y0) * crop.width + x0) * 3;
                        const uint8_t* p10 = crop.bgr.data() + (static_cast<size_t>(y0) * crop.width + x1) * 3;
                        const uint8_t* p01 = crop.bgr.data() + (static_cast<size_t>(y1) * crop.width + x0) * 3;
                        const uint8_t* p11 = crop.bgr.data() + (static_cast<size_t>(y1) * crop.width + x1) * 3;

                        const float w00 = (1.0f - fx) * (1.0f - fy);
                        const float w10 = fx * (1.0f - fy);
                        const float w01 = (1.0f - fx) * fy;
                        const float w11 = fx * fy;

                        const size_t dstIdx = static_cast<size_t>(y) * batchW + x;
                        for (int c = 0; c < 3; ++c) {
                            const float val = w00 * p00[c] + w10 * p10[c] + w01 * p01[c] + w11 * p11[c];
                            bPtr[static_cast<size_t>(c) * planeSize + dstIdx] = val / 127.5f - 1.0f;
                        }
                    }
                }
            }

            const std::array<int64_t, 4> recShape{
                static_cast<int64_t>(batchSize), 3, static_cast<int64_t>(imgH), static_cast<int64_t>(batchW)};
            Ort::Value recTensor = Ort::Value::CreateTensor<float>(
                impl_->memInfo, recInput.data(), recInput.size(), recShape.data(), recShape.size());

            auto recOutputs = impl_->recSession->Run(
                Ort::RunOptions{nullptr}, recInNames, &recTensor, 1, recOutNames, 1);

            const auto outShape = recOutputs[0].GetTensorTypeAndShapeInfo().GetShape();
            const size_t seqLen = static_cast<size_t>(outShape[1]);
            const size_t numClasses = static_cast<size_t>(outShape[2]);
            const float* outData = recOutputs[0].GetTensorData<float>();

            for (size_t b = 0; b < batchSize; ++b) {
                const float* seqPtr = outData + b * seqLen * numClasses;
                std::string text;
                double confSum = 0.0;
                size_t charCount = 0;
                size_t prevIdx = 0;

                for (size_t t = 0; t < seqLen; ++t) {
                    const float* logits = seqPtr + t * numClasses;
                    size_t bestIdx = 0;
                    float bestVal = logits[0];
                    float minVal = logits[0];
                    for (size_t c = 1; c < numClasses; ++c) {
                        if (logits[c] > bestVal) {
                            bestVal = logits[c];
                            bestIdx = c;
                        }
                        if (logits[c] < minVal) {
                            minVal = logits[c];
                        }
                    }

                    if (bestIdx != 0 && bestIdx != prevIdx) {
                        float prob = bestVal;
                        if (bestVal > 1.0001f || minVal < -0.0001f) {
                            // Raw logits -> compute softmax probability for bestIdx
                            double sumExp = 0.0;
                            for (size_t c = 0; c < numClasses; ++c) {
                                sumExp += std::exp(static_cast<double>(logits[c] - bestVal));
                            }
                            prob = static_cast<float>(1.0 / sumExp);
                        }
                        if (bestIdx < impl_->dict.size()) {
                            text += impl_->dict[bestIdx];
                            confSum += prob;
                            ++charCount;
                        }
                    }
                    prevIdx = bestIdx;
                }

                if (!text.empty() && charCount > 0) {
                    const auto& qb = crops[order[pos + b]].box;
                    const float conf = static_cast<float>(confSum / static_cast<double>(charCount));
                    ipc::OcrLine line;
                    line.text = std::move(text);
                    line.box = ipc::OcrBox{
                        .x = qb.xMin,
                        .y = qb.yMin,
                        .w = qb.xMax - qb.xMin,
                        .h = qb.yMax - qb.yMin,
                    };
                    line.confidence = conf;
                    line.lowConfidence = conf < impl_->config.lowConfidenceThreshold;
                    result.lines.push_back(std::move(line));
                }
            }

            pos = batchEnd;
        }

        sort_reading_order(result.lines);
        result.elapsedMs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        return domain::Outcome<OcrEngineResult>::ok(std::move(result));
    } catch (const Ort::Exception& ex) {
        return domain::Outcome<OcrEngineResult>::fail(make_ocr_error(
            domain::ErrorCode::ModelLoadFailed,
            std::string("ONNX Runtime error during recognize: ") + ex.what(),
            true));
    } catch (const std::exception& ex) {
        return domain::Outcome<OcrEngineResult>::fail(make_ocr_error(
            domain::ErrorCode::ModelLoadFailed,
            std::string("Exception during recognize: ") + ex.what(),
            true));
    }
}

}  // namespace st::adapters::ocr
