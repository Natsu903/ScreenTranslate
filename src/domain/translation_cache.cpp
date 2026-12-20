#include "domain/translation_cache.hpp"

#include <string_view>

namespace st::domain {

namespace {

std::size_t hash_combine(std::size_t seed, std::size_t value) noexcept {
    seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U);
    return seed;
}

}  // namespace

std::size_t TranslationCacheKeyHash::operator()(const TranslationCacheKey& key) const noexcept {
    std::size_t h = std::hash<std::string>{}(key.normalizedSource);
    h = hash_combine(h, std::hash<std::string>{}(key.sourceLanguage));
    h = hash_combine(h, std::hash<std::string>{}(key.targetLanguage));
    h = hash_combine(h, std::hash<std::string>{}(key.modelId));
    h = hash_combine(h, std::hash<uint64_t>{}(key.configGeneration));
    h = hash_combine(h, std::hash<uint32_t>{}(key.samplingParamVersion));
    return h;
}

TranslationCache::TranslationCache(std::size_t maxEntries, std::size_t maxTotalBytes) noexcept
    : maxEntries_(maxEntries), maxTotalBytes_(maxTotalBytes) {}

std::size_t TranslationCache::entry_bytes(const TranslationCacheKey& k, const std::string& v) noexcept {
    return k.normalizedSource.size() + k.sourceLanguage.size() + k.targetLanguage.size() +
           k.modelId.size() + v.size();
}

std::optional<std::string> TranslationCache::find(const TranslationCacheKey& key) {
    auto it = index_.find(key);
    if (it == index_.end()) {
        return std::nullopt;
    }
    lru_.splice(lru_.begin(), lru_, it->second);
    return it->second->value;
}

void TranslationCache::put(const TranslationCacheKey& key, std::string translatedText) {
    const std::size_t bytes = entry_bytes(key, translatedText);
    if (maxEntries_ == 0 || bytes > maxTotalBytes_) {
        return;
    }

    if (auto it = index_.find(key); it != index_.end()) {
        totalBytes_ -= it->second->bytes;
        it->second->value = std::move(translatedText);
        it->second->bytes = bytes;
        totalBytes_ += bytes;
        lru_.splice(lru_.begin(), lru_, it->second);
        evict_if_needed();
        return;
    }

    lru_.push_front(Entry{key, std::move(translatedText), bytes});
    index_.emplace(lru_.front().key, lru_.begin());
    totalBytes_ += bytes;
    evict_if_needed();
}

void TranslationCache::clear() noexcept {
    index_.clear();
    lru_.clear();
    totalBytes_ = 0;
}

std::size_t TranslationCache::size() const noexcept {
    return lru_.size();
}

std::size_t TranslationCache::total_bytes() const noexcept {
    return totalBytes_;
}

void TranslationCache::evict_if_needed() noexcept {
    while (!lru_.empty() && (lru_.size() > maxEntries_ || totalBytes_ > maxTotalBytes_)) {
        const auto& tail = lru_.back();
        totalBytes_ -= tail.bytes;
        index_.erase(tail.key);
        lru_.pop_back();
    }
}

}  // namespace st::domain
