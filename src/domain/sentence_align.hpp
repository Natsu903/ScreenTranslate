#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace st::domain {

struct AlignedSegment {
    std::wstring source;
    std::wstring translated;
};

/// Splits text into trimmed non-empty sentences (respecting newlines, CJK & Latin
/// punctuation, while avoiding false splits on decimals, version numbers, filenames,
/// ellipses, and common abbreviations like e.g. / i.e. / Mr. / Dr. / vs. / etc.).
std::vector<std::wstring> split_sentences_wide(std::wstring_view text);

/// Aligns source and translated text into interleaved (source, translated) pairs.
/// - Preserves paragraph alignment when both texts have the same number of non-empty lines (>1).
/// - Uses 1:1 pairing when sentence counts match.
/// - When counts differ:
///   - If `isStreaming` is true and translated has fewer segments than source, pairs
///     available translated segments with the leading source segments and leaves
///     remaining source segments with empty translation.
///   - Otherwise uses monotonic length-ratio DP (CJK char weight 2.0, other 1.0;
///     with O(M+N) greedy fallback when M > 80 or N > 80) to group extra translated
///     segments onto source sentences (1:many when N > M) or merge adjacent source
///     sentences (many:1 when completed and N < M), preserving 100% of text.
std::vector<AlignedSegment> align_sentence_pairs(std::wstring_view source,
                                                 std::wstring_view translated,
                                                 bool isStreaming = false);

}  // namespace st::domain
