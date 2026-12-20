#include "translation/chunker.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <utility>

namespace st::translation {

namespace {

bool is_utf8_continuation(unsigned char c) noexcept {
    return (c & 0xC0U) == 0x80U;
}

bool is_whitespace_only(std::string_view s) noexcept {
    for (unsigned char c : s) {
        if (!std::isspace(c)) {
            return false;
        }
    }
    return true;
}

std::size_t snap_to_utf8_start(std::string_view s, std::size_t idx) noexcept {
    if (idx >= s.size()) {
        return s.size();
    }
    while (idx > 0 && is_utf8_continuation(static_cast<unsigned char>(s[idx]))) {
        --idx;
    }
    return idx;
}

bool is_inside_placeholder(std::string_view s, std::size_t pos) noexcept {
    if (pos == 0 || pos >= s.size()) {
        return false;
    }
    if (s[pos - 1] == '%') {
        return true;
    }
    const std::size_t open = s.rfind("{{", pos);
    if (open != std::string_view::npos) {
        const std::size_t close = s.find("}}", open + 2);
        if (close == std::string_view::npos || pos <= close + 1) {
            return true;
        }
    }
    return false;
}

std::size_t find_safe_bisect_point(std::string_view s) noexcept {
    std::size_t mid = snap_to_utf8_start(s, s.size() / 2);
    if (mid == 0 && !s.empty()) {
        mid = 1;
        while (mid < s.size() && is_utf8_continuation(static_cast<unsigned char>(s[mid]))) {
            ++mid;
        }
        return mid;
    }

    const std::size_t window = std::max<std::size_t>(1, s.size() / 5);
    const std::size_t lo = mid > window ? mid - window : 1;
    const std::size_t hi = std::min(s.size() - 1, mid + window);
    for (std::size_t i = mid; i >= lo; --i) {
        if ((s[i] == ' ' || s[i] == '\t' || s[i] == '\n') && !is_inside_placeholder(s, i)) {
            return i + 1;
        }
        if (i == lo) break;
    }
    for (std::size_t i = mid + 1; i <= hi; ++i) {
        if ((s[i] == ' ' || s[i] == '\t' || s[i] == '\n') && !is_inside_placeholder(s, i)) {
            return i + 1;
        }
    }

    while (mid > 1 && is_inside_placeholder(s, mid)) {
        mid = snap_to_utf8_start(s, mid - 1);
    }
    return std::max<std::size_t>(1, mid);
}

struct Piece {
    std::string sep;
    std::string body;
};

struct Span {
    std::size_t start{0};
    std::size_t len{0};
};

// Splits text into paragraphs separated by blank lines (\n\n or \r\n\r\n).
std::vector<Piece> split_paragraphs(std::string_view text) {
    std::vector<Piece> out;
    std::size_t pos = 0;
    std::string pendingSep;

    while (pos < text.size()) {
        std::size_t bodyStart = pos;
        std::size_t nextBreak = std::string_view::npos;
        std::size_t breakLen = 0;

        for (std::size_t i = bodyStart; i < text.size(); ++i) {
            if (text[i] == '\r' && i + 3 < text.size() &&
                text[i + 1] == '\n' && text[i + 2] == '\r' && text[i + 3] == '\n') {
                nextBreak = i;
                breakLen = 4;
                while (i + breakLen + 1 < text.size() &&
                       text[i + breakLen] == '\r' && text[i + breakLen + 1] == '\n') {
                    breakLen += 2;
                }
                break;
            }
            if (text[i] == '\n' && i + 1 < text.size() && text[i + 1] == '\n') {
                nextBreak = i;
                breakLen = 2;
                while (i + breakLen < text.size() && text[i + breakLen] == '\n') {
                    ++breakLen;
                }
                break;
            }
        }

        if (nextBreak == std::string_view::npos) {
            out.push_back(Piece{std::move(pendingSep), std::string(text.substr(bodyStart))});
            pendingSep.clear();
            break;
        }

        if (nextBreak > bodyStart) {
            out.push_back(Piece{std::move(pendingSep), std::string(text.substr(bodyStart, nextBreak - bodyStart))});
            pendingSep = std::string(text.substr(nextBreak, breakLen));
        } else {
            pendingSep += text.substr(nextBreak, breakLen);
        }
        pos = nextBreak + breakLen;
    }

    if (!pendingSep.empty()) {
        out.push_back(Piece{std::move(pendingSep), ""});
    }
    return out;
}

bool is_cjk_sentence_end(std::string_view s, std::size_t idx) noexcept {
    // UTF-8: 。 = E3 80 82, ！ = EF BC 81, ？ = EF BC 9F
    if (idx + 2 >= s.size()) return false;
    const auto b0 = static_cast<unsigned char>(s[idx]);
    const auto b1 = static_cast<unsigned char>(s[idx + 1]);
    const auto b2 = static_cast<unsigned char>(s[idx + 2]);
    return (b0 == 0xE3 && b1 == 0x80 && b2 == 0x82) ||
           (b0 == 0xEF && b1 == 0xBC && (b2 == 0x81 || b2 == 0x9F));
}

std::vector<Span> split_sentence_spans(std::string_view para) {
    std::vector<Span> out;
    std::size_t start = 0;
    std::size_t i = 0;

    while (i < para.size()) {
        std::size_t splitEnd = std::string_view::npos;
        if (is_cjk_sentence_end(para, i)) {
            splitEnd = i + 3;
        } else if ((para[i] == '.' || para[i] == '!' || para[i] == '?') &&
                   !is_inside_placeholder(para, i) &&
                   (i + 1 == para.size() || para[i + 1] == ' ' || para[i + 1] == '\n' || para[i + 1] == '\r')) {
            splitEnd = i + 1;
        } else if (para[i] == '\n') {
            splitEnd = i + 1;
        }

        if (splitEnd != std::string_view::npos) {
            while (splitEnd < para.size() && (para[splitEnd] == ' ' || para[splitEnd] == '\t')) {
                ++splitEnd;
            }
            out.push_back(Span{start, splitEnd - start});
            start = splitEnd;
            i = splitEnd;
        } else {
            ++i;
        }
    }

    if (start < para.size()) {
        out.push_back(Span{start, para.size() - start});
    }
    return out;
}

class CountingHelper {
public:
    CountingHelper(const TokenCountFn& fn, const std::function<bool()>& shouldCancel)
        : fn_(fn), shouldCancel_(shouldCancel) {}

    [[nodiscard]] bool is_cancelled() const {
        return shouldCancel_ && shouldCancel_();
    }

    [[nodiscard]] st::domain::Outcome<int> count(std::string_view s) {
        if (is_cancelled()) {
            return st::domain::Outcome<int>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "chunk.cancel", false, "Chunking cancelled."});
        }
        std::string key(s);
        if (auto it = cache_.find(key); it != cache_.end()) {
            return st::domain::Outcome<int>::ok(it->second);
        }
        auto res = fn_(s);
        if (!res) {
            return res;
        }
        cache_.emplace(std::move(key), res.value());
        return res;
    }

private:
    const TokenCountFn& fn_;
    const std::function<bool()>& shouldCancel_;
    std::unordered_map<std::string, int> cache_;
};

st::domain::Outcome<void> append_bisected(
    std::string_view s,
    std::string leadingSep,
    CountingHelper& counter,
    int maxTokens,
    std::vector<TextChunk>& out) {
    if (counter.is_cancelled()) {
        return st::domain::Outcome<void>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Cancelled, "chunk.cancel", false, "Chunking cancelled."});
    }
    if (s.empty() || is_whitespace_only(s)) {
        if (!leadingSep.empty() || !s.empty()) {
            if (!out.empty()) {
                out.back().text += leadingSep;
                out.back().text += s;
            }
        }
        return st::domain::Outcome<void>::ok();
    }

    auto cnt = counter.count(s);
    if (!cnt) {
        return st::domain::Outcome<void>::fail(cnt.error());
    }
    if (cnt.value() <= maxTokens || s.size() <= 1) {
        out.push_back(TextChunk{std::move(leadingSep), std::string(s), false});
        return st::domain::Outcome<void>::ok();
    }

    const std::size_t mid = find_safe_bisect_point(s);
    if (mid == 0 || mid >= s.size()) {
        out.push_back(TextChunk{std::move(leadingSep), std::string(s), true});
        return st::domain::Outcome<void>::ok();
    }

    auto leftRes = append_bisected(s.substr(0, mid), std::move(leadingSep), counter, maxTokens, out);
    if (!leftRes) return leftRes;
    if (!out.empty()) out.back().wasBisected = true;

    auto rightRes = append_bisected(s.substr(mid), "", counter, maxTokens, out);
    if (!rightRes) return rightRes;
    if (!out.empty()) out.back().wasBisected = true;
    return st::domain::Outcome<void>::ok();
}

// Packs a range of sentence spans starting at `startIdx` into the largest prefix
// whose exact token count <= maxTokens, using exponential expansion + binary search.
st::domain::Outcome<std::size_t> pack_sentences_fast(
    std::string_view para,
    const std::vector<Span>& spans,
    std::size_t startIdx,
    std::string_view prefixText,
    CountingHelper& counter,
    int maxTokens) {
    const std::size_t total = spans.size();
    const std::size_t remaining = total - startIdx;
    const std::size_t baseOffset = spans[startIdx].start;

    auto makeCandidate = [&](std::size_t endIdxExclusive) -> std::string_view {
        const std::size_t lastEnd = spans[endIdxExclusive - 1].start + spans[endIdxExclusive - 1].len;
        return para.substr(baseOffset, lastEnd - baseOffset);
    };

    auto checkFits = [&](std::size_t endIdxExclusive) -> st::domain::Outcome<bool> {
        const std::string_view slice = makeCandidate(endIdxExclusive);
        if (prefixText.empty()) {
            auto c = counter.count(slice);
            if (!c) return st::domain::Outcome<bool>::fail(c.error());
            return st::domain::Outcome<bool>::ok(c.value() <= maxTokens);
        }
        std::string combined;
        combined.reserve(prefixText.size() + slice.size());
        combined.append(prefixText);
        combined.append(slice);
        auto c = counter.count(combined);
        if (!c) return st::domain::Outcome<bool>::fail(c.error());
        return st::domain::Outcome<bool>::ok(c.value() <= maxTokens);
    };

    // Estimate how many sentences might fit to pick a smart initial step.
    const std::size_t totalBytes =
        (spans.back().start + spans.back().len) - baseOffset;
    const double avgBytesPerSent =
        remaining > 0 ? static_cast<double>(totalBytes) / static_cast<double>(remaining) : 1.0;
    const int prefixEst = prefixText.empty() ? 0 : static_cast<int>((prefixText.size() + 1) / 2);
    const int availEst = std::max(1, maxTokens - prefixEst - 24);
    const double estBytesFit = static_cast<double>(availEst) * 2.0;
    std::size_t step = 1;
    if (avgBytesPerSent > 0.0) {
        step = static_cast<std::size_t>(std::max(1.0, estBytesFit / avgBytesPerSent));
        step = std::min(step, remaining);
    }

    std::size_t lo = startIdx;          // Known to fit (empty addition)
    std::size_t hi = total + 1;         // First known NOT to fit (sentinel)
    std::size_t probe = startIdx + step;

    while (probe <= total) {
        if (counter.is_cancelled()) {
            return st::domain::Outcome<std::size_t>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "chunk.cancel", false, "Chunking cancelled."});
        }
        auto fits = checkFits(probe);
        if (!fits) {
            return st::domain::Outcome<std::size_t>::fail(fits.error());
        }
        if (fits.value()) {
            lo = probe;
            if (probe == total) {
                return st::domain::Outcome<std::size_t>::ok(total);
            }
            const std::size_t grown = (step == 0) ? 1 : step * 2;
            step = grown;
            probe = std::min(total, lo + step);
        } else {
            hi = probe;
            break;
        }
    }

    // Binary search in (lo, hi) for the maximal endIdxExclusive that fits.
    while (lo + 1 < hi) {
        if (counter.is_cancelled()) {
            return st::domain::Outcome<std::size_t>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "chunk.cancel", false, "Chunking cancelled."});
        }
        const std::size_t mid = lo + (hi - lo) / 2;
        auto fits = checkFits(mid);
        if (!fits) {
            return st::domain::Outcome<std::size_t>::fail(fits.error());
        }
        if (fits.value()) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    return st::domain::Outcome<std::size_t>::ok(lo);
}

}  // namespace

int estimate_tokens_fallback(std::string_view text) noexcept {
    // Conservative UTF-8 estimate: ~1 token per 2 bytes (safe upper bound for mixed CJK/ASCII).
    return static_cast<int>((text.size() + 1) / 2) + 24;
}

st::domain::Outcome<std::vector<TextChunk>> chunk_text(
    std::string_view text,
    const TokenCountFn& countTokens,
    const ChunkConfig& config) {
    std::vector<TextChunk> result;
    if (text.empty()) {
        return st::domain::Outcome<std::vector<TextChunk>>::ok(std::move(result));
    }

    CountingHelper counter(countTokens, config.shouldCancel);
    if (counter.is_cancelled()) {
        return st::domain::Outcome<std::vector<TextChunk>>::fail(st::domain::DomainError{
            st::domain::ErrorCode::Cancelled, "chunk.cancel", false, "Chunking cancelled."});
    }

    const int maxTokens = config.max_input_tokens();
    auto wholeCount = counter.count(text);
    if (!wholeCount) {
        return st::domain::Outcome<std::vector<TextChunk>>::fail(wholeCount.error());
    }
    if (wholeCount.value() <= maxTokens) {
        result.push_back(TextChunk{"", std::string(text), false});
        return st::domain::Outcome<std::vector<TextChunk>>::ok(std::move(result));
    }

    auto paragraphs = split_paragraphs(text);
    std::string currentText;
    std::string currentSep;

    auto flush_current = [&]() {
        if (!currentText.empty() && !is_whitespace_only(currentText)) {
            result.push_back(TextChunk{std::move(currentSep), std::move(currentText), false});
            currentSep.clear();
            currentText.clear();
        } else if (!currentText.empty()) {
            // Fold whitespace-only text into pending separator
            currentSep += currentText;
            currentText.clear();
        }
    };

    for (auto& para : paragraphs) {
        if (counter.is_cancelled()) {
            return st::domain::Outcome<std::vector<TextChunk>>::fail(st::domain::DomainError{
                st::domain::ErrorCode::Cancelled, "chunk.cancel", false, "Chunking cancelled."});
        }
        if (para.body.empty() || is_whitespace_only(para.body)) {
            if (currentText.empty()) {
                currentSep += para.sep;
                currentSep += para.body;
            } else {
                flush_current();
                currentSep = std::move(para.sep);
                currentSep += para.body;
            }
            continue;
        }

        if (!currentText.empty()) {
            std::string candidate;
            candidate.reserve(currentText.size() + para.sep.size() + para.body.size());
            candidate.append(currentText);
            candidate.append(para.sep);
            candidate.append(para.body);
            auto candCount = counter.count(candidate);
            if (!candCount) {
                return st::domain::Outcome<std::vector<TextChunk>>::fail(candCount.error());
            }
            if (candCount.value() <= maxTokens) {
                currentText = std::move(candidate);
                continue;
            }
            flush_current();
            currentSep = std::move(para.sep);
        } else {
            currentSep += para.sep;
        }

        auto paraCount = counter.count(para.body);
        if (!paraCount) {
            return st::domain::Outcome<std::vector<TextChunk>>::fail(paraCount.error());
        }
        if (paraCount.value() <= maxTokens) {
            currentText = std::move(para.body);
            continue;
        }

        // Paragraph exceeds budget -> pack sentences using exponential expansion + binary search.
        const auto spans = split_sentence_spans(para.body);
        std::size_t sIdx = 0;
        while (sIdx < spans.size()) {
            auto endRes = pack_sentences_fast(para.body, spans, sIdx, currentText, counter, maxTokens);
            if (!endRes) {
                return st::domain::Outcome<std::vector<TextChunk>>::fail(endRes.error());
            }
            const std::size_t endIdx = endRes.value();
            if (endIdx > sIdx) {
                const std::size_t startByte = spans[sIdx].start;
                const std::size_t endByte = spans[endIdx - 1].start + spans[endIdx - 1].len;
                std::string_view slice(para.body.data() + startByte, endByte - startByte);
                currentText.append(slice);
                sIdx = endIdx;
                if (sIdx < spans.size()) {
                    flush_current();
                }
            } else {
                // Even the single sentence at sIdx doesn't fit with currentText
                if (!currentText.empty()) {
                    flush_current();
                    continue;
                }
                std::string_view single(para.body.data() + spans[sIdx].start, spans[sIdx].len);
                auto bisectRes = append_bisected(
                    single, std::move(currentSep), counter, maxTokens, result);
                currentSep.clear();
                if (!bisectRes) {
                    return st::domain::Outcome<std::vector<TextChunk>>::fail(bisectRes.error());
                }
                ++sIdx;
            }
        }
    }

    flush_current();
    // Fold any trailing whitespace-only separator onto the last chunk's text (or drop if no chunks).
    if (!currentSep.empty() && !result.empty()) {
        result.back().text += currentSep;
    }
    return st::domain::Outcome<std::vector<TextChunk>>::ok(std::move(result));
}

std::vector<TextChunk> split_truncated_chunk(std::string_view chunkText) {
    if (chunkText.size() <= 1) {
        return {TextChunk{"", std::string(chunkText), true}};
    }
    const std::size_t mid = find_safe_bisect_point(chunkText);
    if (mid == 0 || mid >= chunkText.size()) {
        return {TextChunk{"", std::string(chunkText), true}};
    }
    return {
        TextChunk{"", std::string(chunkText.substr(0, mid)), true},
        TextChunk{"", std::string(chunkText.substr(mid)), true},
    };
}

std::string reassemble_chunks(
    const std::vector<TextChunk>& chunks,
    const std::vector<std::string>& translatedParts) {
    std::string out;
    const std::size_t count = std::min(chunks.size(), translatedParts.size());
    for (std::size_t i = 0; i < count; ++i) {
        out += chunks[i].leadingSeparator;
        out += translatedParts[i];
    }
    return out;
}

}  // namespace st::translation
