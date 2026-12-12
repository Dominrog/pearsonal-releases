#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "chat/chat_attachment.hpp"
#include "chat/file_store.hpp"
#include "media/media_foundation.hpp"
#include "quic/mesh_channel.hpp"
#include "media/screen_capture.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstring>

namespace pearsonal {
namespace {

constexpr UINT previewExtent = 112;
constexpr std::size_t previewJpegBytes = 900;

/// @brief Fits preview dimensions within the requested extent.
std::pair<UINT, UINT> previewSize(UINT width, UINT height, UINT extent = previewExtent) {
    const auto scale = std::min(1.0, static_cast<double>(extent) / std::max(width, height));
    return {std::max(1u, static_cast<UINT>(width * scale)), std::max(1u, static_cast<UINT>(height * scale))};
}

std::optional<ScreenFrame> imagePreview(IWICImagingFactory& codec, const std::wstring& path, UINT extent,
                                        const GUID& pixelFormat) {
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICBitmapScaler> scaler;
    winrt::com_ptr<IWICFormatConverter> convert;
    UINT width = 0, height = 0;
    if (FAILED(codec.CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                               WICDecodeMetadataCacheOnDemand, decoder.put())) ||
        FAILED(decoder->GetFrame(0, frame.put())) || FAILED(frame->GetSize(&width, &height)) || !width ||
        !height || static_cast<std::uint64_t>(width) * height > 64 * 1024 * 1024)
        return std::nullopt;
    const auto [w, h] = previewSize(width, height, extent);
    if (FAILED(codec.CreateBitmapScaler(scaler.put())) ||
        FAILED(scaler->Initialize(frame.get(), w, h, WICBitmapInterpolationModeFant)) ||
        FAILED(codec.CreateFormatConverter(convert.put())) ||
        FAILED(convert->Initialize(scaler.get(), pixelFormat, WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom)))
        return std::nullopt;
    ScreenFrame thumbnail{static_cast<int>(w), static_cast<int>(h), std::vector<std::uint8_t>(w * h * 4)};
    if (FAILED(convert->CopyPixels(nullptr, w * 4, static_cast<UINT>(thumbnail.pixels.size()),
                                   thumbnail.pixels.data()))) {
        return std::nullopt;
    }
    return thumbnail;
}

/// @brief Reads a video frame through Media Foundation for an attachment thumbnail.
std::optional<ScreenFrame> readVideoPreview(const MediaFoundation& media, const std::wstring& path) {
    winrt::com_ptr<IMFAttributes> attributes;
    winrt::com_ptr<IMFSourceReader> reader;
    winrt::com_ptr<IMFMediaType> format;
    constexpr DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    if (FAILED(media.createAttributes(attributes.put(), 1)) ||
        FAILED(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) ||
        FAILED(media.createReader(path.c_str(), attributes.get(), reader.put())) ||
        FAILED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
        FAILED(reader->SetStreamSelection(video, TRUE)) || FAILED(media.createMediaType(format.put())) ||
        FAILED(format->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(format->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) ||
        FAILED(reader->SetCurrentMediaType(video, nullptr, format.get())))
        return std::nullopt;

    winrt::com_ptr<IMFSample> sample;
    for (int attempts = 0; attempts < 12 && !sample; ++attempts) {
        DWORD flags = 0;
        if (FAILED(reader->ReadSample(video, 0, nullptr, &flags, nullptr, sample.put())) ||
            (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)))
            return std::nullopt;
    }
    UINT32 width = 0, height = 0;
    winrt::com_ptr<IMFMediaType> actual;
    winrt::com_ptr<IMFMediaBuffer> buffer;
    if (!sample || FAILED(reader->GetCurrentMediaType(video, actual.put())) ||
        FAILED(MFGetAttributeSize(actual.get(), MF_MT_FRAME_SIZE, &width, &height)) || !width || !height ||
        width > 8192 || height > 8192 || FAILED(sample->ConvertToContiguousBuffer(buffer.put())))
        return std::nullopt;

    UINT32 mediaStride = 0;
    LONG stride = 0;
    if (SUCCEEDED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE, &mediaStride)))
        stride = static_cast<LONG>(mediaStride);
    else if (FAILED(media.getStride(MFVideoFormat_RGB32.Data1, width, &stride)))
        return std::nullopt;
    const auto pitch = static_cast<std::size_t>(std::abs(static_cast<std::int64_t>(stride)));
    if (pitch < width * 4)
        return std::nullopt;

    BYTE* bytes = nullptr;
    DWORD length = 0;
    const auto [w, h] = previewSize(width, height);
    ScreenFrame thumbnail{static_cast<int>(w), static_cast<int>(h), std::vector<std::uint8_t>(w * h * 4)};
    if (FAILED(buffer->Lock(&bytes, nullptr, &length)))
        return std::nullopt;
    if (pitch > length / height) {
        buffer->Unlock();
        return std::nullopt;
    }
    for (UINT y = 0; y < h; ++y) {
        const auto row = y * height / h;
        const auto* source = bytes + (stride < 0 ? height - 1 - row : row) * pitch;
        for (UINT x = 0; x < w; ++x) {
            std::memcpy(thumbnail.pixels.data() + (y * w + x) * 4, source + (x * width / w) * 4, 4);
        }
    }
    buffer->Unlock();
    return thumbnail;
}

std::optional<ScreenFrame> videoPreview(const std::wstring& path) {
    const auto* media = mediaFoundation();
    if (!media || FAILED(media->startup(MF_VERSION, MFSTARTUP_FULL)))
        return std::nullopt;
    auto thumbnail = readVideoPreview(*media, path);
    media->shutdown();
    return thumbnail;
}

/// @brief Compresses an attachment preview as JPEG for transport in chat.
std::string previewJpeg(AttachmentMedia kind, const std::wstring& path) {
    if (kind == AttachmentMedia::File || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return {};
    std::string jpeg;
    {
        auto codec = createScreenCodec();
        if (codec) {
            const auto frame =
                kind == AttachmentMedia::Image
                    ? imagePreview(*codec.get(), path, previewExtent, GUID_WICPixelFormat32bppBGR)
                    : videoPreview(path);
            if (frame) {
                for (int height = frame->height; height >= 1; height /= 2) {
                    jpeg = encodeScreenFrame(*codec.get(), *frame, height, previewJpegBytes);
                    if (!jpeg.empty() && jpeg.size() <= previewJpegBytes)
                        break;
                    jpeg.clear();
                }
            }
        }
    }
    CoUninitialize();
    return jpeg;
}

std::string_view nextField(std::string_view& text) {
    const auto separator = text.find(' ');
    const auto value = text.substr(0, separator);
    text.remove_prefix(separator == std::string_view::npos ? text.size() : separator + 1);
    return value;
}

} // namespace

AttachmentMedia attachmentMedia(std::string_view name) {
    const auto dot = name.find_last_of('.');
    if (dot == std::string_view::npos)
        return AttachmentMedia::File;
    auto extension = std::string(name.substr(dot));
    for (auto& ch : extension)
        if (ch >= 'A' && ch <= 'Z')
            ch += 'a' - 'A';
    for (const auto* image : {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".tif", ".tiff", ".webp", ".heic"}) {
        if (extension == image)
            return AttachmentMedia::Image;
    }
    for (const auto* video : {".mp4", ".m4v", ".mov", ".wmv", ".avi", ".mkv", ".webm", ".mpeg", ".mpg"}) {
        if (extension == video)
            return AttachmentMedia::Video;
    }
    return AttachmentMedia::File;
}

std::shared_ptr<const ScreenFrame> loadAttachmentImage(const std::wstring& path, unsigned extent) {
    if (auto codec = createScreenCodec()) {
        if (auto image = imagePreview(*codec.get(), path, extent, GUID_WICPixelFormat32bppRGBA)) {
            return std::make_shared<ScreenFrame>(std::move(*image));
        }
    }
    return {};
}

std::string makeChatAttachment(const SharedFile& file, const std::wstring& localPath) {
    auto text = std::string(attachmentPrefix) + file.hash + ' ' + std::to_string(file.size) + ' ' +
                encodeFileBytes(file.name);
    const auto preview = previewJpeg(attachmentMedia(file.name), localPath);
    if (!preview.empty() && text.size() + 1 + 2 * preview.size() <= quic::maxChatMessageBytes) {
        text += ' ' + encodeFileBytes(preview);
    }
    return text;
}

std::optional<ChatAttachment> parseChatAttachment(std::string_view text) {
    if (text.substr(0, attachmentPrefix.size()) != attachmentPrefix)
        return std::nullopt;
    text.remove_prefix(attachmentPrefix.size());
    const auto hash = nextField(text);
    const auto size = nextField(text);
    const auto name = nextField(text);
    std::uint64_t bytes = 0;
    if (!validFileHex(hash, 64) || size.empty() || name.size() > 2040 || text.size() > 2 * previewJpegBytes)
        return std::nullopt;
    const auto number = std::from_chars(size.data(), size.data() + size.size(), bytes);
    if (number.ec != std::errc{} || number.ptr != size.data() + size.size() || bytes > INT64_MAX)
        return std::nullopt;
    auto filename = decodeFileBytes(name);
    if (!filename || !validSharedFileName(*filename))
        return std::nullopt;
    auto jpeg = decodeFileBytes(text);
    return ChatAttachment{std::string(hash), std::move(*filename), bytes,
                          jpeg ? std::move(*jpeg) : std::string{}};
}

std::string makeChatReply(std::string_view quote, std::string_view text) {
    return std::string(replyPrefix) + encodeFileBytes(quote) + ' ' + std::string(text);
}

std::optional<ChatReply> parseChatReply(std::string_view text) {
    if (text.substr(0, replyPrefix.size()) != replyPrefix)
        return std::nullopt;
    text.remove_prefix(replyPrefix.size());
    const auto quote = nextField(text);
    if (quote.empty() || quote.size() > 480 || text.empty())
        return std::nullopt;
    auto decoded = decodeFileBytes(quote);
    if (!decoded || decoded->find_first_of("\r\n\0", 0, 3) != std::string::npos ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, decoded->data(),
                             static_cast<int>(decoded->size()), nullptr, 0)) {
        return std::nullopt;
    }
    return ChatReply{std::move(*decoded), text};
}

std::string describeChatMessage(std::string_view text) {
    const auto separator = text.find("> ");
    const auto prefix =
        separator == std::string_view::npos ? std::string_view{} : text.substr(0, separator + 2);
    auto body = text.substr(prefix.size());
    if (const auto reply = parseChatReply(body))
        body = reply->text;
    if (const auto attachment = parseChatAttachment(body))
        return std::string(prefix) + attachment->name;
    return std::string(prefix) + std::string(body);
}

} // namespace pearsonal
