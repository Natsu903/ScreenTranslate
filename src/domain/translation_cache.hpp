#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <optional>
#include <string>
#include <unordered_map>

namespace st::domain {

struct TranslationCacheKey {
    std::string normalizedSource;
    std::string targetLanguage;
    std::string modelId;
    uint64_t configGeneration{0};
    uint32_t samplingParamVersion{1};
    std::string sourceLanguage{"自动检测"};

    [[nodiscard]] bool operator==(const TranslationCacheKey& other) const noexcept = default;
};

struct TranslationCacheKeyHash {
    [[nodiscard]] std::size_t operator()(const TranslationCacheKey& key) const noexcept;
};

// §5.4 Desktop translation memory cache: LRU eviction capped at 256 entries and 1 MiB UTF-8 payload.
class TranslationCache {
public:
    static constexpr std::size_t kMaxEntries = 256;
    static constexpr std::size_t kMaxTotalBytes = 1024ULL * 1024ULL;

    explicit TranslationCache(
        std::size_t maxEntries = kMaxEntries,
        std::size_t maxTotalBytes = kMaxTotalBytes) noexcept;

    [[nodiscard]] std::optional<std::string> find(const TranslationCacheKey& key);
    void put(const TranslationCacheKey& key, std::string translatedText);
    void clear() noexcept;

    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t total_bytes() const noexcept;

private:
    struct Entry {
        TranslationCacheKey key;
        std::string value;
        std::size_t bytes{0};
    };

    [[nodiscard]] static std::size_t entry_bytes(const TranslationCacheKey& k, const std::string& v) noexcept;
    void evict_if_needed() noexcept;

    std::size_t maxEntries_;
    std::size_t maxTotalBytes_;
    std::size_t totalBytes_{0};
    std::list<Entry> lru_;
    std::unordered_map<TranslationCacheKey, std::list<Entry>::iterator, TranslationCacheKeyHash> index_;
};

}  // namespace st::domain
