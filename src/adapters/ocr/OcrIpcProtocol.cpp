#include "adapters/ocr/OcrIpcProtocol.hpp"

#include <boost/json.hpp>

#include <sstream>

namespace st::adapters::ocr::ipc {

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

domain::DomainError make_error(domain::ErrorCode code, std::string msg) {
    return domain::DomainError{
        .code = code,
        .stage = "ocr_ipc",
        .retryable = false,
        .safeMessage = std::move(msg),
    };
}

}  // namespace

std::string make_pipe_name(uint32_t pid, uint64_t seq) {
    std::ostringstream oss;
    oss << R"(\\.\pipe\ScreenTranslate_Ocr_)" << pid << '_' << seq;
    return oss.str();
}

std::string make_shm_name(uint32_t pid, uint64_t seq) {
    std::ostringstream oss;
    oss << R"(Local\ScreenTranslate_OcrShm_)" << pid << '_' << seq;
    return oss.str();
}

bool validate_shm_header(
    const ShmHeader& hdr,
    size_t mappedBytes,
    uint32_t expectedWidth,
    uint32_t expectedHeight,
    uint32_t expectedStride,
    uint64_t expectedGeneration,
    std::string& outError) noexcept {
    if (mappedBytes < sizeof(ShmHeader)) {
        outError = "Shared memory smaller than ShmHeader";
        return false;
    }
    if (hdr.magic != kShmMagic) {
        outError = "Invalid SHM magic";
        return false;
    }
    if (hdr.version != kShmVersion) {
        outError = "Unsupported SHM version";
        return false;
    }
    if (hdr.pixelFormat != kPixelFormatBgra8) {
        outError = "Unsupported pixel format";
        return false;
    }
    if (hdr.width == 0 || hdr.height == 0 || hdr.width > kMaxImageDim || hdr.height > kMaxImageDim) {
        outError = "Image dimensions out of bounds";
        return false;
    }
    if (hdr.width != expectedWidth || hdr.height != expectedHeight ||
        hdr.strideBytes != expectedStride || hdr.generation != expectedGeneration) {
        outError = "SHM header metadata mismatch with request";
        return false;
    }

    const uint64_t minStride = static_cast<uint64_t>(hdr.width) * 4ull;
    if (hdr.strideBytes < minStride) {
        outError = "Stride smaller than width * 4";
        return false;
    }

    const uint64_t pixelBytes = static_cast<uint64_t>(hdr.height) * static_cast<uint64_t>(hdr.strideBytes);
    if (pixelBytes > kMaxShmBytes - sizeof(ShmHeader)) {
        outError = "Pixel buffer exceeds 64 MiB cap";
        return false;
    }
    if (sizeof(ShmHeader) + pixelBytes > mappedBytes) {
        outError = "Mapped SHM smaller than declared pixel buffer";
        return false;
    }
    return true;
}

std::string serialize_request(const IpcRequest& req) {
    boost::json::object obj;
    std::visit(
        Overloaded{
            [&](const PingRequest&) {
                obj["type"] = "ping";
            },
            [&](const RecognizeRequest& r) {
                obj["type"] = "recognize";
                obj["generation"] = r.generation;
                obj["shmName"] = r.shmName;
                obj["width"] = r.width;
                obj["height"] = r.height;
                obj["strideBytes"] = r.strideBytes;
            },
            [&](const ShutdownRequest&) {
                obj["type"] = "shutdown";
            },
        },
        req);
    return boost::json::serialize(obj);
}

domain::Outcome<IpcRequest> parse_request(std::string_view jsonText) {
    boost::system::error_code ec;
    const auto val = boost::json::parse(jsonText, ec);
    if (ec || !val.is_object()) {
        return domain::Outcome<IpcRequest>::fail(make_error(domain::ErrorCode::InvalidArgument, "Invalid JSON request"));
    }
    const auto& obj = val.as_object();
    const auto* typeVal = obj.if_contains("type");
    if (!typeVal || !typeVal->is_string()) {
        return domain::Outcome<IpcRequest>::fail(make_error(domain::ErrorCode::InvalidArgument, "Missing request type"));
    }
    const std::string_view type = typeVal->as_string();
    if (type == "ping") {
        return domain::Outcome<IpcRequest>::ok(PingRequest{});
    }
    if (type == "shutdown") {
        return domain::Outcome<IpcRequest>::ok(ShutdownRequest{});
    }
    if (type == "recognize") {
        const auto* genVal = obj.if_contains("generation");
        const auto* shmVal = obj.if_contains("shmName");
        const auto* wVal = obj.if_contains("width");
        const auto* hVal = obj.if_contains("height");
        const auto* sVal = obj.if_contains("strideBytes");
        if (!genVal || !shmVal || !wVal || !hVal || !sVal ||
            !shmVal->is_string()) {
            return domain::Outcome<IpcRequest>::fail(make_error(domain::ErrorCode::InvalidArgument, "Invalid recognize fields"));
        }
        RecognizeRequest r;
        r.generation = boost::json::value_to<uint64_t>(*genVal);
        r.shmName = std::string(shmVal->as_string());
        r.width = boost::json::value_to<uint32_t>(*wVal);
        r.height = boost::json::value_to<uint32_t>(*hVal);
        r.strideBytes = boost::json::value_to<uint32_t>(*sVal);
        return domain::Outcome<IpcRequest>::ok(std::move(r));
    }
    return domain::Outcome<IpcRequest>::fail(make_error(domain::ErrorCode::InvalidArgument, "Unknown request type"));
}

std::string serialize_response(const IpcResponse& resp) {
    boost::json::object obj;
    std::visit(
        Overloaded{
            [&](const PongResponse& p) {
                obj["type"] = "pong";
                obj["model"] = p.model;
                obj["initMs"] = p.initMs;
            },
            [&](const TextDetectedResponse& td) {
                obj["type"] = "text_detected";
                obj["generation"] = td.generation;
                obj["boxCount"] = td.boxCount;
            },
            [&](const RecognizedResponse& r) {
                obj["type"] = "recognized";
                obj["generation"] = r.generation;
                obj["elapsedMs"] = r.elapsedMs;
                boost::json::array arr;
                arr.reserve(r.lines.size());
                for (const auto& line : r.lines) {
                    boost::json::object item;
                    item["text"] = line.text;
                    item["box"] = boost::json::array{line.box.x, line.box.y, line.box.w, line.box.h};
                    item["confidence"] = line.confidence;
                    item["lowConfidence"] = line.lowConfidence;
                    arr.push_back(std::move(item));
                }
                obj["lines"] = std::move(arr);
            },
            [&](const ErrorResponse& e) {
                obj["type"] = "error";
                obj["generation"] = e.generation;
                obj["code"] = e.code;
                obj["message"] = e.message;
            },
        },
        resp);
    return boost::json::serialize(obj);
}

domain::Outcome<IpcResponse> parse_response(std::string_view jsonText) {
    boost::system::error_code ec;
    const auto val = boost::json::parse(jsonText, ec);
    if (ec || !val.is_object()) {
        return domain::Outcome<IpcResponse>::fail(make_error(domain::ErrorCode::InvalidArgument, "Invalid JSON response"));
    }
    const auto& obj = val.as_object();
    const auto* typeVal = obj.if_contains("type");
    if (!typeVal || !typeVal->is_string()) {
        return domain::Outcome<IpcResponse>::fail(make_error(domain::ErrorCode::InvalidArgument, "Missing response type"));
    }
    const std::string_view type = typeVal->as_string();
    if (type == "pong") {
        PongResponse p;
        if (const auto* m = obj.if_contains("model"); m && m->is_string()) {
            p.model = std::string(m->as_string());
        }
        if (const auto* ms = obj.if_contains("initMs")) {
            p.initMs = boost::json::value_to<uint64_t>(*ms);
        }
        return domain::Outcome<IpcResponse>::ok(std::move(p));
    }
    if (type == "text_detected") {
        TextDetectedResponse td;
        if (const auto* g = obj.if_contains("generation")) {
            td.generation = boost::json::value_to<uint64_t>(*g);
        }
        if (const auto* bc = obj.if_contains("boxCount")) {
            td.boxCount = boost::json::value_to<uint32_t>(*bc);
        }
        return domain::Outcome<IpcResponse>::ok(std::move(td));
    }
    if (type == "error") {
        ErrorResponse e;
        if (const auto* g = obj.if_contains("generation")) {
            e.generation = boost::json::value_to<uint64_t>(*g);
        }
        if (const auto* c = obj.if_contains("code"); c && c->is_string()) {
            e.code = std::string(c->as_string());
        }
        if (const auto* m = obj.if_contains("message"); m && m->is_string()) {
            e.message = std::string(m->as_string());
        }
        return domain::Outcome<IpcResponse>::ok(std::move(e));
    }
    if (type == "recognized") {
        RecognizedResponse r;
        if (const auto* g = obj.if_contains("generation")) {
            r.generation = boost::json::value_to<uint64_t>(*g);
        }
        if (const auto* ms = obj.if_contains("elapsedMs")) {
            r.elapsedMs = boost::json::value_to<uint64_t>(*ms);
        }
        if (const auto* arrVal = obj.if_contains("lines"); arrVal && arrVal->is_array()) {
            for (const auto& itemVal : arrVal->as_array()) {
                if (!itemVal.is_object()) continue;
                const auto& item = itemVal.as_object();
                OcrLine line;
                if (const auto* t = item.if_contains("text"); t && t->is_string()) {
                    line.text = std::string(t->as_string());
                }
                if (const auto* b = item.if_contains("box"); b && b->is_array() && b->as_array().size() == 4) {
                    const auto& ba = b->as_array();
                    line.box.x = boost::json::value_to<float>(ba[0]);
                    line.box.y = boost::json::value_to<float>(ba[1]);
                    line.box.w = boost::json::value_to<float>(ba[2]);
                    line.box.h = boost::json::value_to<float>(ba[3]);
                }
                if (const auto* c = item.if_contains("confidence")) {
                    line.confidence = boost::json::value_to<float>(*c);
                }
                if (const auto* lc = item.if_contains("lowConfidence"); lc && lc->is_bool()) {
                    line.lowConfidence = lc->as_bool();
                } else {
                    line.lowConfidence = line.confidence < kDefaultLowConfidenceThreshold;
                }
                r.lines.push_back(std::move(line));
            }
        }
        return domain::Outcome<IpcResponse>::ok(std::move(r));
    }
    return domain::Outcome<IpcResponse>::fail(make_error(domain::ErrorCode::InvalidArgument, "Unknown response type"));
}

}  // namespace st::adapters::ocr::ipc
