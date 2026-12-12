#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "ui/profile_image.hpp"
#include "chat/chat_attachment.hpp"
#include "media/screen_capture.hpp"

#include <algorithm>
#include <filesystem>

namespace pearsonal {

ProfileImageBounds fitProfileCrop(ProfileCrop& crop, float aspect) {
    crop.zoom = std::clamp(crop.zoom, 1.0f, 4.0f);
    const ProfileImageBounds bounds{0.5f / (std::max(1.0f, aspect) * crop.zoom),
                                    (0.5f * std::min(1.0f, aspect)) / crop.zoom};
    crop.x = std::clamp(crop.x, bounds.halfWidth, 1.0f - bounds.halfWidth);
    crop.y = std::clamp(crop.y, bounds.halfHeight, 1.0f - bounds.halfHeight);
    return bounds;
}

std::string makeProfileThumbnail(const AppSettings& settings) {
    if (settings.profileImage.empty())
        return {};
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        return {};

    struct Apartment {
        HRESULT result;

        ~Apartment() {
            if (SUCCEEDED(result))
                CoUninitialize();
        }
    } apartment{initialized};

    try {
        const auto image = loadAttachmentImage(std::filesystem::u8path(settings.profileImage).wstring(), 512);
        const auto codec = createScreenCodec();
        if (!image || !codec)
            return {};
        auto crop = settings.profileCrop;
        const auto bounds = fitProfileCrop(crop, static_cast<float>(image->width) / image->height);
        for (const int size : {profileThumbnailSize, 48, 32}) {
            ScreenFrame preview{size, size, std::vector<std::uint8_t>(size * size * 4)};
            for (int y = 0; y < size; ++y) {
                const int sourceY = std::clamp(static_cast<int>((crop.y - bounds.halfHeight +
                                                                 (y + 0.5f) * 2 * bounds.halfHeight / size) *
                                                                image->height),
                                               0, image->height - 1);
                for (int x = 0; x < size; ++x) {
                    const int sourceX =
                        std::clamp(static_cast<int>((crop.x - bounds.halfWidth +
                                                     (x + 0.5f) * 2 * bounds.halfWidth / size) *
                                                    image->width),
                                   0, image->width - 1);
                    const auto* rgba = image->pixels.data() + (sourceY * image->width + sourceX) * 4;
                    auto* bgr = preview.pixels.data() + (y * size + x) * 4;
                    const float dx = x + 0.5f - size / 2.0f, dy = y + 0.5f - size / 2.0f;
                    const float radius = size / 2.0f;
                    const int alpha = dx * dx + dy * dy <= radius * radius ? rgba[3] : 0;
                    for (int component = 0; component < 3; ++component) {
                        bgr[component] = static_cast<std::uint8_t>(
                            (rgba[2 - component] * alpha + 24 * (255 - alpha)) / 255);
                    }
                }
            }
            auto jpeg = encodeScreenFrame(*codec.get(), preview, size, maxProfileThumbnailBytes);
            if (!jpeg.empty() && jpeg.size() <= maxProfileThumbnailBytes)
                return jpeg;
        }
    } catch (const std::filesystem::filesystem_error&) {
        return {};
    }
    return {};
}

} // namespace pearsonal
