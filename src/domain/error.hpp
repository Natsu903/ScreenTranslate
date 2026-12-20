#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace st::domain {

enum class ErrorCode {
    None = 0,
    ModelNotFound,
    ModelInvalid,
    ModelLoadFailed,
    ModelPaused,
    OcrModelMissing,
    UnsupportedSelection,
    HotkeyConflict,
    PortBusy,
    QueueFull,
    UiStartFailed,
    WebView2RuntimeMissing,
    StartupRegistrationFailed,
    SettingsReadFailed,
    SettingsWriteFailed,
    InvalidArgument,
    Cancelled,
    Timeout,
    Conflict,
};

constexpr std::string_view to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None: return "none";
        case ErrorCode::ModelNotFound: return "model_not_found";
        case ErrorCode::ModelInvalid: return "model_invalid";
        case ErrorCode::ModelLoadFailed: return "model_load_failed";
        case ErrorCode::ModelPaused: return "model_paused";
        case ErrorCode::OcrModelMissing: return "ocr_model_missing";
        case ErrorCode::UnsupportedSelection: return "unsupported_selection";
        case ErrorCode::HotkeyConflict: return "hotkey_conflict";
        case ErrorCode::PortBusy: return "port_busy";
        case ErrorCode::QueueFull: return "queue_full";
        case ErrorCode::UiStartFailed: return "ui_start_failed";
        case ErrorCode::WebView2RuntimeMissing: return "webview2_runtime_missing";
        case ErrorCode::StartupRegistrationFailed: return "startup_registration_failed";
        case ErrorCode::SettingsReadFailed: return "settings_read_failed";
        case ErrorCode::SettingsWriteFailed: return "settings_write_failed";
        case ErrorCode::InvalidArgument: return "invalid_argument";
        case ErrorCode::Cancelled: return "cancelled";
        case ErrorCode::Timeout: return "timeout";
        case ErrorCode::Conflict: return "conflict";
    }
    return "unknown";
}

struct DomainError {
    ErrorCode code{ErrorCode::None};
    std::string stage;
    bool retryable{false};
    std::string safeMessage;

    [[nodiscard]] bool is_error() const noexcept {
        return code != ErrorCode::None;
    }
};

template <typename T>
class Outcome {
public:
    static Outcome ok(T value) {
        Outcome out;
        out.value_ = std::move(value);
        return out;
    }

    static Outcome fail(DomainError error) {
        Outcome out;
        out.error_ = std::move(error);
        return out;
    }

    [[nodiscard]] bool has_value() const noexcept { return value_.has_value(); }
    [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }

    [[nodiscard]] T& value() & { return *value_; }
    [[nodiscard]] const T& value() const& { return *value_; }
    [[nodiscard]] T&& value() && { return std::move(*value_); }

    [[nodiscard]] const DomainError& error() const& { return *error_; }
    [[nodiscard]] DomainError& error() & { return *error_; }

private:
    std::optional<T> value_;
    std::optional<DomainError> error_;
};

template <>
class Outcome<void> {
public:
    static Outcome ok() { return Outcome{}; }

    static Outcome fail(DomainError error) {
        Outcome out;
        out.error_ = std::move(error);
        return out;
    }

    [[nodiscard]] bool has_value() const noexcept { return !error_.has_value(); }
    [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }
    [[nodiscard]] const DomainError& error() const& { return *error_; }

private:
    std::optional<DomainError> error_;
};

}  // namespace st::domain
