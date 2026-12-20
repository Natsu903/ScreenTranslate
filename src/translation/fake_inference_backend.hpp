#pragma once

#include "domain/translation.hpp"

#include <atomic>
#include <string>

namespace st::translation {

// Deterministic fake inference backend for M0 unit tests and host wiring.
class FakeInferenceBackend final : public st::domain::IInferenceBackend {
public:
    void set_fail_on_start(bool fail) noexcept { failOnStart_ = fail; }
    void set_canned_response(std::string text) { cannedResponse_ = std::move(text); }
    [[nodiscard]] int start_count() const noexcept { return startCount_.load(); }
    [[nodiscard]] int stop_count() const noexcept { return stopCount_.load(); }

    [[nodiscard]] st::domain::Outcome<void> start(
        const st::domain::ModelSnapshot& snapshot,
        st::domain::DeviceMode /*deviceMode*/,
        std::chrono::milliseconds /*timeout*/) override {
        ++startCount_;
        if (failOnStart_ || snapshot.fileName.empty()) {
            ready_ = false;
            return st::domain::Outcome<void>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed,
                "fake.start",
                true,
                "Fake backend configured to fail on start."});
        }
        ready_ = true;
        return st::domain::Outcome<void>::ok();
    }

    void stop() override {
        ++stopCount_;
        ready_ = false;
    }

    [[nodiscard]] bool is_ready() const noexcept override {
        return ready_.load();
    }

    [[nodiscard]] st::domain::Outcome<st::domain::TranslationResult> translate(
        const st::domain::TranslationRequest& request,
        std::function<void(std::string_view delta)> onDelta) override {
        if (!ready_) {
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::ModelLoadFailed,
                "fake.translate",
                true,
                "Fake backend is not ready."});
        }
        if (request.stopToken.stop_requested()) {
            return st::domain::Outcome<st::domain::TranslationResult>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled,
                "fake.translate",
                false,
                "Translation cancelled."});
        }

        std::string output = cannedResponse_;
        if (output.empty()) {
            if (const auto* text = std::get_if<std::string>(&request.payload)) {
                output = "[fake:" + request.targetLanguage + "] " + *text;
            } else {
                output = "[fake:" + request.targetLanguage + "] chat";
            }
        }

        if (request.stream && onDelta) {
            const std::size_t mid = output.size() / 2;
            if (mid > 0) {
                onDelta(std::string_view(output).substr(0, mid));
            }
            onDelta(std::string_view(output).substr(mid));
        }

        st::domain::TranslationResult res;
        res.requestId = request.requestId;
        res.text = std::move(output);
        res.finishReason = "stop";
        res.usage = {8, 8};
        res.timings = {1.0, 2.0};
        return st::domain::Outcome<st::domain::TranslationResult>::ok(std::move(res));
    }

private:
    std::atomic<bool> ready_{false};
    bool failOnStart_{false};
    std::string cannedResponse_;
    std::atomic<int> startCount_{0};
    std::atomic<int> stopCount_{0};
};

}  // namespace st::translation
