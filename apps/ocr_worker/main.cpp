#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>

#include "adapters/logging/BufferedFileLogger.hpp"
#include "adapters/ocr/OcrEngine.hpp"
#include "adapters/ocr/OcrIpcProtocol.hpp"
#include "domain/logger.hpp"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace st::adapters::ocr;

struct UniqueHandle {
    HANDLE h{INVALID_HANDLE_VALUE};
    ~UniqueHandle() {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) {
            CloseHandle(h);
        }
    }
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE handle) : h(handle) {}
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
};

struct MappedViewGuard {
    const void* ptr{nullptr};
    ~MappedViewGuard() {
        if (ptr) {
            UnmapViewOfFile(ptr);
        }
    }
};

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::filesystem::path get_exe_dir() {
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buf).parent_path();
}

std::filesystem::path get_log_dir() {
    PWSTR localAppData = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) &&
        localAppData) {
        base = std::filesystem::path(localAppData) / L"ScreenTranslate" / L"logs";
        ::CoTaskMemFree(localAppData);
    } else {
        base = get_exe_dir() / L"logs";
    }
    return base;
}

LONG WINAPI OcrUnhandledExceptionFilter(EXCEPTION_POINTERS* ep) {
    if (auto logger = st::domain::get_global_logger()) {
        const DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
        void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
        HMODULE mod = nullptr;
        std::string modName = "unknown";
        uintptr_t rva = 0;
        if (addr && ::GetModuleHandleExW(
                        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                        static_cast<LPCWSTR>(addr), &mod) &&
            mod) {
            wchar_t path[MAX_PATH]{};
            if (::GetModuleFileNameW(mod, path, MAX_PATH) > 0) {
                modName = wide_to_utf8(std::filesystem::path(path).filename().wstring());
            }
            rva = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod);
        }
        char msg[256]{};
        std::snprintf(msg, sizeof(msg),
                      "Unhandled SEH exception code=0x%08lX module=%s offset=0x%llX",
                      static_cast<unsigned long>(code), modName.c_str(),
                      static_cast<unsigned long long>(rva));
        logger->log(st::domain::LogLevel::Fatal, "crash", "seh_unhandled", msg, "unhandled_seh");
        logger->flush();
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

bool read_exact_overlapped(HANDLE pipe, void* dst, DWORD bytes, HANDLE ev, DWORD timeoutMs, bool& timedOut) {
    timedOut = false;
    uint8_t* out = static_cast<uint8_t*>(dst);
    DWORD total = 0;
    while (total < bytes) {
        OVERLAPPED ov{};
        ov.hEvent = ev;
        ResetEvent(ev);
        DWORD readBytes = 0;
        const BOOL ok = ReadFile(pipe, out + total, bytes - total, &readBytes, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            const DWORD waitRes = WaitForSingleObject(ev, timeoutMs);
            if (waitRes == WAIT_TIMEOUT) {
                CancelIoEx(pipe, &ov);
                timedOut = true;
                return false;
            }
            if (waitRes != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &ov);
                return false;
            }
            if (!GetOverlappedResult(pipe, &ov, &readBytes, FALSE)) {
                return false;
            }
        }
        if (readBytes == 0) {
            return false;
        }
        total += readBytes;
    }
    return true;
}

bool write_exact_overlapped(HANDLE pipe, const void* src, DWORD bytes, HANDLE ev) {
    const uint8_t* in = static_cast<const uint8_t*>(src);
    DWORD total = 0;
    while (total < bytes) {
        OVERLAPPED ov{};
        ov.hEvent = ev;
        ResetEvent(ev);
        DWORD written = 0;
        const BOOL ok = WriteFile(pipe, in + total, bytes - total, &written, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            if (!GetOverlappedResult(pipe, &ov, &written, TRUE)) {
                return false;
            }
        }
        if (written == 0) {
            return false;
        }
        total += written;
    }
    return true;
}

bool send_response(HANDLE pipe, HANDLE ev, const ipc::IpcResponse& resp) {
    const std::string payload = ipc::serialize_response(resp);
    if (payload.size() > ipc::kMaxPipeMessageBytes) {
        return false;
    }
    const uint32_t len = static_cast<uint32_t>(payload.size());
    if (!write_exact_overlapped(pipe, &len, sizeof(len), ev)) {
        return false;
    }
    if (len > 0 && !write_exact_overlapped(pipe, payload.data(), len, ev)) {
        return false;
    }
    return true;
}

void resolve_default_models(const std::filesystem::path& exeDir, std::filesystem::path& detPath, std::filesystem::path& recPath) {
    struct Candidate {
        const wchar_t* det;
        const wchar_t* rec;
    };
    constexpr Candidate kCandidates[] = {
        {L"PP-OCRv6_det_small.onnx", L"PP-OCRv6_rec_small.onnx"},
        {L"ch_PP-OCRv5_det_mobile.onnx", L"ch_PP-OCRv5_rec_mobile.onnx"},
        {L"det.onnx", L"rec.onnx"},
    };
    const std::filesystem::path dirs[] = {
        exeDir,
        exeDir / "models",
        exeDir.parent_path().parent_path() / "third_party" / "ocr_models",
    };
    for (const auto& d : dirs) {
        for (const auto& c : kCandidates) {
            const auto dp = d / c.det;
            const auto rp = d / c.rec;
            if (std::filesystem::exists(dp) && std::filesystem::exists(rp)) {
                detPath = dp;
                recPath = rp;
                return;
            }
        }
    }
}

}  // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return 1;
    }

    std::wstring pipeName;
    std::filesystem::path detPath;
    std::filesystem::path recPath;
    int threads = 3;
    DWORD idleMs = 15000;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--pipe" && i + 1 < argc) {
            pipeName = argv[++i];
        } else if (arg == L"--det" && i + 1 < argc) {
            detPath = argv[++i];
        } else if (arg == L"--rec" && i + 1 < argc) {
            recPath = argv[++i];
        } else if (arg == L"--threads" && i + 1 < argc) {
            threads = std::stoi(argv[++i]);
        } else if (arg == L"--idle-sec" && i + 1 < argc) {
            idleMs = static_cast<DWORD>(std::max(1, std::stoi(argv[++i])) * 1000);
        }
    }
    LocalFree(argv);

    if (pipeName.empty()) {
        std::cerr << "Usage: OcrWorker.exe --pipe <pipeName> [--det <path> --rec <path>]\n";
        return 2;
    }

    auto fileLogger = std::make_shared<st::adapters::logging::BufferedFileLogger>(
        get_log_dir(), "ocr-worker", st::domain::LogRetentionPolicy{},
        static_cast<std::uint32_t>(::GetCurrentProcessId()));
    st::domain::set_global_logger(fileLogger);
    ::SetUnhandledExceptionFilter(&OcrUnhandledExceptionFilter);
    st::domain::log_info("ocr_worker", "startup", "OcrWorker starting");

    if (detPath.empty() || recPath.empty()) {
        resolve_default_models(get_exe_dir(), detPath, recPath);
    }

    // Connect to host's named pipe server
    HANDLE rawPipe = INVALID_HANDLE_VALUE;
    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < connectDeadline) {
        rawPipe = CreateFileW(
            pipeName.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED,
            nullptr);
        if (rawPipe != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(pipeName.c_str(), 200);
        } else {
            Sleep(20);
        }
    }

    if (rawPipe == INVALID_HANDLE_VALUE) {
        st::domain::log_error("ocr_worker", "pipe_connect_failed",
                              "Failed to connect to host named pipe", "ocr_ipc_failed");
        fileLogger->flush();
        return 3;
    }

    UniqueHandle pipe(rawPipe);
    UniqueHandle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ioEvent.h) {
        fileLogger->flush();
        return 4;
    }

    // Initialize ONNX Runtime engine (<= 10s budget)
    OcrEngine engine;
    OcrEngineConfig cfg;
    cfg.detModelPath = detPath;
    cfg.recModelPath = recPath;
    cfg.intraOpNumThreads = threads;
    const auto initRes = engine.init(cfg);
    if (!initRes) {
        st::domain::log_error("ocr_worker", "engine_init_failed", initRes.error().safeMessage,
                              std::string(st::domain::to_string(initRes.error().code)));
    } else {
        st::domain::log_info("ocr_worker", "engine_ready",
                             "OCR engine initialized model=" + engine.model_label() +
                                 " initMs=" + std::to_string(engine.init_ms()));
    }

    while (true) {
        uint32_t msgLen = 0;
        bool timedOut = false;
        if (!read_exact_overlapped(pipe.h, &msgLen, sizeof(msgLen), ioEvent.h, idleMs, timedOut)) {
            break;  // Idle timeout (15s) or pipe closed
        }
        if (msgLen == 0 || msgLen > ipc::kMaxPipeMessageBytes) {
            send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                .generation = 0,
                .code = "invalid_argument",
                .message = "IPC message length out of bounds",
            });
            break;
        }

        std::string payload(msgLen, '\0');
        if (!read_exact_overlapped(pipe.h, payload.data(), msgLen, ioEvent.h, 5000, timedOut)) {
            break;
        }

        const auto reqOutcome = ipc::parse_request(payload);
        if (!reqOutcome) {
            send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                .generation = 0,
                .code = std::string(st::domain::to_string(reqOutcome.error().code)),
                .message = reqOutcome.error().safeMessage,
            });
            continue;
        }

        const auto& req = reqOutcome.value();
        if (std::holds_alternative<ipc::ShutdownRequest>(req)) {
            break;
        }

        if (std::holds_alternative<ipc::PingRequest>(req)) {
            if (!initRes) {
                send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                    .generation = 0,
                    .code = std::string(st::domain::to_string(initRes.error().code)),
                    .message = initRes.error().safeMessage,
                });
                break;
            }
            if (!send_response(pipe.h, ioEvent.h, ipc::PongResponse{
                    .model = engine.model_label(),
                    .initMs = engine.init_ms(),
                })) {
                break;
            }
            continue;
        }

        if (std::holds_alternative<ipc::RecognizeRequest>(req)) {
            const auto& r = std::get<ipc::RecognizeRequest>(req);
            if (!initRes) {
                send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                    .generation = r.generation,
                    .code = std::string(st::domain::to_string(initRes.error().code)),
                    .message = initRes.error().safeMessage,
                });
                continue;
            }

            const std::wstring wShm = utf8_to_wide(r.shmName);
            UniqueHandle hMap(OpenFileMappingW(FILE_MAP_READ, FALSE, wShm.c_str()));
            if (!hMap.h) {
                send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                    .generation = r.generation,
                    .code = "invalid_argument",
                    .message = "Failed to open shared memory mapping",
                });
                continue;
            }

            MappedViewGuard view;
            view.ptr = MapViewOfFile(hMap.h, FILE_MAP_READ, 0, 0, 0);
            if (!view.ptr) {
                send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                    .generation = r.generation,
                    .code = "invalid_argument",
                    .message = "Failed to map shared memory view",
                });
                continue;
            }

            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(view.ptr, &mbi, sizeof(mbi)) == 0) {
                send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                    .generation = r.generation,
                    .code = "invalid_argument",
                    .message = "VirtualQuery failed on shared memory",
                });
                continue;
            }

            const auto* hdr = static_cast<const ipc::ShmHeader*>(view.ptr);
            std::string valErr;
            if (!ipc::validate_shm_header(*hdr, mbi.RegionSize, r.width, r.height, r.strideBytes, r.generation, valErr)) {
                send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                    .generation = r.generation,
                    .code = "invalid_argument",
                    .message = valErr,
                });
                continue;
            }

            const auto* pixels = static_cast<const uint8_t*>(view.ptr) + sizeof(ipc::ShmHeader);
            const auto ocrRes = engine.recognize_bgra(
                pixels,
                hdr->width,
                hdr->height,
                hdr->strideBytes,
                [&](uint32_t boxCount) {
                    send_response(pipe.h, ioEvent.h, ipc::TextDetectedResponse{
                        .generation = r.generation,
                        .boxCount = boxCount,
                    });
                },
                nullptr,
                15000);

            if (!ocrRes) {
                st::domain::log_error("ocr_worker", "recognize_failed", ocrRes.error().safeMessage,
                                      std::string(st::domain::to_string(ocrRes.error().code)));
                send_response(pipe.h, ioEvent.h, ipc::ErrorResponse{
                    .generation = r.generation,
                    .code = std::string(st::domain::to_string(ocrRes.error().code)),
                    .message = ocrRes.error().safeMessage,
                });
            } else {
                st::domain::log_info("ocr_worker", "recognize_done",
                                     "OCR completed lines=" +
                                         std::to_string(ocrRes.value().lines.size()) +
                                         " elapsedMs=" +
                                         std::to_string(static_cast<int>(ocrRes.value().elapsedMs)));
                send_response(pipe.h, ioEvent.h, ipc::RecognizedResponse{
                    .generation = r.generation,
                    .lines = ocrRes.value().lines,
                    .elapsedMs = ocrRes.value().elapsedMs,
                });
            }
        }
    }

    st::domain::log_info("ocr_worker", "exit", "OcrWorker exiting cleanly");
    fileLogger->flush();
    return 0;
}
