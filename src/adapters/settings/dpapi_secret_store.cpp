#include "adapters/settings/dpapi_secret_store.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <wincrypt.h>

#include <array>
#include <fstream>

namespace st::adapters::settings {

using namespace st::domain;

Outcome<std::vector<uint8_t>> DpapiSecretStore::protect(std::string_view plaintext) {
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data()));
    inBlob.cbData = static_cast<DWORD>(plaintext.size());

    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, L"ScreenTranslateApiKey", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return Outcome<std::vector<uint8_t>>::fail(DomainError{
            ErrorCode::SettingsWriteFailed,
            "dpapi.protect",
            false,
            "Failed to protect secret with DPAPI."});
    }

    std::vector<uint8_t> out(outBlob.pbData, outBlob.pbData + outBlob.cbData);
    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    return Outcome<std::vector<uint8_t>>::ok(std::move(out));
}

Outcome<std::string> DpapiSecretStore::unprotect(const std::vector<uint8_t>& ciphertext) {
    if (ciphertext.empty()) {
        return Outcome<std::string>::ok(std::string{});
    }

    DATA_BLOB inBlob{};
    inBlob.pbData = const_cast<BYTE*>(ciphertext.data());
    inBlob.cbData = static_cast<DWORD>(ciphertext.size());

    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return Outcome<std::string>::fail(DomainError{
            ErrorCode::SettingsReadFailed,
            "dpapi.unprotect",
            false,
            "Failed to unprotect secret with DPAPI."});
    }

    std::string out(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    return Outcome<std::string>::ok(std::move(out));
}

Outcome<void> DpapiSecretStore::save_secret_file(
    const std::filesystem::path& filePath,
    std::string_view plaintext) {
    auto protectedRes = protect(plaintext);
    if (!protectedRes) {
        return Outcome<void>::fail(protectedRes.error());
    }

    std::error_code ec;
    if (const auto parent = filePath.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }

    auto tempPath = filePath;
    tempPath += L".tmp." + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream ofs(tempPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Outcome<void>::fail(DomainError{
                ErrorCode::SettingsWriteFailed,
                "dpapi.open_temp",
                true,
                "Cannot write protected secret file."});
        }
        const auto& bytes = protectedRes.value();
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tempPath, ec);
            return Outcome<void>::fail(DomainError{
                ErrorCode::SettingsWriteFailed,
                "dpapi.flush_temp",
                true,
                "Failed to flush protected secret file."});
        }
    }

    if (!MoveFileExW(tempPath.c_str(), filePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tempPath, ec);
        return Outcome<void>::fail(DomainError{
            ErrorCode::SettingsWriteFailed,
            "dpapi.atomic_replace",
            true,
            "Failed to replace protected secret file."});
    }

    return Outcome<void>::ok();
}

Outcome<std::string> DpapiSecretStore::load_secret_file(const std::filesystem::path& filePath) {
    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs.is_open()) {
        return Outcome<std::string>::fail(DomainError{
            ErrorCode::SettingsReadFailed,
            "dpapi.open",
            false,
            "Cannot open protected secret file."});
    }

    std::vector<uint8_t> bytes(
        (std::istreambuf_iterator<char>(ifs)),
        std::istreambuf_iterator<char>());
    return unprotect(bytes);
}

std::filesystem::path DpapiSecretStore::default_api_key_path() {
    PWSTR rawPath = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &rawPath)) && rawPath != nullptr) {
        base = rawPath;
        CoTaskMemFree(rawPath);
    } else {
        base = std::filesystem::temp_directory_path();
    }
    return base / L"ScreenTranslate" / L"api_key.dpapi";
}

Outcome<std::string> DpapiSecretStore::generate_api_key() {
    std::array<uint8_t, 32> randomBytes{};
    const NTSTATUS st = BCryptGenRandom(
        nullptr,
        randomBytes.data(),
        static_cast<ULONG>(randomBytes.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (st != 0) {
        return Outcome<std::string>::fail(DomainError{
            ErrorCode::SettingsWriteFailed,
            "dpapi.generate_key",
            false,
            "Failed to generate random API key."});
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string key = "st-";
    key.reserve(3 + randomBytes.size() * 2);
    for (uint8_t b : randomBytes) {
        key.push_back(kHex[(b >> 4U) & 0x0FU]);
        key.push_back(kHex[b & 0x0FU]);
    }
    SecureZeroMemory(randomBytes.data(), randomBytes.size());
    return Outcome<std::string>::ok(std::move(key));
}

std::string DpapiSecretStore::mask_api_key(std::string_view key) {
    if (key.size() <= 7) {
        return "st-••••";
    }
    return "st-••••" + std::string(key.substr(key.size() - 4));
}

Outcome<std::string> DpapiSecretStore::load_or_create_api_key(const std::filesystem::path& filePath) {
    std::error_code ec;
    if (std::filesystem::exists(filePath, ec)) {
        auto loaded = load_secret_file(filePath);
        if (loaded && !loaded.value().empty()) {
            return loaded;
        }
    }
    return rotate_api_key(filePath);
}

Outcome<std::string> DpapiSecretStore::rotate_api_key(const std::filesystem::path& filePath) {
    auto keyRes = generate_api_key();
    if (!keyRes) {
        return keyRes;
    }
    auto saveRes = save_secret_file(filePath, keyRes.value());
    if (!saveRes) {
        return Outcome<std::string>::fail(saveRes.error());
    }
    return keyRes;
}

}  // namespace st::adapters::settings
