#pragma once

#include <windows.h>
#include <winrt/base.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace pearsonal {

struct SharedFile {
    std::string hash;
    std::string name;
    std::uint64_t size = 0;
    bool soundboard = false;
};

struct TrackedFile {
    SharedFile file;
    std::filesystem::path path;
    std::wstring volume;
    std::uint64_t fileId = 0;
    std::uint64_t lastWrite = 0;
    DWORD serial = 0;
};

using FileIndex = std::map<std::string, TrackedFile, std::less<>>;

inline constexpr std::size_t maxSoundNameBytes = 80;

struct SoundboardEntry {
    std::uint64_t revision = 0;
    std::string author;
    std::string name; // An empty name is a deletion.

    /// @brief Orders soundboard edits using revision and author as tie-breakers.
    bool newerThan(const SoundboardEntry& other) const {
        return revision > other.revision || (revision == other.revision && author > other.author);
    }
};

using SoundboardCatalog = std::map<std::string, SoundboardEntry, std::less<>>;

/// @brief Converts binary data to lowercase hexadecimal.
std::string encodeFileBytes(std::string_view bytes);
/// @brief Decodes hexadecimal data and rejects malformed input.
std::optional<std::string> decodeFileBytes(std::string_view hex);
/// @brief Validates the length and characters of a hexadecimal identifier.
bool validFileHex(std::string_view text, size_t length);
/// @brief Checks whether a file name can safely be displayed and saved.
bool validSharedFileName(std::string_view name);
/// @brief Checks the length and allowed characters of a sound name.
bool validSoundName(std::string_view name);
/// @brief Collects file metadata and a content hash for sharing.
std::optional<TrackedFile> inspectSharedFile(const std::filesystem::path& path,
                                             const std::atomic<bool>& stopped);
/// @brief Opens a tracked file after checking that it matches the stored metadata.
winrt::handle openTrackedFile(const TrackedFile& file);
/// @brief Queries the resolved filesystem path for an open file handle.
std::wstring trackedFilePath(HANDLE file);
/// @brief Shows a tracked file in Windows Explorer.
bool revealTrackedFile(const TrackedFile& file);
/// @brief Loads the known local copies of files shared in a room.
FileIndex loadFileIndex(std::string_view room);
/// @brief Adds or updates a local copy in a room's file index.
bool saveFileIndexEntry(std::string_view room, const TrackedFile& file);
/// @brief Loads locally known soundboard entries and deletions.
SoundboardCatalog loadSoundboardCatalog(std::string_view room);
/// @brief Updates a soundboard entry when its revision is newer.
bool saveSoundboardEntry(std::string_view room, std::string_view hash, const SoundboardEntry& entry);
/// @brief Returns the local folder for Pearsonal downloads.
std::filesystem::path sharedDownloadsPath();
/// @brief Moves a verified download into the downloads folder without overwriting an existing file.
std::optional<std::filesystem::path> placeDownloadedFile(const std::filesystem::path& temporary,
                                                         std::string_view name);

} // namespace pearsonal
