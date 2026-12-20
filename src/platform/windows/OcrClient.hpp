#pragma once

#include "domain/ocr.hpp"

#include <wil/resource.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace st::platform::windows {

/// Managed OcrWorker.exe client implementing st::domain::IOcrEngine (§8.3).
/// Communicates via user-ACL named pipe + read-only shared memory inside a
/// KILL_ON_JOB_CLOSE Job Object.
class OcrClient final : public st::domain::IOcrEngine {
public:
    static constexpr DWORD kInitTimeoutMs = 10000;
    static constexpr DWORD kRecognizeTimeoutMs = 15000;

    OcrClient() = default;
    ~OcrClient() override;

    OcrClient(const OcrClient&) = delete;
    OcrClient& operator=(const OcrClient&) = delete;

    static std::filesystem::path ResolveWorkerPath();

    [[nodiscard]] st::domain::Outcome<st::domain::OcrResult> recognize(
        const st::domain::OcrRequest& request,
        const std::function<void(std::size_t boxCount)>& onTextDetected) override;

    void shutdown() override;

private:
    bool EnsureWorkerRunning(std::string& outErrorCode, std::string& outErrorMsg);
    void StopWorkerLocked();

    bool WritePipeMessage(const std::string& jsonUtf8, DWORD timeoutMs);
    bool ReadPipeMessage(std::string& outJsonUtf8, DWORD timeoutMs, std::stop_token stopToken);

    std::mutex mutex_;
    wil::unique_handle jobHandle_;
    wil::unique_handle processHandle_;
    wil::unique_handle pipeHandle_;
    std::atomic<std::uint64_t> seqCounter_{0};
};

}  // namespace st::platform::windows
