#pragma once

#include "domain/error.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace st::adapters::settings {

class DpapiSecretStore {
public:
    static st::domain::Outcome<std::vector<uint8_t>> protect(std::string_view plaintext);
    static st::domain::Outcome<std::string> unprotect(const std::vector<uint8_t>& ciphertext);

    static st::domain::Outcome<void> save_secret_file(
        const std::filesystem::path& filePath,
        std::string_view plaintext);

    static st::domain::Outcome<std::string> load_secret_file(
        const std::filesystem::path& filePath);

    // §10.1 Local API key lifecycle (32 random bytes, separate from private llama key).
    static std::filesystem::path default_api_key_path();
    static st::domain::Outcome<std::string> generate_api_key();
    static std::string mask_api_key(std::string_view key);
    static st::domain::Outcome<std::string> load_or_create_api_key(const std::filesystem::path& filePath);
    static st::domain::Outcome<std::string> rotate_api_key(const std::filesystem::path& filePath);
};

}  // namespace st::adapters::settings
