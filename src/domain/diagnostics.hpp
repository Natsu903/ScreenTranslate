#pragma once

#include "domain/error.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace st::domain {

enum class DiagnosticLevel { Info, Warning, Error };

struct DiagnosticEntry {
    int64_t timestampEpochMs{0};
    DiagnosticLevel level{DiagnosticLevel::Info};
    std::string stage;
    ErrorCode errorCode{ErrorCode::None};
    std::string safeMessage;
};

// Fixed-capacity ring buffer for privacy-safe diagnostics (§11.3).
class DiagnosticsRingBuffer {
public:
    static constexpr std::size_t kDefaultCapacity = 128;

    explicit DiagnosticsRingBuffer(std::size_t capacity = kDefaultCapacity);

    void push(DiagnosticEntry entry);
    [[nodiscard]] std::vector<DiagnosticEntry> snapshot() const;
    void clear() noexcept;
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t capacity() const noexcept;

private:
    std::size_t capacity_;
    std::vector<DiagnosticEntry> buffer_;
    std::size_t head_{0};
    std::size_t count_{0};
};

}  // namespace st::domain
