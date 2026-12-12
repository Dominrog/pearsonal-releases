#include "app/update.hpp"
#include "ui/chat_window.hpp"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#undef GetObject

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace pearsonal {
namespace {

namespace fs = std::filesystem;
using winrt::Windows::Data::Json::JsonArray;

#ifdef PEARSONAL_RELEASE_PATH
constexpr std::wstring_view repository = PEARSONAL_RELEASE_PATH;
#else
constexpr std::wstring_view repository;
#endif
constexpr std::wstring_view stagePrefix = L".pearsonal-update-";
constexpr auto stagedExe = L"new.exe";
constexpr auto helperExe = L"helper.exe";
constexpr auto restoreExe = L"restore.exe";
constexpr size_t maxExeBytes = 64 * 1024 * 1024;
constexpr DWORD waitMs = 10'000;

struct CloseInternetHandle {
    void operator()(HINTERNET handle) const {
        WinHttpCloseHandle(handle);
    }
};

using InternetHandle = std::unique_ptr<void, CloseInternetHandle>;

struct Apartment {
    Apartment() {
        winrt::init_apartment();
    }

    ~Apartment() {
        winrt::uninit_apartment();
    }
};

fs::path runningExe() {
    std::wstring name(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    return length && length < name.size() ? fs::path(name.substr(0, length)) : fs::path{};
}

bool numeric(std::wstring_view value) {
    return !value.empty() && value.find_first_not_of(L"0123456789") == std::wstring_view::npos;
}

int compareNumber(const std::wstring& left, const std::wstring& right) {
    if (left.size() != right.size())
        return left.size() > right.size() ? 1 : -1;
    return left.compare(right);
}

struct Version {
    std::array<std::wstring, 3> numbers;
    std::vector<std::wstring> prerelease;
};

/// @brief Parses a release version into fields used for comparison.
std::optional<Version> parseVersion(const std::wstring& text) {
    static const std::wregex pattern(
        LR"(v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-([0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*))?(\+[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?)");
    std::wsmatch match;
    if (text.size() > 100 || !std::regex_match(text, match, pattern))
        return std::nullopt;
    Version result{{match[1].str(), match[2].str(), match[3].str()}, {}};
    const auto suffix = match[5].str();
    for (size_t first = 0; first < suffix.size();) {
        const auto next = suffix.find(L'.', first);
        auto part = suffix.substr(first, next == std::wstring::npos ? next : next - first);
        if (numeric(part) && part.size() > 1 && part.front() == L'0')
            return std::nullopt;
        result.prerelease.push_back(std::move(part));
        if (next == std::wstring::npos)
            break;
        first = next + 1;
    }
    return result;
}

bool operator<(const Version& left, const Version& right) {
    for (size_t i = 0; i < left.numbers.size(); ++i) {
        const auto order = compareNumber(left.numbers[i], right.numbers[i]);
        if (order)
            return order < 0;
    }
    if (left.prerelease.empty() != right.prerelease.empty())
        return !left.prerelease.empty();
    const auto shared = std::min<size_t>(left.prerelease.size(), right.prerelease.size());
    for (size_t i = 0; i < shared; ++i) {
        const auto& a = left.prerelease[i];
        const auto& b = right.prerelease[i];
        const bool aNumber = numeric(a), bNumber = numeric(b);
        if (aNumber != bNumber)
            return aNumber;
        const auto order = aNumber ? compareNumber(a, b) : a.compare(b);
        if (order)
            return order < 0;
    }
    return left.prerelease.size() < right.prerelease.size();
}

std::string get(HINTERNET session, const wchar_t* host, const std::wstring& path, size_t limit) {
    const InternetHandle connection(WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection)
        throw std::runtime_error("could not connect to GitHub");
    const InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
                                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                    WINHTTP_FLAG_SECURE));
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!request ||
        !WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0,
                            0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        throw std::runtime_error("GitHub request failed");
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) ||
        status != 200)
        throw std::runtime_error("GitHub did not return the requested file or release list");

    std::array<char, 32768> buffer{};
    std::string body;
    const auto start = GetTickCount64();
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read) ||
            read > limit - body.size() || GetTickCount64() - start > 20'000) {
            throw std::runtime_error("GitHub response could not be read");
        }
        if (!read)
            return body;
        body.append(buffer.data(), read);
    }
}

bool validDigest(std::wstring_view digest) {
    return digest.size() == 71 && digest.substr(0, 7) == L"sha256:" &&
           digest.substr(7).find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos;
}

/// @brief Computes a SHA-256 digest for verifying the downloaded build.
std::wstring sha256(const std::string& data) {
    std::array<UCHAR, 32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) < 0) {
        throw std::runtime_error("could not calculate the update checksum");
    }
    constexpr std::wstring_view hex = L"0123456789abcdef";
    std::wstring result = L"sha256:";
    for (const auto byte : digest) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

struct Release {
    std::wstring tag;
    std::wstring digest;
    size_t size;
};

/// @brief Reads the latest GitHub release and locates its Windows executable.
std::optional<Release> latestRelease(HINTERNET session, Version latest) {
    std::optional<Release> update;
    constexpr unsigned pageSize = 30;
    for (int page = 1; page <= 20; ++page) {
        const auto path = L"/repos" + std::wstring(repository) + L"/releases?per_page=" +
                          std::to_wstring(pageSize) + L"&page=" + std::to_wstring(page);
        const auto releases =
            JsonArray::Parse(winrt::to_hstring(get(session, L"api.github.com", path, 4 * 1024 * 1024)));
        for (uint32_t i = 0; i < releases.Size(); ++i) {
            const auto release = releases.GetObjectAt(i);
            if (release.GetNamedBoolean(L"draft", true))
                continue;
            const std::wstring tag = release.GetNamedString(L"tag_name", L"").c_str();
            const auto version = parseVersion(tag);
            if (!version || !(latest < *version))
                continue;
            const auto assets = release.GetNamedArray(L"assets");
            for (uint32_t j = 0; j < assets.Size(); ++j) {
                const auto asset = assets.GetObjectAt(j);
                if (asset.GetNamedString(L"name", L"") != L"Pearsonal.exe" ||
                    asset.GetNamedString(L"state", L"") != L"uploaded")
                    continue;
                const std::wstring digest = asset.GetNamedString(L"digest", L"").c_str();
                const auto size = asset.GetNamedNumber(L"size", 0);
                if (!validDigest(digest) || size <= 0 || size > maxExeBytes)
                    continue;
                latest = *version;
                update = Release{tag, digest, static_cast<size_t>(size)};
                break;
            }
        }
        if (releases.Size() < pageSize)
            return update;
    }
    throw std::runtime_error("too many releases to check safely");
}

class Arguments {
public:
    Arguments() : values(CommandLineToArgvW(GetCommandLineW(), &size)) {}

    ~Arguments() {
        LocalFree(values);
    }

    int size = 0;
    wchar_t** values;
};

std::wstring quote(std::wstring_view arg) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const auto c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        result.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(2 * slashes, L'\\');
    return result + L'"';
}

bool launch(const fs::path& exe, std::wstring command, bool inherit) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, inherit, 0, nullptr, nullptr, &startup,
                        &process))
        return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

void addArguments(std::wstring& command, const Arguments& original, int start) {
    for (int i = start; i < original.size; ++i)
        command += L' ' + quote(original.values[i]);
}

bool stageName(std::wstring_view name) {
    return name.size() == stagePrefix.size() + 32 && name.substr(0, stagePrefix.size()) == stagePrefix &&
           name.substr(stagePrefix.size()).find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos;
}

void cleanup(const fs::path& stage) {
    const auto flags = GetFileAttributesW(stage.c_str());
    if (!stageName(stage.filename().wstring()) || flags == INVALID_FILE_ATTRIBUTES ||
        !(flags & FILE_ATTRIBUTE_DIRECTORY) || (flags & FILE_ATTRIBUTE_REPARSE_POINT))
        return;
    for (const auto file : {stagedExe, helperExe, restoreExe})
        DeleteFileW((stage / file).c_str());
    RemoveDirectoryW(stage.c_str());
}

std::wstring makeStageName() {
    std::array<UCHAR, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("could not create an update folder");
    std::wstring name(stagePrefix);
    constexpr std::wstring_view hex = L"0123456789abcdef";
    for (const auto byte : random) {
        name += hex[byte >> 4];
        name += hex[byte & 15];
    }
    return name;
}

/// @brief Downloads and verifies an update before launching the replacement process.
bool stageUpdate(const fs::path& target, const std::string& data, std::wstring_view digest) {
    const Arguments oldArguments;
    if (!oldArguments.values || target.empty())
        return false;
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const auto lockPath = target.wstring() + L".update.lock";
    const auto lockHandle = CreateFileW(lockPath.c_str(), GENERIC_WRITE, 0, &inheritable, CREATE_NEW,
                                        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lockHandle == INVALID_HANDLE_VALUE)
        return false;
    const winrt::handle lock(lockHandle);
    const winrt::handle parent(
        OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, GetCurrentProcessId()));
    const winrt::handle ready(CreateEventW(&inheritable, TRUE, FALSE, nullptr));
    if (!parent || !ready)
        return false;
    const auto stage = target.parent_path() / makeStageName();
    if (!CreateDirectoryW(stage.c_str(), nullptr))
        return false;
    const auto candidate = stage / stagedExe;
    const auto helper = stage / helperExe;
    std::ofstream file(candidate, std::ios::binary);
    file.write(data.data(), data.size());
    file.close();
    DWORD type = 0;
    if (file && GetBinaryTypeW(candidate.c_str(), &type) && type == SCS_64BIT_BINARY &&
        CopyFileW(target.c_str(), helper.c_str(), TRUE)) {
        auto command = quote(helper.native()) + L" --pearsonal-apply-update " +
                       std::to_wstring(reinterpret_cast<uintptr_t>(parent.get())) + L' ' +
                       std::to_wstring(reinterpret_cast<uintptr_t>(ready.get())) + L' ' +
                       quote(target.native()) + L' ' + quote(digest);
        addArguments(command, oldArguments, 1);
        if (launch(helper, std::move(command), true) &&
            WaitForSingleObject(ready.get(), 5000) == WAIT_OBJECT_0) {
            std::cout.flush();
            return true;
        }
    }
    cleanup(stage);
    return false;
}

/// @brief Checks that a staged executable matches the expected digest.
bool verifiedFile(const fs::path& file, std::wstring_view digest) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(maxExeBytes))
        return false;
    std::string data(static_cast<size_t>(size), '\0');
    return input.seekg(0).read(data.data(), size) && sha256(data) == digest;
}

} // namespace

bool startUpdate(ChatWindow& window) {
    if (repository.empty())
        return false;
    const auto report = [&](std::string status) {
        if (window.hasRoomForm())
            window.setLobbyStatus(std::move(status));
        else
            std::cout << status << std::endl;
    };
    if (window.hasRoomForm())
        report("Checking for updates...");
    try {
        const Apartment apartment;
        const InternetHandle session(WinHttpOpen(L"Pearsonal Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session || !WinHttpSetTimeouts(session.get(), 3000, 3000, 4000, 5000)) {
            throw std::runtime_error("could not initialize HTTPS");
        }
        const auto current = parseVersion(winrt::to_hstring("v" PEARSONAL_VERSION).c_str());
        if (!current)
            throw std::runtime_error("the installed version is invalid");
        const auto update = latestRelease(session.get(), *current);
        if (!update) {
            if (window.hasRoomForm())
                report({});
            return false;
        }
        const auto version = winrt::to_string(update->tag);
        if (!window.confirmUpdate(version)) {
            if (window.hasRoomForm())
                report({});
            return false;
        }
        report("Downloading Pearsonal " + version + "...");
        // The tag is validated above. Build metadata uses an escaped '+' in the URL.
        auto tag = update->tag;
        if (const auto plus = tag.find(L'+'); plus != std::wstring::npos)
            tag.replace(plus, 1, L"%2B");
        const auto download = std::wstring(repository) + L"/releases/download/" + tag + L"/Pearsonal.exe";
        const auto data = get(session.get(), L"github.com", download, update->size);
        if (data.size() != update->size || sha256(data) != update->digest) {
            throw std::runtime_error("the downloaded file did not match the release checksum");
        }
        if (window.isClosing())
            return false;
        if (stageUpdate(runningExe(), data, update->digest))
            return true;
        report("Could not install the update. Starting the installed version.");
    } catch (const winrt::hresult_error&) {
        report("Could not read the GitHub release information. Starting the installed version.");
    } catch (const std::exception& error) {
        report("Update unavailable: " + std::string(error.what()) + ". Starting the installed version.");
    }
    return false;
}

int applyUpdate() {
    const auto helper = runningExe();
    const auto stage = helper.parent_path();
    const Arguments args;
    if (helper.filename() != helperExe || !stageName(stage.filename().wstring()) || args.size < 6 ||
        !numeric(args.values[2]) || !numeric(args.values[3]) || !validDigest(args.values[5]))
        return 1;
    const winrt::handle parent(reinterpret_cast<HANDLE>(_wcstoui64(args.values[2], nullptr, 10)));
    const winrt::handle ready(reinterpret_cast<HANDLE>(_wcstoui64(args.values[3], nullptr, 10)));
    const fs::path target(args.values[4]);
    std::wstring parentName(32768, L'\0');
    DWORD parentLength = static_cast<DWORD>(parentName.size());
    if (target.parent_path() != stage.parent_path() ||
        !QueryFullProcessImageNameW(parent.get(), 0, parentName.data(), &parentLength) ||
        _wcsicmp(target.c_str(), parentName.substr(0, parentLength).c_str()) != 0 || !SetEvent(ready.get()) ||
        WaitForSingleObject(parent.get(), waitMs) != WAIT_OBJECT_0)
        return 1;

    const auto candidate = stage / stagedExe;
    bool installed = false;
    try {
        if (verifiedFile(candidate, args.values[5])) {
            for (int attempt = 0; attempt < 20; ++attempt) {
                if (MoveFileExW(candidate.c_str(), target.c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                    installed = true;
                    break;
                }
                Sleep(100);
            }
        }
    } catch (const std::exception&) {
        // Restart the original if verification or replacement fails.
    }
    auto command = quote(target.native()) + L" --pearsonal-finish-update " +
                   std::to_wstring(GetCurrentProcessId()) + L' ' + quote(stage.filename().native());
    addArguments(command, args, 6);
    if (installed && launch(target, command, false))
        return 0;
    if (installed) {
        const auto restore = stage / restoreExe;
        if (!CopyFileW(helper.c_str(), restore.c_str(), TRUE) ||
            !MoveFileExW(restore.c_str(), target.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::wcerr << L"Could not restore Pearsonal. The previous executable is available at " << helper
                       << L".\n";
            return 1;
        }
    }
    std::cerr << "Could not install the update. Starting the installed version.\n";
    return launch(target, std::move(command), false) ? 0 : 1;
}

void finishUpdate(int& argc, char**& argv) {
    const Arguments args;
    if (args.size >= 4 && numeric(args.values[2]) && stageName(args.values[3])) {
        const winrt::handle updater(OpenProcess(SYNCHRONIZE, FALSE, wcstoul(args.values[2], nullptr, 10)));
        if (!updater || WaitForSingleObject(updater.get(), waitMs) == WAIT_OBJECT_0) {
            cleanup(runningExe().parent_path() / args.values[3]);
        }
    }
    const int internalArguments = argc < 4 ? argc - 1 : 3;
    argc -= internalArguments;
    argv += internalArguments;
}

} // namespace pearsonal
