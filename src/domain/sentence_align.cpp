#include "domain/sentence_align.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace st::domain {

namespace {

bool is_whitespace(wchar_t ch) noexcept {
    return ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r' || ch == L'\f' ||
           ch == L'\v' || ch == L'\u00A0' || ch == L'\u3000';
}

bool is_ascii_digit(wchar_t ch) noexcept {
    return ch >= L'0' && ch <= L'9';
}

bool is_ascii_alpha(wchar_t ch) noexcept {
    return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
}

bool is_ascii_alnum(wchar_t ch) noexcept {
    return is_ascii_digit(ch) || is_ascii_alpha(ch);
}

wchar_t to_ascii_lower(wchar_t ch) noexcept {
    if (ch >= L'A' && ch <= L'Z') {
        return static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return ch;
}

bool is_cjk_char(wchar_t ch) noexcept {
    return ch >= 0x2E80;
}

std::wstring trim_wide(std::wstring_view sv) {
    std::size_t start = 0;
    while (start < sv.size() && is_whitespace(sv[start])) {
        ++start;
    }
    std::size_t end = sv.size();
    while (end > start && is_whitespace(sv[end - 1])) {
        --end;
    }
    return std::wstring(sv.substr(start, end - start));
}

std::wstring normalize_newlines(std::wstring_view sv) {
    std::wstring out;
    out.reserve(sv.size());
    for (std::size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == L'\r') {
            if (i + 1 < sv.size() && sv[i + 1] == L'\n') {
                continue;
            }
            out.push_back(L'\n');
        } else {
            out.push_back(sv[i]);
        }
    }
    return out;
}

std::vector<std::wstring> split_nonempty_lines(std::wstring_view text) {
    const std::wstring norm = normalize_newlines(text);
    std::vector<std::wstring> lines;
    std::size_t start = 0;
    while (start <= norm.size()) {
        const std::size_t nl = norm.find(L'\n', start);
        const std::size_t end = (nl == std::wstring::npos) ? norm.size() : nl;
        std::wstring trimmed = trim_wide(std::wstring_view(norm).substr(start, end - start));
        if (!trimmed.empty()) {
            lines.push_back(std::move(trimmed));
        }
        if (nl == std::wstring::npos) {
            break;
        }
        start = nl + 1;
    }
    return lines;
}

bool is_closing_punct(wchar_t ch) noexcept {
    return ch == L'"' || ch == L'\'' || ch == L')' || ch == L']' || ch == L'}' ||
           ch == L'\u201D' || ch == L'\u2019' || ch == L'\u300D' || ch == L'\u300F' ||
           ch == L'\uFF09' || ch == L'\u3011' || ch == L'\u300B' || ch == L'\u3009';
}

bool is_cjk_terminal(wchar_t ch) noexcept {
    return ch == L'\u3002' || ch == L'\uFF01' || ch == L'\uFF1F' || ch == L'\uFF1B';
}

bool is_ascii_terminal(wchar_t ch) noexcept {
    return ch == L'!' || ch == L'?' || ch == L';';
}

bool is_period_abbreviation(std::wstring_view line, std::size_t dotIdx) noexcept {
    if (dotIdx == 0) {
        return false;
    }
    // Find start of token before dotIdx (including dots for e.g. / i.e. / U.S.)
    std::size_t tokStart = dotIdx;
    while (tokStart > 0 && (is_ascii_alpha(line[tokStart - 1]) || line[tokStart - 1] == L'.')) {
        --tokStart;
    }
    const std::size_t len = dotIdx - tokStart;
    if (len == 0) {
        return false;
    }
    // Single ASCII letter (e.g. "U.S." or "A. Smith")
    if (len == 1 && is_ascii_alpha(line[tokStart])) {
        return true;
    }
    std::wstring lower;
    lower.reserve(len);
    for (std::size_t i = tokStart; i < dotIdx; ++i) {
        lower.push_back(to_ascii_lower(line[i]));
    }
    static constexpr std::wstring_view kAbbrevs[] = {
        L"mr",  L"mrs", L"ms",   L"dr",  L"prof", L"st",
        L"vs",  L"etc", L"fig",  L"no",  L"e.g",  L"i.e",
        L"u.s", L"u.k", L"inc",  L"ltd", L"approx"};
    for (const auto ab : kAbbrevs) {
        if (lower == ab) {
            return true;
        }
    }
    return false;
}

bool should_split_at(std::wstring_view line, std::size_t idx) noexcept {
    const wchar_t ch = line[idx];
    if (is_cjk_terminal(ch)) {
        return true;
    }
    if (!is_ascii_terminal(ch) && ch != L'.') {
        return false;
    }

    const std::size_t len = line.size();
    if (ch == L'.') {
        // Decimal, version number, or IP (e.g. 3.14, v2.7.12, 127.0.0.1)
        if (idx > 0 && is_ascii_digit(line[idx - 1]) && idx + 1 < len &&
            is_ascii_digit(line[idx + 1])) {
            return false;
        }
        // Filename / identifier (e.g. main.cpp, foo.bar)
        if (idx + 1 < len && is_ascii_alnum(line[idx + 1])) {
            return false;
        }
        // Ellipsis "..." -> split only at the end of the dot run
        if (idx + 1 < len && line[idx + 1] == L'.') {
            return false;
        }
        if (is_period_abbreviation(line, idx)) {
            return false;
        }
    }

    // Look past any closing punctuation after the terminal mark
    std::size_t next = idx + 1;
    while (next < len && is_closing_punct(line[next])) {
        ++next;
    }
    if (next >= len) {
        return true;
    }
    return is_whitespace(line[next]) || is_cjk_char(line[next]);
}

void split_line_into_sentences(std::wstring_view line, std::vector<std::wstring>& out) {
    std::size_t segStart = 0;
    const std::size_t len = line.size();
    std::size_t i = 0;
    while (i < len) {
        if (!should_split_at(line, i)) {
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        // Consume consecutive terminal marks (e.g. "?!", "!!", "……")
        while (end < len && (is_cjk_terminal(line[end]) || is_ascii_terminal(line[end]) ||
                             line[end] == L'.' || line[end] == L'\u2026')) {
            ++end;
        }
        // Consume trailing closing quotes/brackets
        while (end < len && is_closing_punct(line[end])) {
            ++end;
        }
        std::wstring piece = trim_wide(line.substr(segStart, end - segStart));
        if (!piece.empty()) {
            out.push_back(std::move(piece));
        }
        while (end < len && is_whitespace(line[end])) {
            ++end;
        }
        segStart = end;
        i = end;
    }
    if (segStart < len) {
        std::wstring tail = trim_wide(line.substr(segStart));
        if (!tail.empty()) {
            out.push_back(std::move(tail));
        }
    }
}

double segment_weight(std::wstring_view s) noexcept {
    double w = 0.0;
    for (const wchar_t ch : s) {
        if (!is_whitespace(ch)) {
            w += is_cjk_char(ch) ? 2.0 : 1.0;
        }
    }
    return std::max(1.0, w);
}

std::wstring join_segments(const std::vector<std::wstring>& segs,
                           std::size_t begin,
                           std::size_t end) {
    std::wstring out;
    for (std::size_t i = begin; i < end; ++i) {
        if (segs[i].empty()) {
            continue;
        }
        if (!out.empty()) {
            const wchar_t prevLast = out.back();
            const wchar_t nextFirst = segs[i].front();
            if (!is_cjk_char(prevLast) && !is_cjk_char(nextFirst)) {
                out.push_back(L' ');
            }
        }
        out.append(segs[i]);
    }
    return out;
}

/// Groups `many` segments monotonically into `few` contiguous non-empty buckets
/// matching the visual weight ratios of `target`.
std::vector<std::pair<std::size_t, std::size_t>> group_buckets(
    const std::vector<std::wstring>& target,
    const std::vector<std::wstring>& many) {
    const std::size_t M = target.size();
    const std::size_t N = many.size();
    std::vector<std::pair<std::size_t, std::size_t>> ranges(M, {0, 0});
    if (M == 0 || N == 0) {
        return ranges;
    }

    std::vector<double> tPref(M + 1, 0.0);
    for (std::size_t i = 0; i < M; ++i) {
        tPref[i + 1] = tPref[i] + segment_weight(target[i]);
    }
    std::vector<double> mPref(N + 1, 0.0);
    for (std::size_t j = 0; j < N; ++j) {
        mPref[j + 1] = mPref[j] + segment_weight(many[j]);
    }
    const double tTotal = std::max(1.0, tPref[M]);
    const double mTotal = std::max(1.0, mPref[N]);

    if (M > 80 || N > 80) {
        // O(M+N) greedy cumulative ratio partitioning for very long texts
        std::size_t cur = 0;
        for (std::size_t i = 0; i < M; ++i) {
            const std::size_t remainingBuckets = M - 1 - i;
            const std::size_t maxEnd = N - remainingBuckets;
            if (i == M - 1) {
                ranges[i] = {cur, N};
                break;
            }
            const double targetCum = (tPref[i + 1] / tTotal) * mTotal;
            std::size_t bestEnd = cur + 1;
            double bestErr = std::abs(mPref[bestEnd] - targetCum);
            for (std::size_t cand = cur + 2; cand <= maxEnd; ++cand) {
                const double err = std::abs(mPref[cand] - targetCum);
                if (err < bestErr) {
                    bestErr = err;
                    bestEnd = cand;
                } else if (mPref[cand] > targetCum) {
                    break;
                }
            }
            ranges[i] = {cur, bestEnd};
            cur = bestEnd;
        }
        return ranges;
    }

    constexpr double kInf = std::numeric_limits<double>::infinity();
    std::vector<std::vector<double>> dp(M + 1, std::vector<double>(N + 1, kInf));
    std::vector<std::vector<std::size_t>> split(M + 1, std::vector<std::size_t>(N + 1, 0));
    dp[0][0] = 0.0;

    for (std::size_t i = 1; i <= M; ++i) {
        const double tRatio = (tPref[i] - tPref[i - 1]) / tTotal;
        const std::size_t jMin = i;
        const std::size_t jMax = N - (M - i);
        for (std::size_t j = jMin; j <= jMax; ++j) {
            for (std::size_t k = i - 1; k < j; ++k) {
                if (!std::isfinite(dp[i - 1][k])) {
                    continue;
                }
                const double mRatio = (mPref[j] - mPref[k]) / mTotal;
                const double cost = dp[i - 1][k] + std::abs(tRatio - mRatio);
                if (cost < dp[i][j]) {
                    dp[i][j] = cost;
                    split[i][j] = k;
                }
            }
        }
    }

    std::size_t j = N;
    for (std::size_t i = M; i >= 1; --i) {
        const std::size_t k = split[i][j];
        ranges[i - 1] = {k, j};
        j = k;
    }
    return ranges;
}

std::vector<AlignedSegment> align_sentence_lists(const std::vector<std::wstring>& src,
                                                 const std::vector<std::wstring>& dst,
                                                 bool isStreaming) {
    std::vector<AlignedSegment> out;
    if (src.empty() && dst.empty()) {
        return out;
    }
    if (src.empty()) {
        out.reserve(dst.size());
        for (const auto& d : dst) {
            out.push_back(AlignedSegment{L"", d});
        }
        return out;
    }
    if (dst.empty()) {
        out.reserve(src.size());
        for (const auto& s : src) {
            out.push_back(AlignedSegment{s, L""});
        }
        return out;
    }
    if (src.size() == dst.size()) {
        out.reserve(src.size());
        for (std::size_t i = 0; i < src.size(); ++i) {
            out.push_back(AlignedSegment{src[i], dst[i]});
        }
        return out;
    }
    if (dst.size() > src.size()) {
        const auto buckets = group_buckets(src, dst);
        out.reserve(src.size());
        for (std::size_t i = 0; i < src.size(); ++i) {
            out.push_back(
                AlignedSegment{src[i], join_segments(dst, buckets[i].first, buckets[i].second)});
        }
        return out;
    }

    // dst.size() < src.size()
    if (isStreaming) {
        out.reserve(src.size());
        for (std::size_t i = 0; i < src.size(); ++i) {
            out.push_back(AlignedSegment{src[i], i < dst.size() ? dst[i] : std::wstring{}});
        }
        return out;
    }

    const auto buckets = group_buckets(dst, src);
    out.reserve(dst.size());
    for (std::size_t i = 0; i < dst.size(); ++i) {
        out.push_back(
            AlignedSegment{join_segments(src, buckets[i].first, buckets[i].second), dst[i]});
    }
    return out;
}

}  // namespace

std::vector<std::wstring> split_sentences_wide(std::wstring_view text) {
    std::vector<std::wstring> result;
    const auto lines = split_nonempty_lines(text);
    for (const auto& line : lines) {
        split_line_into_sentences(line, result);
    }
    return result;
}

std::vector<AlignedSegment> align_sentence_pairs(std::wstring_view source,
                                                 std::wstring_view translated,
                                                 bool isStreaming) {
    const auto srcLines = split_nonempty_lines(source);
    const auto dstLines = split_nonempty_lines(translated);

    // Preserve explicit paragraph boundaries when both sides have matching multi-line counts.
    if (srcLines.size() > 1 && srcLines.size() == dstLines.size()) {
        std::vector<AlignedSegment> out;
        for (std::size_t p = 0; p < srcLines.size(); ++p) {
            auto part = align_sentence_lists(split_sentences_wide(srcLines[p]),
                                             split_sentences_wide(dstLines[p]), isStreaming);
            out.insert(out.end(), std::make_move_iterator(part.begin()),
                       std::make_move_iterator(part.end()));
        }
        return out;
    }

    return align_sentence_lists(split_sentences_wide(source), split_sentences_wide(translated),
                                isStreaming);
}

}  // namespace st::domain
