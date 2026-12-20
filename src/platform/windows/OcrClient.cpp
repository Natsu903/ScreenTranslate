#include "OcrClient.hpp"
#include "PathUtils.hpp"
#include "adapters/ocr/OcrIpcProtocol.hpp"
#include "domain/logger.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

namespace st::platform::windows {

namespace ipc = st::adapters::ocr::ipc;

namespace {

bool CreateOwnerOnlySecurityAttributes(SECURITY_ATTRIBUTES& sa, PSECURITY_DESCRIPTOR& outSd) {
    outSd = nullptr;
    sa = SECURITY_ATTRIBUTES{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;OW)", SDDL_REVISION_1, &outSd, nullptr)) {
        sa.lpSecurityDescriptor = outSd;
        return true;
    }
    return false;
}

bool WriteExactOverlapped(HANDLE pipe, const void* data, DWORD bytesToWrite, DWORD timeoutMs) {
    wil::unique_handle evt(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!evt) {
        return false;
    }
    OVERLAPPED ov{};
    ov.hEvent = evt.get();

    DWORD written = 0;
    if (!::WriteFile(pipe, data, bytesToWrite, &written, &ov)) {
        if (::GetLastError() != ERROR_IO_PENDING) {
            return false;
        }
        const DWORD wr = ::WaitForSingleObject(evt.get(), timeoutMs);
        if (wr != WAIT_OBJECT_0) {
            ::CancelIoEx(pipe, &ov);
            return false;
        }
        if (!::GetOverlappedResult(pipe, &ov, &written, FALSE)) {
            return false;
        }
    }
    return written == bytesToWrite;
}

bool ReadExactOverlapped(HANDLE pipe, void* data, DWORD bytesToRead, DWORD timeoutMs,
                         std::stop_token stopToken) {
    auto* dst = static_cast<std::uint8_t*>(data);
    DWORD totalRead = 0;
    const auto start = std::chrono::steady_clock::now();

    while (totalRead < bytesToRead) {
        if (stopToken.stop_requested()) {
            return false;
        }
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
        if (elapsedMs >= timeoutMs) {
            return false;
        }

        wil::unique_handle evt(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!evt) {
            return false;
        }
        OVERLAPPED ov{};
        ov.hEvent = evt.get();

        DWORD chunk = 0;
        if (!::ReadFile(pipe, dst + totalRead, bytesToRead - totalRead, &chunk, &ov)) {
            if (::GetLastError() != ERROR_IO_PENDING) {
                return false;
            }
            for (;;) {
                if (stopToken.stop_requested()) {
                    ::CancelIoEx(pipe, &ov);
                    return false;
                }
                const auto nowElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - start)
                                            .count();
                if (nowElapsed >= timeoutMs) {
                    ::CancelIoEx(pipe, &ov);
                    return false;
                }
                const DWORD slice = static_cast<DWORD>(
                    std::min<long long>(50, static_cast<long long>(timeoutMs) - nowElapsed));
                const DWORD wr = ::WaitForSingleObject(evt.get(), slice);
                if (wr == WAIT_OBJECT_0) {
                    if (!::GetOverlappedResult(pipe, &ov, &chunk, FALSE)) {
                        return false;
                    }
                    break;
                }
                if (wr != WAIT_TIMEOUT) {
                    ::CancelIoEx(pipe, &ov);
                    return false;
                }
            }
        }
        if (chunk == 0) {
            return false;
        }
        totalRead += chunk;
    }
    return true;
}

}  // namespace

OcrClient::~OcrClient() {
    shutdown();
}

std::filesystem::path OcrClient::ResolveWorkerPath() {
    return GetExecutableDirectory() / L"runtime" / L"ocr" / L"OcrWorker.exe";
}

bool OcrClient::WritePipeMessage(const std::string& jsonUtf8, DWORD timeoutMs) {
    if (!pipeHandle_ || jsonUtf8.size() > ipc::kMaxPipeMessageBytes) {
        return false;
    }
    const std::uint32_t len = static_cast<std::uint32_t>(jsonUtf8.size());
    std::vector<std::uint8_t> frame(4 + len);
    std::memcpy(frame.data(), &len, 4);
    if (len > 0) {
        std::memcpy(frame.data() + 4, jsonUtf8.data(), len);
    }
    return WriteExactOverlapped(pipeHandle_.get(), frame.data(),
                                static_cast<DWORD>(frame.size()), timeoutMs);
}

bool OcrClient::ReadPipeMessage(std::string& outJsonUtf8, DWORD timeoutMs,
                                std::stop_token stopToken) {
    outJsonUtf8.clear();
    if (!pipeHandle_) {
        return false;
    }
    std::uint32_t len = 0;
    if (!ReadExactOverlapped(pipeHandle_.get(), &len, 4, timeoutMs, stopToken)) {
        return false;
    }
    if (len == 0 || len > ipc::kMaxPipeMessageBytes) {
        return false;
    }
    outJsonUtf8.resize(len);
    return ReadExactOverlapped(pipeHandle_.get(), outJsonUtf8.data(), len, timeoutMs, stopToken);
}

bool OcrClient::EnsureWorkerRunning(std::string& outErrorCode, std::string& outErrorMsg) {
    if (processHandle_ && pipeHandle_ &&
        ::WaitForSingleObject(processHandle_.get(), 0) == WAIT_TIMEOUT) {
        return true;
    }

    StopWorkerLocked();

    const auto workerExe = ResolveWorkerPath();
    std::error_code ec;
    if (!std::filesystem::exists(workerExe, ec)) {
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "OcrWorker.exe was not found in runtime/ocr.";
        return false;
    }

    const std::uint64_t seq = ++seqCounter_;
    const std::string pipeNameUtf8 = ipc::make_pipe_name(::GetCurrentProcessId(), seq);
    const std::wstring pipeNameWide = Utf8ToWide(pipeNameUtf8);

    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    CreateOwnerOnlySecurityAttributes(sa, sd);

    wil::unique_handle pipe(::CreateNamedPipeW(
        pipeNameWide.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1,
        65536,
        65536,
        kInitTimeoutMs,
        sd ? &sa : nullptr));

    if (sd) {
        ::LocalFree(sd);
    }

    if (!pipe) {
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "Failed to create OCR control named pipe.";
        return false;
    }

    wil::unique_handle job(::CreateJobObjectW(nullptr, nullptr));
    if (!job) {
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "Failed to create OCR Job Object.";
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    ::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));

    wil::unique_handle connectEvt(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!connectEvt) {
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "Failed to create OCR connect event.";
        st::domain::log_error("ocr", "connect_event_failed", outErrorMsg, outErrorCode);
        return false;
    }
    OVERLAPPED connectOv{};
    connectOv.hEvent = connectEvt.get();
    BOOL connectedNow = ::ConnectNamedPipe(pipe.get(), &connectOv);
    const DWORD connectErr = ::GetLastError();
    if (!connectedNow && connectErr != ERROR_IO_PENDING && connectErr != ERROR_PIPE_CONNECTED) {
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "ConnectNamedPipe failed.";
        st::domain::log_error("ocr", "connect_pipe_failed", outErrorMsg, outErrorCode);
        return false;
    }
    if (connectErr == ERROR_PIPE_CONNECTED) {
        ::SetEvent(connectEvt.get());
    }

    std::wstring cmd = L"\"" + workerExe.wstring() + L"\" --pipe \"" + pipeNameWide + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(workerExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                          workerExe.parent_path().c_str(), &si, &pi)) {
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "Failed to launch OcrWorker.exe.";
        st::domain::log_error("ocr", "worker_spawn_failed", outErrorMsg, outErrorCode);
        return false;
    }

    st::domain::log_audit("ocr", "worker_spawned",
                          "Spawned OcrWorker.exe pid=" + std::to_string(pi.dwProcessId));

    wil::unique_handle proc(pi.hProcess);
    wil::unique_handle thread(pi.hThread);
    if (!::AssignProcessToJobObject(job.get(), proc.get())) {
        ::TerminateProcess(proc.get(), 1);
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "Failed to assign OcrWorker.exe to Job Object.";
        return false;
    }
    ::ResumeThread(thread.get());
    thread.reset();

    HANDLE waitHandles[2] = {connectEvt.get(), proc.get()};
    const DWORD wr = ::WaitForMultipleObjects(2, waitHandles, FALSE, kInitTimeoutMs);
    if (wr != WAIT_OBJECT_0) {
        ::CancelIoEx(pipe.get(), &connectOv);
        ::TerminateProcess(proc.get(), 1);
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "OcrWorker.exe failed to connect within initialization timeout.";
        return false;
    }

    jobHandle_ = std::move(job);
    processHandle_ = std::move(proc);
    pipeHandle_ = std::move(pipe);

    // Handshake: PingRequest -> PongResponse
    if (!WritePipeMessage(ipc::serialize_request(ipc::PingRequest{}), kInitTimeoutMs)) {
        StopWorkerLocked();
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "Failed to send ping to OcrWorker.exe.";
        return false;
    }

    std::string pongJson;
    if (!ReadPipeMessage(pongJson, kInitTimeoutMs, {})) {
        StopWorkerLocked();
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "OcrWorker.exe initialization failed or timed out.";
        return false;
    }

    auto parsed = ipc::parse_response(pongJson);
    if (!parsed.has_value()) {
        StopWorkerLocked();
        outErrorCode = "ocr_model_missing";
        outErrorMsg = parsed.error().safeMessage;
        return false;
    }
    if (const auto* err = std::get_if<ipc::ErrorResponse>(&parsed.value())) {
        StopWorkerLocked();
        outErrorCode = err->code;
        outErrorMsg = err->message;
        return false;
    }
    const auto* pong = std::get_if<ipc::PongResponse>(&parsed.value());
    if (!pong) {
        StopWorkerLocked();
        outErrorCode = "ocr_model_missing";
        outErrorMsg = "Unexpected handshake response from OcrWorker.exe.";
        st::domain::log_error("ocr", "worker_handshake_failed", outErrorMsg, outErrorCode);
        return false;
    }

    st::domain::log_info("ocr", "worker_ready",
                         "OcrWorker ready model=" + pong->model +
                             " initMs=" + std::to_string(pong->initMs));
    return true;
}

void OcrClient::StopWorkerLocked() {
    if (pipeHandle_) {
        if (processHandle_ && ::WaitForSingleObject(processHandle_.get(), 0) == WAIT_TIMEOUT) {
            WritePipeMessage(ipc::serialize_request(ipc::ShutdownRequest{}), 500);
        }
        pipeHandle_.reset();
    }
    if (processHandle_) {
        if (::WaitForSingleObject(processHandle_.get(), 1500) != WAIT_OBJECT_0) {
            st::domain::log_audit("ocr", "worker_force_terminated",
                                  "Terminating unresponsive OcrWorker.exe");
            ::TerminateProcess(processHandle_.get(), 0);
            ::WaitForSingleObject(processHandle_.get(), 1500);
        } else {
            st::domain::log_info("ocr", "worker_stopped", "OcrWorker.exe exited cleanly");
        }
        processHandle_.reset();
    }
    jobHandle_.reset();
}

void OcrClient::shutdown() {
    std::lock_guard lock(mutex_);
    StopWorkerLocked();
}

st::domain::Outcome<st::domain::OcrResult> OcrClient::recognize(
    const st::domain::OcrRequest& request,
    const std::function<void(std::size_t boxCount)>& onTextDetected) {
    if (!request.region || request.region->width == 0 || request.region->height == 0 ||
        request.region->bgra.empty()) {
        return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::InvalidArgument, "ocr.recognize", false,
            "Captured region is empty."});
    }

    const std::size_t pixelBytes =
        static_cast<std::size_t>(request.region->height) * request.region->strideBytes;
    if (sizeof(ipc::ShmHeader) + pixelBytes > ipc::kMaxShmBytes ||
        request.region->bgra.size() < pixelBytes) {
        return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::InvalidArgument, "ocr.recognize", false,
            "Captured region exceeds OCR pixel budget."});
    }

    std::lock_guard lock(mutex_);
    if (request.stopToken.stop_requested()) {
        return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Cancelled, "ocr.recognize", false, "OCR cancelled."});
    }

    std::string errCode;
    std::string errMsg;
    if (!EnsureWorkerRunning(errCode, errMsg)) {
        return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::OcrModelMissing, "ocr.start", true, errMsg});
    }

    const std::uint64_t seq = ++seqCounter_;
    const std::string shmNameUtf8 = ipc::make_shm_name(::GetCurrentProcessId(), seq);
    const std::wstring shmNameWide = Utf8ToWide(shmNameUtf8);
    const std::size_t totalShmBytes = sizeof(ipc::ShmHeader) + pixelBytes;

    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    CreateOwnerOnlySecurityAttributes(sa, sd);

    wil::unique_handle shmHandle(::CreateFileMappingW(
        INVALID_HANDLE_VALUE, sd ? &sa : nullptr, PAGE_READWRITE,
        static_cast<DWORD>((totalShmBytes >> 32) & 0xFFFFFFFF),
        static_cast<DWORD>(totalShmBytes & 0xFFFFFFFF),
        shmNameWide.c_str()));

    if (sd) {
        ::LocalFree(sd);
    }

    if (!shmHandle) {
        return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::OcrModelMissing, "ocr.shm", true,
            "Failed to create OCR shared memory mapping."});
    }

    void* view = ::MapViewOfFile(shmHandle.get(), FILE_MAP_WRITE, 0, 0, totalShmBytes);
    if (!view) {
        return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::OcrModelMissing, "ocr.shm", true,
            "Failed to map OCR shared memory."});
    }

    ipc::ShmHeader hdr{};
    hdr.width = request.region->width;
    hdr.height = request.region->height;
    hdr.strideBytes = request.region->strideBytes;
    hdr.generation = request.generation;
    std::memcpy(view, &hdr, sizeof(hdr));
    std::memcpy(static_cast<std::uint8_t*>(view) + sizeof(hdr), request.region->bgra.data(),
                pixelBytes);
    ::UnmapViewOfFile(view);

    ipc::RecognizeRequest recReq;
    recReq.generation = request.generation;
    recReq.shmName = shmNameUtf8;
    recReq.width = request.region->width;
    recReq.height = request.region->height;
    recReq.strideBytes = request.region->strideBytes;

    if (!WritePipeMessage(ipc::serialize_request(recReq), kRecognizeTimeoutMs)) {
        StopWorkerLocked();
        return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::OcrModelMissing, "ocr.ipc", true,
            "Failed to send OCR request to worker."});
    }

    for (;;) {
        std::string respJson;
        if (!ReadPipeMessage(respJson, kRecognizeTimeoutMs, request.stopToken)) {
            const bool cancelled = request.stopToken.stop_requested();
            StopWorkerLocked();
            return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
                cancelled ? st::domain::ErrorCode::Cancelled : st::domain::ErrorCode::Timeout,
                "ocr.ipc", !cancelled,
                cancelled ? "OCR cancelled." : "OCR recognition timed out."});
        }

        auto parsed = ipc::parse_response(respJson);
        if (!parsed.has_value()) {
            return st::domain::Outcome<st::domain::OcrResult>::fail(parsed.error());
        }

        if (const auto* td = std::get_if<ipc::TextDetectedResponse>(&parsed.value())) {
            if (td->generation == request.generation && td->boxCount > 0 && onTextDetected) {
                onTextDetected(td->boxCount);
            }
            continue;
        }

        if (const auto* err = std::get_if<ipc::ErrorResponse>(&parsed.value())) {
            return st::domain::Outcome<st::domain::OcrResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::OcrModelMissing, "ocr.worker", true, err->message});
        }

        if (const auto* rec = std::get_if<ipc::RecognizedResponse>(&parsed.value())) {
            st::domain::OcrResult result;
            result.generation = rec->generation;
            result.elapsedMs = static_cast<int>(rec->elapsedMs);
            for (const auto& l : rec->lines) {
                st::domain::OcrLine line;
                line.text = l.text;
                line.box = st::domain::PhysicalRect{
                    static_cast<int32_t>(l.box.x), static_cast<int32_t>(l.box.y),
                    static_cast<int32_t>(l.box.x + l.box.w),
                    static_cast<int32_t>(l.box.y + l.box.h)};
                line.confidence = l.confidence;
                line.lowConfidence = l.lowConfidence;
                result.lines.push_back(std::move(line));
            }
            return st::domain::Outcome<st::domain::OcrResult>::ok(std::move(result));
        }
    }
}

}  // namespace st::platform::windows
