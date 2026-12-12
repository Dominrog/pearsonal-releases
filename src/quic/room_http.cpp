#include "quic/room_http.hpp"
#include "app/settings.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <memory>

namespace pearsonal::quic {
namespace {

struct CloseInternetHandle {
    void operator()(void* handle) const {
        WinHttpCloseHandle(handle);
    }
};

using InternetHandle = std::unique_ptr<void, CloseInternetHandle>;

} // namespace

std::optional<Tracker> Tracker::fromSettings(const AppSettings& settings) {
    return fromUrl(settings.customTrackerUrl);
}

std::optional<Tracker> Tracker::fromUrl(std::string_view url) {
    const auto first = url.find_first_not_of(" \t");
    if (first == std::string_view::npos)
        return std::nullopt;
    url = url.substr(first, url.find_last_not_of(" \t") - first + 1);
    if (url.size() > 520 ||
        url.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.:/[]") !=
            std::string_view::npos)
        return std::nullopt;

    std::wstring address(url.begin(), url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(address.c_str(), static_cast<DWORD>(address.size()), ICU_REJECT_USERPWD, &parts) ||
        parts.nScheme != INTERNET_SCHEME_HTTPS || !parts.dwHostNameLength || !parts.nPort ||
        parts.dwExtraInfoLength ||
        (parts.dwUrlPathLength && std::wstring_view(parts.lpszUrlPath, parts.dwUrlPathLength) != L"/"))
        return std::nullopt;

    Tracker tracker;
    tracker.host.assign(parts.lpszHostName, parts.dwHostNameLength);
    std::transform(tracker.host.begin(), tracker.host.end(), tracker.host.begin(),
                   [](wchar_t ch) { return ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch; });
    tracker.port = parts.nPort;
    std::string host;
    host.reserve(tracker.host.size());
    for (const auto ch : tracker.host)
        host += static_cast<char>(ch);
    auto origin = host + ':' + std::to_string(tracker.port);
    std::array<unsigned char, 32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(origin.data()),
                   static_cast<ULONG>(origin.size()), digest.data(), static_cast<ULONG>(digest.size())) != 0)
        return std::nullopt;
    tracker.roomPrefix = "TRACKER-";
    constexpr char hex[] = "0123456789ABCDEF";
    for (const auto byte : digest) {
        tracker.roomPrefix += hex[byte >> 4];
        tracker.roomPrefix += hex[byte & 15];
    }
    tracker.roomPrefix += '-';
    return tracker;
}

std::string Tracker::roomKey(std::string_view code) const {
    return roomPrefix + roomCodeKey(code);
}

bool Tracker::ownsRoom(std::string_view key) const {
    return key.size() == roomPrefix.size() + 12 && key.substr(0, roomPrefix.size()) == roomPrefix;
}

std::string trackerRoomCode(std::string_view key) {
    return std::string(key.size() == 85 && key.substr(0, 8) == "TRACKER-" ? key.substr(73) : key);
}

std::string Tracker::test() const {
    auto reply = request(L"GET", L"/health", {}, {});
    if (!reply.status)
        return "Could not reach the tracker over HTTPS.";
    reply.body.erase(
        std::remove_if(reply.body.begin(), reply.body.end(),
                       [](char ch) { return ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t'; }),
        reply.body.end());
    if (reply.status == 200 && reply.body == R"({"ready":true})")
        return std::string(readyMessage);
    return "The tracker did not pass the health check (HTTP " + std::to_string(reply.status) + ").";
}

RoomResponse Tracker::post(const std::wstring& path, std::string_view body, std::string_view token) const {
    return request(L"POST", path, body, token);
}

RoomResponse Tracker::request(const wchar_t* method, const std::wstring& path, std::string_view body,
                              std::string_view token) const {
    const InternetHandle session(WinHttpOpen(L"Pearsonal/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 10000)) {
        return {};
    }

    const InternetHandle connection(WinHttpConnect(session.get(), host.c_str(), port, 0));
    if (!connection) {
        return {};
    }
    const InternetHandle request(WinHttpOpenRequest(connection.get(), method, path.c_str(), nullptr,
                                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                    WINHTTP_FLAG_SECURE));
    if (!request) {
        return {};
    }

    DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) {
        return {};
    }
    std::wstring headers = L"Content-Type: text/plain; charset=utf-8\r\n";
    if (!token.empty()) {
        headers += L"Authorization: Bearer ";
        headers.append(token.begin(), token.end());
        headers += L"\r\n";
    }
    const auto length = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(request.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
                            length ? const_cast<char*>(body.data()) : WINHTTP_NO_REQUEST_DATA, length, length,
                            0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        return {};
    }

    RoomResponse response;
    DWORD statusSize = sizeof(response.status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &response.status, &statusSize,
                             WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    std::array<char, 512> buffer;
    for (DWORD received = 0;;) {
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &received) ||
            response.body.size() + received > 65'536) {
            return {};
        }
        if (received == 0) {
            return response;
        }
        response.body.append(buffer.data(), received);
    }
}

} // namespace pearsonal::quic
