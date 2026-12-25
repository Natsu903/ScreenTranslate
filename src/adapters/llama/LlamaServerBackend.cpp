#include "LlamaServerBackend.hpp"
#include "LlamaHttpClient.hpp"
#include "domain/logger.hpp"
#include "platform/windows/PathUtils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <iomanip>
#include <sstream>

#pragma comment(lib, "bcrypt.lib")

namespace st::adapters::llama {

namespace json = boost::json;
using st::platform::windows::GetAppLocalDataDirectory;
using st::platform::windows::GetExecutableDirectory;
using st::platform::windows::Utf8ToWide;
using st::platform::windows::WideToUtf8;

namespace {

std::string GenerateRandomHexKey(std::size_t numBytes = 32) {
    std::vector<std::uint8_t> buf(numBytes);
    if (!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()),
                                          BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return "st-fallback-session-key";
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(numBytes * 2);
    for (std::uint8_t b : buf) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::filesystem::path GetTempKeyDirectory() {
    return GetAppLocalDataDirectory() / L"tmp";
}

bool WriteRestrictedApiKeyFile(const std::filesystem::path& path, const std::string& key) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;

    // Owner-only full access DACL (protected)
    if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;OW)", SDDL_REVISION_1, &sd, nullptr)) {
        sa.lpSecurityDescriptor = sd;
    }

    wil::unique_hfile file(::CreateFileW(
        path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, sd ? &sa : nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));

    if (sd) {
        ::LocalFree(sd);
    }

    if (!file) {
        return false;
    }

    DWORD written = 0;
    const BOOL ok = ::WriteFile(file.get(), key.data(), static_cast<DWORD>(key.size()),
                                &written, nullptr);
    return ok && written == key.size();
}

std::wstring QuoteArg(std::wstring_view arg) {
    std::wstring out = L"\"";
    for (wchar_t ch : arg) {
        if (ch == L'"') {
            out.append(L"\\\"");
        } else {
            out.push_back(ch);
        }
    }
    out.push_back(L'"');
    return out;
}

}  // namespace

LlamaServerBackend::~LlamaServerBackend() {
    stop();
}

std::filesystem::path LlamaServerBackend::ResolveLlamaServerPath() {
    std::error_code ec;

    // 1. Explicit environment variable override.
    wchar_t envBuf[MAX_PATH * 4]{};
    const DWORD envLen = ::GetEnvironmentVariableW(
        L"ST_LLAMA_SERVER_PATH", envBuf, static_cast<DWORD>(std::size(envBuf)));
    if (envLen > 0 && envLen < std::size(envBuf)) {
        const std::filesystem::path envPath(envBuf);
        if (std::filesystem::exists(envPath, ec)) {
            return envPath;
        }
    }

    // 2. Bundled portable runtime next to executable.
    const auto localRuntime = GetExecutableDirectory() / L"runtime" / L"llama" / L"llama-server.exe";
    if (std::filesystem::exists(localRuntime, ec)) {
        return localRuntime;
    }

#if defined(_DEBUG) || (defined(ST_DEV_FALLBACK_PATHS) && ST_DEV_FALLBACK_PATHS)
    // 3. Development-only fallback (disabled in Release unless ST_ENABLE_DEV_FALLBACKS=ON).
    const std::filesystem::path devFallback(L"E:\\ai项目\\translate\\bin\\llama\\llama-server.exe");
    if (std::filesystem::exists(devFallback, ec)) {
        return devFallback;
    }
#endif
    return localRuntime;
}

void LlamaServerBackend::CleanupStaleApiKeyFiles() {
    const auto dir = GetTempKeyDirectory();
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        return;
    }
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const auto name = entry.path().filename().wstring();
        if (name.rfind(L"llama_key_", 0) == 0) {
            std::filesystem::remove(entry.path(), ec);
        }
    }
}

void LlamaServerBackend::cancel_start() noexcept {
    startCancelRequested_.store(true, std::memory_order_release);
    std::lock_guard lock(activeProcMutex_);
    if (activeJobRaw_ != nullptr) {
        ::TerminateJobObject(activeJobRaw_, 0);
    }
    if (activeProcessRaw_ != nullptr) {
        ::TerminateProcess(activeProcessRaw_, 0);
    }
}

st::domain::Outcome<void> LlamaServerBackend::start(const st::domain::ModelSnapshot& snapshot,
                                                    st::domain::DeviceMode deviceMode,
                                                    std::chrono::milliseconds timeout) {
    std::lock_guard lock(lifecycleMutex_);
    startCancelRequested_.store(false, std::memory_order_release);
    if (ready_.load()) {
        return st::domain::Outcome<void>::ok();
    }

    CleanupStaleApiKeyFiles();

    const auto serverExe = ResolveLlamaServerPath();
    std::error_code ec;
    if (!std::filesystem::exists(serverExe, ec)) {
        st::domain::log_error("llama", "server_exe_missing",
                              "llama-server.exe not found in runtime/llama", "model_load_failed");
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.start", false,
            "llama-server.exe was not found in runtime/llama."});
    }

    const auto modelPath = std::filesystem::path(Utf8ToWide(snapshot.resolvedDirectory)) /
                           Utf8ToWide(snapshot.fileName);
    if (snapshot.fileName.empty() || !std::filesystem::exists(modelPath, ec)) {
        st::domain::log_error("llama", "model_file_missing",
                              "Selected GGUF model file does not exist: " + snapshot.fileName,
                              "model_not_found");
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelNotFound, "llama.start", false,
            "Selected GGUF model file does not exist."});
    }

    if (startCancelRequested_.load(std::memory_order_acquire)) {
        CleanupProcessResources();
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Cancelled, "llama.start", false,
            "Model startup cancelled."});
    }

    const std::string modelId = snapshot.modelId.empty() ? snapshot.fileName : snapshot.modelId;
    const bool forceCpu = (deviceMode == st::domain::DeviceMode::Cpu);
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    auto outcome = StartAttempt(serverExe, modelPath, modelId, forceCpu, timeout);
    if (outcome.has_value()) {
        cpuFallbackActive_.store(forceCpu);
        return outcome;
    }

    if (startCancelRequested_.load(std::memory_order_acquire) ||
        outcome.error().code == st::domain::ErrorCode::Cancelled) {
        CleanupProcessResources();
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Cancelled, "llama.start", false,
            "Model startup cancelled."});
    }

    // Automatic mode: 1x GPU -> CPU fallback (§6.1) sharing the same total startup deadline.
    if (deviceMode == st::domain::DeviceMode::Automatic &&
        outcome.error().code != st::domain::ErrorCode::ModelNotFound &&
        outcome.error().code != st::domain::ErrorCode::ModelInvalid) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            st::domain::log_warn("llama", "gpu_fallback_budget_exhausted",
                                 "GPU llama-server startup failed and no startup timeout budget remains for CPU fallback",
                                 "timeout");
            CleanupProcessResources();
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Timeout, "llama.start", true,
                "Startup timeout exhausted before CPU fallback could begin."});
        }
        st::domain::log_warn("llama", "gpu_fallback_to_cpu",
                             "GPU llama-server startup failed (" + outcome.error().safeMessage +
                                 "); retrying on CPU with " +
                                 std::to_string(remaining.count()) + "ms remaining",
                             std::string(st::domain::to_string(outcome.error().code)));
        CleanupProcessResources();
        if (startCancelRequested_.load(std::memory_order_acquire)) {
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "llama.start", false,
                "Model startup cancelled."});
        }
        auto cpuOutcome = StartAttempt(serverExe, modelPath, modelId, true, remaining);
        if (cpuOutcome.has_value()) {
            cpuFallbackActive_.store(true);
            return cpuOutcome;
        }
        CleanupProcessResources();
        return cpuOutcome;
    }

    CleanupProcessResources();
    return outcome;
}

st::domain::Outcome<void> LlamaServerBackend::StartAttempt(
    const std::filesystem::path& serverExe,
    const std::filesystem::path& modelPath,
    const std::string& modelId,
    bool cpuMode,
    std::chrono::milliseconds timeout) {
    const auto startTime = std::chrono::steady_clock::now();
    const auto deadline = startTime + timeout;
    auto makeCancelled = [this]() {
        CleanupProcessResources();
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Cancelled, "llama.start", false,
            "Model startup cancelled."});
    };

    for (int portRetry = 0; portRetry < 3; ++portRetry) {
        if (startCancelRequested_.load(std::memory_order_acquire)) {
            return makeCancelled();
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            CleanupProcessResources();
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Timeout, "llama.start", true,
                "llama-server startup timeout budget exhausted."});
        }
        CleanupProcessResources();

        const std::uint16_t port = LlamaHttpClient::PickEphemeralLoopbackPort();
        if (port == 0) {
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
                "Failed to allocate ephemeral loopback port."});
        }

        const std::string apiKey = GenerateRandomHexKey(32);
        const auto keyFile = GetTempKeyDirectory() /
                             (L"llama_key_" + std::to_wstring(::GetCurrentProcessId()) +
                              L"_" + std::to_wstring(portRetry) + L".txt");
        if (!WriteRestrictedApiKeyFile(keyFile, apiKey)) {
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
                "Failed to write restricted session key file."});
        }
        activeKeyFile_ = keyFile;

        // Create non-inheritable Job Object with KILL_ON_JOB_CLOSE (§6.1)
        wil::unique_handle job(::CreateJobObjectW(nullptr, nullptr));
        if (!job) {
            CleanupProcessResources();
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
                "Failed to create Job Object."});
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jeli,
                                       sizeof(jeli))) {
            CleanupProcessResources();
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
                "Failed to configure Job Object."});
        }

        // Create pipe for stdout/stderr draining
        SECURITY_ATTRIBUTES pipeSa{};
        pipeSa.nLength = sizeof(pipeSa);
        pipeSa.bInheritHandle = TRUE;
        wil::unique_handle pipeRead;
        wil::unique_handle pipeWrite;
        if (!::CreatePipe(&pipeRead, &pipeWrite, &pipeSa, 0)) {
            CleanupProcessResources();
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
                "Failed to create output pipe."});
        }
        ::SetHandleInformation(pipeRead.get(), HANDLE_FLAG_INHERIT, 0);

        std::wstring cmd = QuoteArg(serverExe.wstring());
        cmd += L" -m " + QuoteArg(modelPath.wstring());
        cmd += L" -a " + QuoteArg(Utf8ToWide(modelId));
        cmd += L" --host 127.0.0.1 --port " + std::to_wstring(port);
        cmd += L" --jinja -c 4096 -np 1";
        if (cpuMode) {
            cmd += L" --device none -ngl 0 -fit off -fa auto -ctk f16 -ctv f16 -t 6 -tb 8";
        } else {
            cmd += L" -ngl auto -fit on -fitt 1024 -fa on -ctk q8_0 -ctv q8_0";
        }
        cmd += L" --offline --no-webui --no-slots --no-context-shift --no-warmup --cache-ram 0";
        cmd += L" --api-key-file " + QuoteArg(keyFile.wstring());

        if (startCancelRequested_.load(std::memory_order_acquire)) {
            return makeCancelled();
        }

        SIZE_T attrSize = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
        std::vector<std::uint8_t> attrBuf(attrSize);
        auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
        HANDLE inheritHandles[] = {pipeWrite.get()};

        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdOutput = pipeWrite.get();
        si.StartupInfo.hStdError = pipeWrite.get();

        if (::InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
            ::UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                        inheritHandles, sizeof(inheritHandles), nullptr, nullptr);
            si.lpAttributeList = attrList;
        }

        PROCESS_INFORMATION pi{};
        const BOOL created = ::CreateProcessW(
            serverExe.c_str(),
            cmd.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
            nullptr,
            serverExe.parent_path().c_str(),
            &si.StartupInfo,
            &pi);

        if (si.lpAttributeList) {
            ::DeleteProcThreadAttributeList(si.lpAttributeList);
        }
        pipeWrite.reset();

        if (!created) {
            st::domain::log_error("llama", "spawn_failed",
                                  "CreateProcessW failed for llama-server.exe", "model_load_failed");
            CleanupProcessResources();
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
                "CreateProcessW failed for llama-server.exe."});
        }

        st::domain::log_audit("llama", "server_spawned",
                              "Spawned llama-server pid=" + std::to_string(pi.dwProcessId) +
                                  " model=" + WideToUtf8(modelPath.filename().wstring()) +
                                  " device=" + (cpuMode ? "cpu" : "gpu") +
                                  " port=" + std::to_string(port));

        wil::unique_handle proc(pi.hProcess);
        wil::unique_handle thread(pi.hThread);

        if (!::AssignProcessToJobObject(job.get(), proc.get())) {
            ::TerminateProcess(proc.get(), 1);
            ::WaitForSingleObject(proc.get(), 3000);
            CleanupProcessResources();
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
                "Failed to assign llama-server to Job Object."});
        }

        jobHandle_ = std::move(job);
        processHandle_ = std::move(proc);
        pipeReadHandle_ = std::move(pipeRead);
        {
            std::lock_guard procLock(activeProcMutex_);
            activeJobRaw_ = jobHandle_.get();
            activeProcessRaw_ = processHandle_.get();
            activeProcessId_ = pi.dwProcessId;
        }
        port_ = port;
        apiKey_ = apiKey;
        activeModelId_ = modelId;

        if (startCancelRequested_.load(std::memory_order_acquire)) {
            thread.reset();
            return makeCancelled();
        }

        ::ResumeThread(thread.get());
        thread.reset();

        {
            std::lock_guard errLock(stderrMutex_);
            lastStderrTail_.clear();
        }

        pipeDrainThread_ = std::jthread([this](std::stop_token st) {
            std::array<char, 2048> buf{};
            DWORD bytesRead = 0;
            while (!st.stop_requested() && pipeReadHandle_ &&
                   ::ReadFile(pipeReadHandle_.get(), buf.data(),
                              static_cast<DWORD>(buf.size()), &bytesRead, nullptr) &&
                   bytesRead > 0) {
                std::lock_guard errLock(stderrMutex_);
                lastStderrTail_.append(buf.data(), bytesRead);
                if (lastStderrTail_.size() > 4096) {
                    lastStderrTail_.erase(0, lastStderrTail_.size() - 4096);
                }
            }
        });

        // Poll GET /health with tight 15 -> 40ms backoff for fast warm wakeup & cancellation.
        int backoffMs = 15;
        bool bindFailed = false;
        while (std::chrono::steady_clock::now() < deadline) {
            if (startCancelRequested_.load(std::memory_order_acquire)) {
                return makeCancelled();
            }
            if (::WaitForSingleObject(processHandle_.get(), 0) == WAIT_OBJECT_0) {
                if (startCancelRequested_.load(std::memory_order_acquire)) {
                    return makeCancelled();
                }
                std::lock_guard errLock(stderrMutex_);
                if (lastStderrTail_.find("bind") != std::string::npos ||
                    lastStderrTail_.find("address already in use") != std::string::npos) {
                    bindFailed = true;
                }
                break;
            }

            const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (remainingMs.count() <= 0) {
                break;
            }
            const auto probeTimeout = std::min<std::chrono::milliseconds>(
                std::chrono::milliseconds(300), remainingMs);
            auto health = LlamaHttpClient::GetHealth(port_, apiKey_, probeTimeout);
            if (startCancelRequested_.load(std::memory_order_acquire)) {
                return makeCancelled();
            }
            if (health.has_value() && health.value().httpStatus == 200 &&
                health.value().status == "ok") {
                // Delete key file immediately once backend has read it (§6.1)
                std::error_code ec;
                if (!activeKeyFile_.empty()) {
                    std::filesystem::remove(activeKeyFile_, ec);
                    if (ec) {
                        st::domain::log_warn("llama", "keyfile_cleanup_failed",
                                             "Failed to remove temporary llama key file");
                    }
                    activeKeyFile_.clear();
                }

                auto verify = LlamaHttpClient::VerifyModelLoaded(
                    port_, apiKey_, activeModelId_, std::chrono::milliseconds(2000));
                if (startCancelRequested_.load(std::memory_order_acquire)) {
                    return makeCancelled();
                }
                if (!verify.has_value()) {
                    st::domain::log_error("llama", "verify_model_failed",
                                          verify.error().safeMessage,
                                          std::string(st::domain::to_string(verify.error().code)));
                    return verify;
                }

                if (startCancelRequested_.load(std::memory_order_acquire)) {
                    return makeCancelled();
                }

                const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - startTime)
                                           .count();
                st::domain::log_info("llama", "server_ready",
                                     "llama-server ready modelId=" + activeModelId_ +
                                         " mode=" + (cpuMode ? "cpu" : "gpu") +
                                         " elapsedMs=" + std::to_string(elapsedMs));
                ready_.store(true);
                return st::domain::Outcome<void>::ok();
            }

            ::Sleep(static_cast<DWORD>(backoffMs));
            backoffMs = std::min(40, backoffMs * 2);
        }

        if (startCancelRequested_.load(std::memory_order_acquire)) {
            return makeCancelled();
        }

        if (bindFailed && portRetry < 2 && std::chrono::steady_clock::now() < deadline) {
            continue;
        }

        st::domain::log_error("llama", "startup_timeout",
                              "llama-server failed to become healthy within startup timeout",
                              "timeout");
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Timeout, "llama.start", true,
            "llama-server failed to become healthy within startup timeout."});
    }

    return st::domain::Outcome<void>::fail(st::domain::DomainError{
        st::domain::ErrorCode::ModelLoadFailed, "llama.start", true,
        "llama-server failed to bind loopback port after retries."});
}

void LlamaServerBackend::stop() {
    cancel_start();
    std::lock_guard lock(lifecycleMutex_);
    ready_.store(false);
    CleanupProcessResources();
}

void LlamaServerBackend::CleanupProcessResources() {
    DWORD pid = 0;
    {
        std::lock_guard procLock(activeProcMutex_);
        activeJobRaw_ = nullptr;
        activeProcessRaw_ = nullptr;
        pid = activeProcessId_;
        activeProcessId_ = 0;
    }

    if (jobHandle_) {
        ::TerminateJobObject(jobHandle_.get(), 0);
    }

    if (processHandle_) {
        const bool stillAlive =
            (::WaitForSingleObject(processHandle_.get(), 0) != WAIT_OBJECT_0);
        if (stillAlive) {
            st::domain::log_audit("llama", "server_terminated",
                                  "Terminating llama-server process pid=" + std::to_string(pid));
            ::TerminateProcess(processHandle_.get(), 0);
        }
        const DWORD wr = ::WaitForSingleObject(processHandle_.get(), 5000);
        if (!stillAlive && pid != 0) {
            st::domain::log_audit("llama", "server_terminated",
                                  "Terminated llama-server process pid=" + std::to_string(pid));
        }
        if (wr != WAIT_OBJECT_0) {
            st::domain::log_warn("llama", "server_terminate_timeout",
                                 "Timed out waiting for llama-server process exit pid=" +
                                     std::to_string(pid));
        }
    }

    if (pipeDrainThread_.joinable()) {
        pipeDrainThread_.request_stop();
        (void)::CancelSynchronousIo(static_cast<HANDLE>(pipeDrainThread_.native_handle()));
        pipeDrainThread_.join();
    }

    pipeReadHandle_.reset();
    processHandle_.reset();
    jobHandle_.reset();

    if (!activeKeyFile_.empty()) {
        std::error_code ec;
        std::filesystem::remove(activeKeyFile_, ec);
        activeKeyFile_.clear();
    }
    port_ = 0;
    apiKey_.clear();
}

st::domain::Outcome<int> LlamaServerBackend::count_tokens(
    const std::vector<st::domain::ChatMessage>& messages) {
    if (!ready_.load() || port_ == 0) {
        return st::domain::Outcome<int>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.tokenize", true,
            "Backend is not ready."});
    }

    json::array msgArr;
    for (const auto& m : messages) {
        json::object obj;
        obj["role"] = m.role;
        obj["content"] = m.content;
        msgArr.push_back(std::move(obj));
    }

    auto tmpl = LlamaHttpClient::ApplyTemplate(port_, apiKey_, msgArr, std::chrono::seconds(5));
    if (!tmpl.has_value()) {
        return st::domain::Outcome<int>::fail(tmpl.error());
    }
    return LlamaHttpClient::TokenizeCount(port_, apiKey_, tmpl.value(), std::chrono::seconds(5));
}

st::domain::Outcome<st::domain::TranslationResult> LlamaServerBackend::translate(
    const st::domain::TranslationRequest& request,
    std::function<void(std::string_view delta)> onDelta) {
    if (!ready_.load() || port_ == 0) {
        return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
            st::domain::ErrorCode::ModelLoadFailed, "llama.translate", true,
            "Inference backend is not ready."});
    }

    json::array msgArr;
    if (const auto* text = std::get_if<std::string>(&request.payload)) {
        json::object userMsg;
        userMsg["role"] = "user";
        userMsg["content"] =
            "将以下文本翻译为" + request.targetLanguage +
            "，注意只需要输出翻译后的结果，不要额外解释：\n\n" + *text;
        msgArr.push_back(std::move(userMsg));
    } else if (const auto* msgs = std::get_if<std::vector<st::domain::ChatMessage>>(&request.payload)) {
        for (const auto& m : *msgs) {
            json::object obj;
            obj["role"] = m.role;
            obj["content"] = m.content;
            msgArr.push_back(std::move(obj));
        }
    }

    json::object body;
    body["model"] = activeModelId_;
    body["messages"] = std::move(msgArr);
    body["temperature"] = request.temperature.value_or(0.2);
    body["top_p"] = request.topP.value_or(0.6);
    if (request.source != st::domain::RequestSource::LocalApi) {
        body["top_k"] = 20;
        body["repeat_penalty"] = 1.05;
    }
    body["max_tokens"] = request.maxTokens.value_or(2048);
    body["stream"] = request.stream;

    return LlamaHttpClient::ChatCompletions(
        port_, apiKey_, body, request.requestId, request.stopToken, request.deadline,
        std::move(onDelta));
}

}  // namespace st::adapters::llama
