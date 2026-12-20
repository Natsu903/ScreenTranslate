#include "domain/diagnostics.hpp"

namespace st::domain {

DiagnosticsRingBuffer::DiagnosticsRingBuffer(std::size_t capacity)
    : capacity_(capacity > 0 ? capacity : 1), buffer_(capacity_) {}

void DiagnosticsRingBuffer::push(DiagnosticEntry entry) {
    buffer_[head_] = std::move(entry);
    head_ = (head_ + 1) % capacity_;
    if (count_ < capacity_) {
        ++count_;
    }
}

std::vector<DiagnosticEntry> DiagnosticsRingBuffer::snapshot() const {
    std::vector<DiagnosticEntry> out;
    out.reserve(count_);
    const std::size_t start = (count_ < capacity_) ? 0 : head_;
    for (std::size_t i = 0; i < count_; ++i) {
        out.push_back(buffer_[(start + i) % capacity_]);
    }
    return out;
}

void DiagnosticsRingBuffer::clear() noexcept {
    head_ = 0;
    count_ = 0;
}

std::size_t DiagnosticsRingBuffer::size() const noexcept {
    return count_;
}

std::size_t DiagnosticsRingBuffer::capacity() const noexcept {
    return capacity_;
}

}  // namespace st::domain
