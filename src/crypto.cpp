#include "clinic/crypto.h"

#include <windows.h>
#include <wincrypt.h>

#include <limits>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kEncryptedPrefix[] = L"DPAPI:";

bool ToUtf8(const std::wstring& input, std::string& output) {
    if (input.empty() ||
        input.size() >
            static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }

    const int inputLength = static_cast<int>(input.size());
    const int byteCount = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), inputLength,
        nullptr, 0, nullptr, nullptr);
    if (byteCount <= 0) {
        return false;
    }

    output.resize(static_cast<std::size_t>(byteCount));
    return WideCharToMultiByte(
               CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), inputLength,
               output.data(), byteCount, nullptr, nullptr) == byteCount;
}

bool FromUtf8(const BYTE* input, DWORD inputLength,
              std::wstring& output) {
    if (inputLength == 0) {
        return false;
    }

    const int byteCount = static_cast<int>(inputLength);
    const int charCount = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        reinterpret_cast<const char*>(input), byteCount, nullptr, 0);
    if (charCount <= 0) {
        return false;
    }

    output.resize(static_cast<std::size_t>(charCount));
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS,
               reinterpret_cast<const char*>(input), byteCount,
               output.data(), charCount) == charCount;
}

bool DecodeBase64(const std::wstring& encoded,
                  std::vector<BYTE>& decoded,
                  std::wstring& error) {
    if (encoded.empty() ||
        encoded.size() >
            static_cast<std::size_t>(
                std::numeric_limits<DWORD>::max())) {
        error = L"Encrypted Telegram credential has invalid Base64 data";
        return false;
    }

    DWORD decodedSize = 0;
    if (!CryptStringToBinaryW(
            encoded.data(), static_cast<DWORD>(encoded.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, nullptr,
            &decodedSize, nullptr, nullptr)) {
        error = L"Encrypted Telegram credential has invalid Base64 data";
        return false;
    }

    decoded.resize(decodedSize);
    if (!CryptStringToBinaryW(
            encoded.data(), static_cast<DWORD>(encoded.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, decoded.data(),
            &decodedSize, nullptr, nullptr)) {
        error = L"Unable to decode encrypted Telegram credential";
        return false;
    }
    decoded.resize(decodedSize);
    return true;
}

} // namespace

namespace clinic {

bool EncryptConfigSecret(const std::wstring& plaintext,
                         std::wstring& encrypted,
                         std::wstring& error) {
    std::string utf8;
    if (!ToUtf8(plaintext, utf8)) {
        error = L"Value is empty, too long, or cannot be encoded as UTF-8";
        return false;
    }

    DATA_BLOB input{};
    input.pbData = reinterpret_cast<BYTE*>(utf8.data());
    input.cbData = static_cast<DWORD>(utf8.size());

    DATA_BLOB protectedData{};
    if (!CryptProtectData(
            &input, L"Clinic Network Guard Telegram credential",
            nullptr, nullptr, nullptr,
            CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN,
            &protectedData)) {
        error = L"DPAPI encryption failed: " +
                std::to_wstring(GetLastError());
        return false;
    }

    DWORD encodedLength = 0;
    if (!CryptBinaryToStringW(
            protectedData.pbData, protectedData.cbData,
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
            nullptr, &encodedLength)) {
        const DWORD code = GetLastError();
        LocalFree(protectedData.pbData);
        error = L"Unable to encode DPAPI output: " +
                std::to_wstring(code);
        return false;
    }

    std::wstring encoded(encodedLength, L'\0');
    if (!CryptBinaryToStringW(
            protectedData.pbData, protectedData.cbData,
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
            encoded.data(), &encodedLength)) {
        const DWORD code = GetLastError();
        LocalFree(protectedData.pbData);
        error = L"Unable to encode DPAPI output: " +
                std::to_wstring(code);
        return false;
    }
    LocalFree(protectedData.pbData);

    if (!encoded.empty() && encoded.back() == L'\0') {
        encoded.pop_back();
    }
    encrypted = kEncryptedPrefix + encoded;
    return true;
}

bool DecryptConfigSecret(const std::wstring& value,
                         std::wstring& plaintext,
                         std::wstring& error) {
    if (value.compare(0, std::size(kEncryptedPrefix) - 1,
                      kEncryptedPrefix) != 0) {
        plaintext = value;
        return true;
    }

    std::vector<BYTE> encrypted;
    if (!DecodeBase64(
            value.substr(std::size(kEncryptedPrefix) - 1),
            encrypted, error)) {
        return false;
    }

    DATA_BLOB input{};
    input.pbData = encrypted.data();
    input.cbData = static_cast<DWORD>(encrypted.size());

    DATA_BLOB decrypted{};
    if (!CryptUnprotectData(
            &input, nullptr, nullptr, nullptr, nullptr,
            CRYPTPROTECT_UI_FORBIDDEN, &decrypted)) {
        error = L"DPAPI could not decrypt Telegram credentials on this computer: " +
                std::to_wstring(GetLastError());
        return false;
    }

    const bool decoded =
        FromUtf8(decrypted.pbData, decrypted.cbData, plaintext);
    LocalFree(decrypted.pbData);
    if (!decoded) {
        error = L"Decrypted Telegram credential is not valid UTF-8";
        return false;
    }
    return true;
}

} // namespace clinic
