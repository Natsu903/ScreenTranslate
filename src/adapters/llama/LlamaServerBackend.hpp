#pragma once

#include "domain/translation.hpp"

#include <wil/resource.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace st::adapters::llama {

/// Managed llama-server.exe inference backend implementing st::domain::IInferenceBackend.
class LlamaServerBackend final : public st::domain::IInferenceBackend,
                                 public st::domain::ITokenCounter {
public:
    LlamaServerBackend() = default;
    ~LlamaServerBackend() override;

    LlamaServerBackend(const LlamaServerBackend&) = delete;
    LlamaServerBackend& operator=(const LlamaServerBackend&) = delete;

    /// Resolves llama-server.exe from <exe dir>\runtime\llama\llama-server.exe,
    /// with dev fallback to E:\ai项目\translate\bin\llama\llama-server.exe.
    static std::filesystem::path ResolveLlamaServerPath();

    [[nodiscard]] st::domain::Outcome<void> start(
        const st::domain::ModelSnapshot& snapshot,
        st::domain::DeviceMode deviceMode,
        std::chrono::milliseconds timeout) override;

    void cancel_start() noexcept override;
    void stop() override;
    [[nodiscard]] bool is_ready() const noexcept override { return ready_.load(); }
    [[nodiscard]] bool is_cpu_fallback_active() const noexcept { return cpuFallbackActive_.load(); }

    [[nodiscard]] st::domain::Outcome<st::domain::TranslationResult> translate(
        const st::domain::TranslationRequest& request,
        std::function<void(std::string_view delta)> onDelta) override;

    /// Counts prompt tokens via POST /apply-template + POST /tokenize (§6.3).
    [[nodiscard]] st::domain::Outcome<int> count_tokens(
        const std::vector<st::domain::ChatMessage>& messages) override;

private:
    st::domain::Outcome<void> StartAttempt(
        const std::filesystem::path& serverExe,
        const std::filesystem::path& modelPath,
        const std::string& modelId,
        bool cpuMode,
        std::chrono::milliseconds timeout);

    void CleanupProcessResources();
    static void CleanupStaleApiKeyFiles();

    std::mutex lifecycleMutex_;
    std::atomic<bool> ready_{false};
    std::atomic<bool> cpuFallbackActive_{false};
    std::atomic<bool> startCancelRequested_{false};

    std::mutex activeProcMutex_;
    HANDLE activeJobRaw_{nullptr};
    HANDLE activeProcessRaw_{nullptr};
    DWORD activeProcessId_{0};

    wil::unique_handle jobHandle_;
    wil::unique_handle processHandle_;
    wil::unique_handle pipeReadHandle_;
    std::jthread pipeDrainThread_;

    std::uint16_t port_{0};
    std::string apiKey_;
    std::string activeModelId_;
    std::filesystem::path activeKeyFile_;
    std::string lastStderrTail_;
    std::mutex stderrMutex_;
};

}  // namespace st::adapters::llama
