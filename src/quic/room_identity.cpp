#include "quic/room_identity.hpp"

#include <bcrypt.h>
#include <shlobj.h>
#include <wincrypt.h>

#include <array>

namespace pearsonal::quic {
namespace {

using SecretBytes = std::array<BYTE, 32>;

/// @brief Reads the room's persistent local identity from its locked handle.
bool readKey(HANDLE slot, SecretBytes& key) {
    std::array<BYTE, 1024> encrypted{};
    DWORD size = 0;
    if (!ReadFile(slot, encrypted.data(), static_cast<DWORD>(encrypted.size()), &size, nullptr) ||
        size == 0) {
        return false;
    }

    DATA_BLOB input{size, encrypted.data()};
    DATA_BLOB result{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &result)) {
        return false;
    }
    const bool valid = result.cbData == key.size();
    if (valid) {
        CopyMemory(key.data(), result.pbData, key.size());
    }
    SecureZeroMemory(result.pbData, result.cbData);
    LocalFree(result.pbData);
    return valid;
}

/// @brief Creates a new persistent identity when no valid key exists.
bool writeKey(HANDLE slot, SecretBytes& key) {
    if (BCryptGenRandom(nullptr, key.data(), static_cast<ULONG>(key.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return false;
    }

    DATA_BLOB input{static_cast<DWORD>(key.size()), key.data()};
    DATA_BLOB encrypted{};
    if (!CryptProtectData(&input, L"Pearsonal room identity", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &encrypted)) {
        return false;
    }
    DWORD written = 0;
    const bool saved = WriteFile(slot, encrypted.pbData, encrypted.cbData, &written, nullptr) &&
                       written == encrypted.cbData && FlushFileBuffers(slot);
    LocalFree(encrypted.pbData);
    return saved;
}

} // namespace

RoomIdentity::RoomIdentity(std::string_view code) {
    PWSTR localAppData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData))) {
        return;
    }
    // Reuse existing room identities so the rename preserves participant numbers.
    std::wstring folder = std::wstring(localAppData) + L"\\p2pChat";
    CoTaskMemFree(localAppData);
    if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return;
    }

    // Keep an exclusive handle while the room is open so each window has its own identity.
    const auto room = folder + L"\\room-" + std::wstring(code.begin(), code.end());
    for (wchar_t number = L'1'; number <= L'8'; ++number) {
        const auto path = room + L'-' + number + L".key";
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            continue;
        }
        SecretBytes key{};
        LARGE_INTEGER size{};
        const bool available =
            GetFileSizeEx(file, &size) && (size.QuadPart == 0 ? writeKey(file, key) : readKey(file, key));
        if (available) {
            slot = file;
            constexpr std::string_view hex = "0123456789abcdef";
            secret.reserve(key.size() * 2);
            for (const BYTE byte : key) {
                secret.push_back(hex[byte >> 4]);
                secret.push_back(hex[byte & 15]);
            }
        } else {
            CloseHandle(file);
        }
        SecureZeroMemory(key.data(), key.size());
        if (available) {
            return;
        }
    }
}

RoomIdentity::~RoomIdentity() {
    SecureZeroMemory(secret.data(), secret.size());
    if (slot != INVALID_HANDLE_VALUE) {
        CloseHandle(slot);
    }
}

} // namespace pearsonal::quic
