#pragma once

#include "app/settings.hpp"

namespace pearsonal {

inline constexpr std::size_t maxProfileThumbnailBytes = 1536;
inline constexpr int profileThumbnailSize = 64;

/// @brief Checks the size and format of an incoming profile thumbnail.
inline bool validProfileThumbnail(std::string_view jpeg) {
    return jpeg.size() >= 4 && jpeg.size() <= maxProfileThumbnailBytes && jpeg.substr(0, 2) == "\xff\xd8" &&
           jpeg.substr(jpeg.size() - 2) == "\xff\xd9";
}

struct ProfileImageBounds {
    float halfWidth;
    float halfHeight;
};

/// @brief Clamps the crop so it remains inside the source image.
ProfileImageBounds fitProfileCrop(ProfileCrop& crop, float aspect);
/// @brief Crops the local profile picture and encodes a thumbnail for peers.
std::string makeProfileThumbnail(const AppSettings& settings);

} // namespace pearsonal
