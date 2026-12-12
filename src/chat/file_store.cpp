#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "chat/file_store.hpp"
#include "app/settings.hpp"

#include <bcrypt.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace pearsonal {
namespace {

constexpr std::string_view hexDigits = "0123456789abcdef";
constexpr DWORD readSharing = FILE_SHARE_READ | FILE_SHARE_DELETE;

winrt::handle fileHandle(HANDLE value) {
    return value == INVALID_HANDLE_VALUE ? winrt::handle{} : winrt::handle{value};
}

std::wstring wide(std::string_view text) {
    if (text.empty())
        return {};
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                            static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(length, L'\0');
    if (length)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                            result.data(), length);
    return result;
}

std::string utf8(std::wstring_view text) {
    if (text.empty())
        return {};
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                            static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(length, '\0');
    if (length)
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                            result.data(), length, nullptr, nullptr);
    return result;
}

std::uint64_t wordPair(DWORD high, DWORD low) {
    return (static_cast<std::uint64_t>(high) << 32) | low;
}

/// @brief Reads file identity, size, and timing data from its handle.
std::optional<BY_HANDLE_FILE_INFORMATION> fileInfo(HANDLE handle) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return std::nullopt;
    return info;
}

/// @brief Hashes the open file while allowing cancellation.
std::optional<std::string> hashFile(HANDLE handle, const std::atomic<bool>& stopped) {
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) != 0)
        return std::nullopt;
    std::array<unsigned char, 65536> buffer{};
    std::array<unsigned char, 32> digest{};
    bool success = false;
    while (!stopped) {
        DWORD read = 0;
        if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
            break;
        if (!read) {
            success = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0;
            break;
        }
        if (BCryptHashData(hash, buffer.data(), read, 0) != 0)
            break;
    }
    BCryptDestroyHash(hash);
    if (!success)
        return std::nullopt;
    return encodeFileBytes({reinterpret_cast<const char*>(digest.data()), digest.size()});
}

std::filesystem::path knownFolder(REFKNOWNFOLDERID id) {
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &value)))
        return {};
    const std::filesystem::path folder(value);
    CoTaskMemFree(value);
    return folder;
}

std::filesystem::path indexPath(std::string_view room) {
    const auto key = roomCodeKey(room);
    if (!validRoomKey(key))
        return {};
    const auto folder = knownFolder(FOLDERID_LocalAppData);
    return folder.empty() ? std::filesystem::path{} : folder / "Pearsonal" / "files" / (key + ".txt");
}

std::filesystem::path soundboardPath(std::string_view room) {
    auto path = indexPath(room);
    if (!path.empty())
        path.replace_extension(".soundboard");
    return path;
}

/// @brief Parses locally stored soundboard records and deletions.
SoundboardCatalog readSoundboardCatalog(const std::filesystem::path& path) {
    SoundboardCatalog catalog;
    if (path.empty())
        return catalog;
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);) {
        std::istringstream row(line);
        std::string hash;
        SoundboardEntry entry;
        if (row >> hash >> entry.revision >> entry.author >> std::quoted(entry.name) &&
            validFileHex(hash, 64) && entry.revision && validFileHex(entry.author, 32) &&
            (entry.name.empty() || validSoundName(entry.name))) {
            catalog.insert_or_assign(std::move(hash), std::move(entry));
        }
    }
    return catalog;
}

/// @brief Parses stored file identities and paths for a room.
FileIndex readIndex(const std::filesystem::path& path) {
    FileIndex result;
    if (path.empty())
        return result;
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);) {
        std::istringstream row(line);
        TrackedFile item;
        std::string location, volume;
        if (row >> item.file.hash >> item.file.size >> item.fileId >> item.lastWrite >> item.serial >>
                std::quoted(item.file.name) >> std::quoted(location) >> std::quoted(volume) &&
            validFileHex(item.file.hash, 64) && validSharedFileName(item.file.name)) {
            item.path = wide(location);
            item.volume = wide(volume);
            int soundboard = 0;
            if (row >> soundboard)
                item.file.soundboard = soundboard == 1;
            if (item.path.is_absolute())
                result.insert_or_assign(item.file.hash, std::move(item));
        }
    }
    return result;
}

/// @brief Checks that a file handle still identifies the tracked copy.
bool matches(const TrackedFile& tracked, HANDLE handle) {
    const auto info = fileInfo(handle);
    return info && wordPair(info->nFileSizeHigh, info->nFileSizeLow) == tracked.file.size &&
           wordPair(info->ftLastWriteTime.dwHighDateTime, info->ftLastWriteTime.dwLowDateTime) ==
               tracked.lastWrite &&
           (!tracked.fileId || (info->dwVolumeSerialNumber == tracked.serial &&
                                wordPair(info->nFileIndexHigh, info->nFileIndexLow) == tracked.fileId));
}

std::wstring pathFromHandle(HANDLE handle, DWORD flags) {
    std::wstring path(32768, L'\0');
    const auto length =
        GetFinalPathNameByHandleW(handle, path.data(), static_cast<DWORD>(path.size()), flags);
    if (!length || length >= path.size())
        return {};
    path.resize(length);
    return path;
}

} // namespace

bool validFileHex(std::string_view text, size_t length) {
    return text.size() == length && text.find_first_not_of(hexDigits) == std::string_view::npos;
}

std::string encodeFileBytes(std::string_view bytes) {
    std::string result;
    result.reserve(bytes.size() * 2);
    for (unsigned char byte : bytes) {
        result += hexDigits[byte >> 4];
        result += hexDigits[byte & 15];
    }
    return result;
}

std::optional<std::string> decodeFileBytes(std::string_view hex) {
    if (hex.size() % 2 || !validFileHex(hex, hex.size()))
        return std::nullopt;
    std::string result(hex.size() / 2, '\0');
    for (size_t i = 0; i < result.size(); ++i) {
        result[i] = static_cast<char>((hexDigits.find(hex[2 * i]) << 4) | hexDigits.find(hex[2 * i + 1]));
    }
    return result;
}

bool validSharedFileName(std::string_view name) {
    if (name.empty() || name.size() > 1020)
        return false;
    const auto filename = wide(name);
    if (filename.empty() || filename.size() > 255 || filename.back() == L'.' || filename.back() == L' ' ||
        filename.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos ||
        std::any_of(filename.begin(), filename.end(), [](wchar_t ch) { return ch < 32; }))
        return false;

    auto stem = filename.substr(0, filename.find(L'.'));
    while (!stem.empty() && stem.back() == L' ')
        stem.pop_back();
    std::transform(stem.begin(), stem.end(), stem.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towupper(ch)); });
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL")
        return false;
    return !(stem.size() == 4 && (stem.compare(0, 3, L"COM") == 0 || stem.compare(0, 3, L"LPT") == 0) &&
             std::wstring_view(L"123456789\u00b9\u00b2\u00b3").find(stem.back()) != std::wstring_view::npos);
}

bool validSoundName(std::string_view name) {
    return !name.empty() && name.size() <= maxSoundNameBytes &&
           name.find_first_not_of(' ') != std::string_view::npos &&
           std::none_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }) &&
           !wide(name).empty();
}

std::optional<TrackedFile> inspectSharedFile(const std::filesystem::path& path,
                                             const std::atomic<bool>& stopped) {
    const auto name = utf8(path.filename().native());
    if (!validSharedFileName(name))
        return std::nullopt;
    const auto handle = fileHandle(CreateFileW(path.c_str(), GENERIC_READ, readSharing, nullptr,
                                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!handle)
        return std::nullopt;
    const auto info = fileInfo(handle.get());
    if (!info)
        return std::nullopt;
    const auto hash = hashFile(handle.get(), stopped);
    if (!hash)
        return std::nullopt;
    TrackedFile result{{*hash, name, wordPair(info->nFileSizeHigh, info->nFileSizeLow)},
                       path,
                       {},
                       wordPair(info->nFileIndexHigh, info->nFileIndexLow),
                       wordPair(info->ftLastWriteTime.dwHighDateTime, info->ftLastWriteTime.dwLowDateTime),
                       info->dwVolumeSerialNumber};
    std::wstring mount(32768, L'\0');
    wchar_t volume[MAX_PATH]{};
    if (GetVolumePathNameW(path.c_str(), mount.data(), static_cast<DWORD>(mount.size())) &&
        GetVolumeNameForVolumeMountPointW(mount.c_str(), volume, MAX_PATH))
        result.volume = volume;
    return result;
}

winrt::handle openTrackedFile(const TrackedFile& file) {
    auto handle = fileHandle(CreateFileW(file.path.c_str(), GENERIC_READ, readSharing, nullptr, OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL, nullptr));
    if (handle && matches(file, handle.get()))
        return handle;
    if (!file.fileId || file.volume.empty())
        return {};
    const auto volume = fileHandle(CreateFileW(file.volume.c_str(), FILE_READ_ATTRIBUTES,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!volume)
        return {};
    FILE_ID_DESCRIPTOR id{};
    id.dwSize = sizeof(id);
    id.Type = FileIdType;
    id.FileId.QuadPart = static_cast<LONGLONG>(file.fileId);
    handle = fileHandle(
        OpenFileById(volume.get(), &id, GENERIC_READ, readSharing, nullptr, FILE_ATTRIBUTE_NORMAL));
    if (!handle || !matches(file, handle.get()))
        return {};

    auto actual = pathFromHandle(handle.get(), FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
    if (actual.empty())
        return {};
    std::transform(actual.begin(), actual.end(), actual.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    if (actual.find(L"\\$recycle.bin\\") != std::wstring::npos)
        return {};
    return handle;
}

bool revealTrackedFile(const TrackedFile& file) {
    const auto handle = openTrackedFile(file);
    if (!handle)
        return false;
    auto path = trackedFilePath(handle.get());
    if (path.empty())
        path = pathFromHandle(handle.get(), FILE_NAME_OPENED | VOLUME_NAME_DOS);
    if (path.empty())
        path = pathFromHandle(handle.get(), FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
    if (path.empty())
        return false;

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return false;
    PIDLIST_ABSOLUTE item = nullptr;
    auto parsed = SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr);
    if (FAILED(parsed)) {
        CoTaskMemFree(item);
        item = nullptr;
        // The shell may require a conventional drive-letter or UNC path.
        if (path.compare(0, 8, L"\\\\?\\UNC\\") == 0)
            path.replace(0, 8, L"\\\\");
        else if (path.size() > 5 && path.compare(0, 4, L"\\\\?\\") == 0 && path[5] == L':')
            path.erase(0, 4);
        parsed = SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr);
    }
    const bool shown =
        SUCCEEDED(parsed) && item && SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0));
    CoTaskMemFree(item);
    CoUninitialize();
    return shown;
}

std::wstring trackedFilePath(HANDLE file) {
    return pathFromHandle(file, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
}

FileIndex loadFileIndex(std::string_view room) {
    return readIndex(indexPath(room));
}

bool saveFileIndexEntry(std::string_view room, const TrackedFile& file) {
    const auto path = indexPath(room);
    if (path.empty() || utf8(file.path.native()).empty())
        return false;
    const auto lockName = L"Local\\Pearsonal.Files." + path.stem().wstring();
    winrt::handle lock(CreateMutexW(nullptr, FALSE, lockName.c_str()));
    if (!lock)
        return false;
    const auto wait = WaitForSingleObject(lock.get(), 1000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
        return false;

    struct Unlock {
        HANDLE handle;

        ~Unlock() {
            ReleaseMutex(handle);
        }
    } unlock{lock.get()};

    auto entries = readIndex(path);
    auto updated = file;
    if (const auto prior = entries.find(file.file.hash);
        !updated.file.soundboard && prior != entries.end() && prior->second.file.soundboard) {
        updated.file.soundboard = true;
        updated.file.name = prior->second.file.name;
    }
    entries.insert_or_assign(file.file.hash, std::move(updated));
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return false;
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream output(temporary, std::ios::trunc);
    for (const auto& entry : entries) {
        const auto& item = entry.second;
        output << item.file.hash << ' ' << item.file.size << ' ' << item.fileId << ' ' << item.lastWrite
               << ' ' << item.serial << ' ' << std::quoted(item.file.name) << ' '
               << std::quoted(utf8(item.path.native())) << ' ' << std::quoted(utf8(item.volume));
        if (item.file.soundboard)
            output << " 1";
        output << '\n';
    }
    output.close();
    if (output &&
        MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    std::filesystem::remove(temporary, error);
    return false;
}

SoundboardCatalog loadSoundboardCatalog(std::string_view room) {
    return readSoundboardCatalog(soundboardPath(room));
}

bool saveSoundboardEntry(std::string_view room, std::string_view hash, const SoundboardEntry& entry) {
    const auto path = soundboardPath(room);
    if (path.empty())
        return false;
    const auto lockName = L"Local\\Pearsonal.Soundboard." + path.stem().wstring();
    winrt::handle lock(CreateMutexW(nullptr, FALSE, lockName.c_str()));
    if (!lock)
        return false;
    const auto wait = WaitForSingleObject(lock.get(), 1000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
        return false;

    struct Unlock {
        HANDLE handle;

        ~Unlock() {
            ReleaseMutex(handle);
        }
    } unlock{lock.get()};

    auto catalog = readSoundboardCatalog(path);
    if (const auto current = catalog.find(hash);
        current != catalog.end() && !entry.newerThan(current->second))
        return true;
    catalog.insert_or_assign(std::string(hash), entry);
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return false;
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream output(temporary, std::ios::trunc);
    for (const auto& [key, sound] : catalog) {
        output << key << ' ' << sound.revision << ' ' << sound.author << ' ' << std::quoted(sound.name)
               << '\n';
    }
    output.close();
    if (output &&
        MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    std::filesystem::remove(temporary, error);
    return false;
}

std::filesystem::path sharedDownloadsPath() {
    const auto downloads = knownFolder(FOLDERID_Downloads);
    return downloads.empty() ? std::filesystem::path{} : downloads / "Pearsonal";
}

std::optional<std::filesystem::path> placeDownloadedFile(const std::filesystem::path& temporary,
                                                         std::string_view name) {
    if (!validSharedFileName(name))
        return std::nullopt;
    const std::filesystem::path filename(wide(name));
    auto stem = filename.stem().wstring();
    auto extension = filename.extension().wstring();
    auto target = temporary.parent_path() / filename;
    for (unsigned collision = 0; collision < 1000; ++collision) {
        if (MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
            return target;
        const auto error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS && error != ERROR_INVALID_NAME)
            return std::nullopt;
        const auto suffix = L" (" + std::to_wstring(collision + 1) + L")";
        const auto shortenedExtension = extension.substr(0, 80);
        auto shortenedStem = stem.substr(0, 255 - suffix.size() - shortenedExtension.size());
        if (!shortenedStem.empty() && IS_HIGH_SURROGATE(shortenedStem.back()))
            shortenedStem.pop_back();
        target = temporary.parent_path() / (shortenedStem + suffix + shortenedExtension);
    }
    return std::nullopt;
}

} // namespace pearsonal
