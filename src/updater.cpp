#include "clinic/updater.h"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <cctype>
#include <cwchar>
#include <cwctype>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <vector>

#ifndef CLINIC_NETWORK_GUARD_VERSION
#define CLINIC_NETWORK_GUARD_VERSION L"0.1.0-dev"
#endif

namespace {

constexpr wchar_t kRepositoryOwner[] = L"ryanbekabe";
constexpr wchar_t kRepositoryName[] =
    L"HanyaJasa_Clinic_Network_Guard";
constexpr std::size_t kMaxResponseBytes = 80u * 1024u * 1024u;

class HttpHandle {
public:
    explicit HttpHandle(HINTERNET value = nullptr) : value_(value) {}
    ~HttpHandle() {
        if (value_) {
            WinHttpCloseHandle(value_);
        }
    }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
    HINTERNET Get() const { return value_; }

private:
    HINTERNET value_;
};

std::wstring Win32Error(DWORD error) {
    return L"Windows error " + std::to_wstring(error);
}

bool HttpGet(const wchar_t* host,
             const std::wstring& path,
             std::string& body,
             std::wstring& error) {
    HttpHandle session(WinHttpOpen(
        L"ClinicNetworkGuard-Updater/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session.Get()) {
        error = L"WinHttpOpen failed: " +
                Win32Error(GetLastError());
        return false;
    }

    WinHttpSetTimeouts(session.Get(), 15000, 15000, 20000, 30000);

    HttpHandle connection(
        WinHttpConnect(session.Get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection.Get()) {
        error = L"WinHttpConnect failed: " +
                Win32Error(GetLastError());
        return false;
    }

    HttpHandle request(WinHttpOpenRequest(
        connection.Get(),
        L"GET",
        path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request.Get()) {
        error = L"WinHttpOpenRequest failed: " +
                Win32Error(GetLastError());
        return false;
    }

    const wchar_t* headers =
        std::wcscmp(host, L"api.github.com") == 0
            ? L"Accept: application/vnd.github+json\r\n"
              L"X-GitHub-Api-Version: 2022-11-28\r\n"
            : L"Accept: application/octet-stream\r\n";

    if (!WinHttpSendRequest(request.Get(), headers,
                            static_cast<DWORD>(-1L),
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.Get(), nullptr)) {
        error = L"GitHub HTTPS request failed: " +
                Win32Error(GetLastError());
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(
            request.Get(),
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &statusCode,
            &statusSize,
            WINHTTP_NO_HEADER_INDEX)) {
        error = L"Unable to read GitHub HTTP status: " +
                Win32Error(GetLastError());
        return false;
    }
    if (statusCode != HTTP_STATUS_OK) {
        error = L"GitHub returned HTTP " +
                std::to_wstring(statusCode);
        return false;
    }

    body.clear();
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.Get(), &available)) {
            error = L"Unable to read GitHub response: " +
                    Win32Error(GetLastError());
            return false;
        }
        if (available == 0) {
            break;
        }
        if (body.size() + available > kMaxResponseBytes) {
            error = L"GitHub response exceeds the configured size limit";
            return false;
        }

        const std::size_t oldSize = body.size();
        body.resize(oldSize + available);
        DWORD bytesRead = 0;
        if (!WinHttpReadData(request.Get(), body.data() + oldSize,
                             available, &bytesRead)) {
            error = L"Unable to read GitHub response: " +
                    Win32Error(GetLastError());
            return false;
        }
        body.resize(oldSize + bytesRead);
    }
    return true;
}

bool ParseTagName(const std::string& json,
                  std::wstring& version,
                  std::wstring& error) {
    const std::size_t key = json.find("\"tag_name\"");
    if (key == std::string::npos) {
        error = L"GitHub response does not contain a release tag";
        return false;
    }
    const std::size_t colon = json.find(':', key + 10);
    if (colon == std::string::npos) {
        error = L"GitHub release tag is malformed";
        return false;
    }

    std::size_t start = json.find('"', colon + 1);
    if (start == std::string::npos) {
        error = L"GitHub release tag is malformed";
        return false;
    }
    ++start;
    std::string tag;
    bool escaped = false;
    for (std::size_t i = start; i < json.size(); ++i) {
        const char ch = json[i];
        if (escaped) {
            error = L"GitHub release tag contains an unsupported escape";
            return false;
        }
        if (ch == '\\') {
            escaped = true;
            continue;
        }
        if (ch == '"') {
            if (tag.empty() || tag.size() > 80) {
                error = L"GitHub release tag has an invalid length";
                return false;
            }
            for (unsigned char c : tag) {
                const bool asciiAlphaNumeric =
                    (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9');
                if (!(asciiAlphaNumeric || c == '.' || c == '-' ||
                      c == '_')) {
                    error = L"GitHub release tag contains unsafe characters";
                    return false;
                }
            }
            if (tag.find("..") != std::string::npos) {
                error = L"GitHub release tag is not a valid path component";
                return false;
            }
            version.assign(tag.begin(), tag.end());
            return true;
        }
        tag.push_back(ch);
    }

    error = L"GitHub release tag is unterminated";
    return false;
}

struct ParsedVersion {
    unsigned long parts[3]{};
    std::wstring suffix;
    bool valid = false;
    bool development = false;
};

ParsedVersion ParseVersion(std::wstring text) {
    ParsedVersion result;
    if (!text.empty() && (text[0] == L'v' || text[0] == L'V')) {
        text.erase(text.begin());
    }

    const std::size_t dash = text.find(L'-');
    if (dash != std::wstring::npos) {
        result.suffix = text.substr(dash + 1);
        text.resize(dash);
        result.development = result.suffix == L"dev";
    }

    std::size_t start = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const std::size_t end = text.find(L'.', start);
        const std::wstring part =
            text.substr(start, end == std::wstring::npos
                                   ? std::wstring::npos
                                   : end - start);
        if (part.empty() ||
            part.size() > 9 ||
            !std::all_of(part.begin(), part.end(),
                         [](wchar_t ch) {
                             return ch >= L'0' && ch <= L'9';
                         })) {
            return result;
        }
        result.parts[i] = std::wcstoul(part.c_str(), nullptr, 10);
        if (i < 2) {
            if (end == std::wstring::npos) {
                return result;
            }
            start = end + 1;
        } else if (end != std::wstring::npos) {
            return result;
        }
    }

    result.valid = true;
    return result;
}

int ComparePrerelease(const std::wstring& left,
                      const std::wstring& right) {
    std::size_t leftStart = 0;
    std::size_t rightStart = 0;
    for (;;) {
        const std::size_t leftEnd = left.find(L'.', leftStart);
        const std::size_t rightEnd = right.find(L'.', rightStart);
        const std::wstring_view leftPart(
            left.data() + leftStart,
            (leftEnd == std::wstring::npos ? left.size() : leftEnd) -
                leftStart);
        const std::wstring_view rightPart(
            right.data() + rightStart,
            (rightEnd == std::wstring::npos ? right.size() : rightEnd) -
                rightStart);

        if (leftPart.empty() || rightPart.empty()) {
            return leftPart.empty() == rightPart.empty()
                       ? 0
                       : (leftPart.empty() ? -1 : 1);
        }

        const auto numeric = [](std::wstring_view part) {
            return std::all_of(
                part.begin(), part.end(),
                [](wchar_t ch) {
                    return ch >= L'0' && ch <= L'9';
                });
        };
        const bool leftNumeric = numeric(leftPart);
        const bool rightNumeric = numeric(rightPart);
        if (leftNumeric != rightNumeric) {
            return leftNumeric ? -1 : 1;
        }

        int comparison = 0;
        if (leftNumeric) {
            std::size_t leftNonZero = leftPart.find_first_not_of(L'0');
            std::size_t rightNonZero = rightPart.find_first_not_of(L'0');
            const std::wstring_view leftNumber =
                leftNonZero == std::wstring_view::npos
                    ? std::wstring_view(L"0")
                    : leftPart.substr(leftNonZero);
            const std::wstring_view rightNumber =
                rightNonZero == std::wstring_view::npos
                    ? std::wstring_view(L"0")
                    : rightPart.substr(rightNonZero);
            if (leftNumber.size() != rightNumber.size()) {
                comparison = leftNumber.size() < rightNumber.size() ? -1 : 1;
            } else if (leftNumber != rightNumber) {
                comparison = leftNumber < rightNumber ? -1 : 1;
            }
        } else if (leftPart != rightPart) {
            comparison = leftPart < rightPart ? -1 : 1;
        }
        if (comparison != 0) {
            return comparison;
        }

        if (leftEnd == std::wstring::npos ||
            rightEnd == std::wstring::npos) {
            return leftEnd == rightEnd
                       ? 0
                       : (leftEnd == std::wstring::npos ? -1 : 1);
        }
        leftStart = leftEnd + 1;
        rightStart = rightEnd + 1;
    }
}

bool IsNewerVersion(const std::wstring& candidate,
                    const std::wstring& current) {
    const ParsedVersion next = ParseVersion(candidate);
    const ParsedVersion installed = ParseVersion(current);
    if (!next.valid) {
        return false;
    }
    if (!installed.valid || installed.development) {
        return true;
    }

    for (unsigned i = 0; i < 3; ++i) {
        if (next.parts[i] != installed.parts[i]) {
            return next.parts[i] > installed.parts[i];
        }
    }
    if (next.suffix.empty() != installed.suffix.empty()) {
        return next.suffix.empty();
    }
    return ComparePrerelease(next.suffix, installed.suffix) > 0;
}

bool Sha256(const std::string& data,
            std::string& digest,
            std::wstring& error) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectLength = 0;
    DWORD resultLength = 0;
    std::vector<UCHAR> object;
    UCHAR hashBytes[32]{};

    NTSTATUS status = BCryptOpenAlgorithmProvider(
        &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (status >= 0) {
        status = BCryptGetProperty(
            algorithm, BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&objectLength),
            sizeof(objectLength), &resultLength, 0);
    }
    if (status >= 0) {
        object.resize(objectLength);
        status = BCryptCreateHash(algorithm, &hash, object.data(),
                                  objectLength, nullptr, 0, 0);
    }
    if (status >= 0 && !data.empty()) {
        status = BCryptHashData(
            hash,
            reinterpret_cast<PUCHAR>(
                const_cast<char*>(data.data())),
            static_cast<ULONG>(data.size()),
            0);
    }
    if (status >= 0) {
        status = BCryptFinishHash(hash, hashBytes,
                                  sizeof(hashBytes), 0);
    }

    if (hash) {
        BCryptDestroyHash(hash);
    }
    if (algorithm) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    if (status < 0) {
        error = L"SHA-256 verification failed";
        return false;
    }

    static constexpr char hex[] = "0123456789abcdef";
    digest.clear();
    digest.reserve(64);
    for (UCHAR byte : hashBytes) {
        digest.push_back(hex[byte >> 4]);
        digest.push_back(hex[byte & 0x0F]);
    }
    return true;
}

std::string TrimAscii(const std::string& value) {
    const std::size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool DownloadVerifiedAsset(const std::wstring& tag,
                           const std::wstring& assetName,
                           const std::filesystem::path& destination,
                           std::wstring& error) {
    const std::wstring releasePath =
        L"/" + std::wstring(kRepositoryOwner) + L"/" +
        kRepositoryName + L"/releases/download/" + tag + L"/";
    const std::wstring assetPath = releasePath + assetName;
    const std::wstring checksumPath = assetPath + L".sha256";

    std::string checksumBody;
    if (!HttpGet(L"github.com", checksumPath,
                 checksumBody, error)) {
        return false;
    }
    const std::string expected =
        TrimAscii(checksumBody).substr(0, 64);
    if (expected.size() != 64 ||
        !std::all_of(expected.begin(), expected.end(),
                     [](unsigned char ch) {
                         return std::isxdigit(ch) != 0;
                     })) {
        error = L"Release checksum file is invalid";
        return false;
    }

    std::string binary;
    if (!HttpGet(L"github.com", assetPath, binary, error)) {
        return false;
    }
    if (binary.empty()) {
        error = L"Downloaded release asset is empty";
        return false;
    }

    std::string actual;
    if (!Sha256(binary, actual, error)) {
        return false;
    }
    std::string normalizedExpected = expected;
    std::transform(normalizedExpected.begin(), normalizedExpected.end(),
                   normalizedExpected.begin(),
                   [](unsigned char ch) {
                       return static_cast<char>(std::tolower(ch));
                   });
    if (actual != normalizedExpected) {
        error = L"SHA-256 checksum mismatch for " + assetName;
        return false;
    }

    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    if (!output) {
        error = L"Unable to create staged update file";
        return false;
    }
    output.write(binary.data(),
                 static_cast<std::streamsize>(binary.size()));
    output.close();
    if (!output) {
        error = L"Unable to write staged update file";
        return false;
    }
    return true;
}

bool EnsureSecureStagingRoot(const std::filesystem::path& directory,
                             std::wstring& error) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",
            SDDL_REVISION_1, &descriptor, nullptr)) {
        error = L"Unable to create secure update permissions: " +
                Win32Error(GetLastError());
        return false;
    }

    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = descriptor;
    const BOOL created =
        CreateDirectoryW(directory.c_str(), &security);
    const DWORD createError = created ? NO_ERROR : GetLastError();
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    const bool isSafeDirectory =
        attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;

    BOOL daclPresent = FALSE;
    PACL dacl = nullptr;
    const BOOL descriptorValid =
        GetSecurityDescriptorDacl(
            descriptor, &daclPresent, &dacl, nullptr);
    const BOOL secured =
        isSafeDirectory && descriptorValid && daclPresent &&
        SetFileSecurityW(directory.c_str(),
                         DACL_SECURITY_INFORMATION |
                             PROTECTED_DACL_SECURITY_INFORMATION,
                         descriptor);
    const DWORD securityError =
        secured ? NO_ERROR
                : (isSafeDirectory ? GetLastError() : ERROR_ACCESS_DENIED);
    LocalFree(descriptor);

    if ((!created && createError != ERROR_ALREADY_EXISTS) ||
        !secured) {
        const DWORD failure = created || createError == ERROR_ALREADY_EXISTS
                                  ? securityError
                                  : createError;
        error = L"Unable to secure the update staging directory: " +
                Win32Error(failure);
        return false;
    }
    return true;
}

} // namespace

namespace clinic {

std::wstring CurrentVersion() {
    return CLINIC_NETWORK_GUARD_VERSION;
}

bool CheckLatestRelease(const std::wstring& currentVersion,
                        std::wstring& latestVersion,
                        bool& updateAvailable,
                        std::wstring& error) {
    std::string response;
    const std::wstring path =
        L"/repos/" + std::wstring(kRepositoryOwner) + L"/" +
        kRepositoryName + L"/releases/latest";
    if (!HttpGet(L"api.github.com", path, response, error)) {
        return false;
    }
    if (!ParseTagName(response, latestVersion, error)) {
        return false;
    }
    updateAvailable = IsNewerVersion(latestVersion, currentVersion);
    return true;
}

bool StageRelease(const std::wstring& version,
                  const std::filesystem::path& stagingRoot,
                  std::filesystem::path& applicationPath,
                  std::filesystem::path& updaterPath,
                  std::wstring& error) {
    try {
        if (!EnsureSecureStagingRoot(stagingRoot, error)) {
            return false;
        }
        const std::filesystem::path directory = stagingRoot / version;
        std::error_code filesystemError;
        std::filesystem::create_directories(directory, filesystemError);
        if (filesystemError) {
            error = L"Unable to create update staging directory: " +
                    std::to_wstring(filesystemError.value());
            return false;
        }

        const std::wstring appAsset =
            L"ClinicNetworkGuard-" + version +
            L"-windows-x64.exe";
        const std::wstring updaterAsset =
            L"ClinicNetworkGuardUpdater-" + version +
            L"-windows-x64.exe";
        applicationPath = directory / L"ClinicNetworkGuard.exe";
        updaterPath = directory / L"ClinicNetworkGuardUpdater.exe";

        if (!DownloadVerifiedAsset(version, appAsset,
                                   applicationPath, error) ||
            !DownloadVerifiedAsset(version, updaterAsset,
                                   updaterPath, error)) {
            return false;
        }
    } catch (const std::filesystem::filesystem_error& exception) {
        error = L"Unable to prepare update files: " +
                std::to_wstring(exception.code().value());
        return false;
    }
    return true;
}

bool LaunchStagedUpdate(const std::filesystem::path& applicationPath,
                        const std::filesystem::path& updaterPath,
                        std::wstring& error) {
    wchar_t currentExecutable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(
        nullptr, currentExecutable, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        error = L"Unable to determine service executable path: " +
                Win32Error(GetLastError());
        return false;
    }

    const std::filesystem::path targetApplication(currentExecutable);
    const std::filesystem::path targetUpdater =
        targetApplication.parent_path() / L"ClinicNetworkGuardUpdater.exe";
    return LaunchStagedUpdate(
        applicationPath, updaterPath,
        targetApplication, targetUpdater, error);
}

bool LaunchStagedUpdate(const std::filesystem::path& applicationPath,
                        const std::filesystem::path& updaterPath,
                        const std::filesystem::path& targetApplication,
                        const std::filesystem::path& targetUpdater,
                        std::wstring& error) {
    std::wstring command =
        L"\"" + updaterPath.wstring() + L"\" --apply-update " +
        std::to_wstring(GetCurrentProcessId()) + L" \"" +
        targetApplication.wstring() + L"\" \"" +
        applicationPath.wstring() + L"\" \"" +
        targetUpdater.wstring() + L"\" \"" +
        updaterPath.wstring() + L"\"";

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(updaterPath.c_str(), command.data(),
                        nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr,
                        &startup, &process)) {
        error = L"Unable to launch update helper: " +
                Win32Error(GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

} // namespace clinic
