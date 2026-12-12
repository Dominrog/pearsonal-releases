#pragma once

#include "media/screen_share.hpp"

#include <optional>

namespace pearsonal {

struct SharedFile;

enum class AttachmentMedia { File, Image, Video };

struct ChatAttachment {
    std::string hash;
    std::string name;
    std::uint64_t size = 0;
    std::string jpeg;
};

inline constexpr std::string_view attachmentPrefix = "[Pearsonal attachment v1] ";
/// @brief Classifies an attachment by its file extension.
AttachmentMedia attachmentMedia(std::string_view name);
/// @brief Builds a chat payload for a shared file and its preview.
std::string makeChatAttachment(const SharedFile& file, const std::wstring& localPath);
/// @brief Validates and decodes a chat attachment payload.
std::optional<ChatAttachment> parseChatAttachment(std::string_view text);
/// @brief Loads an image and scales it to the requested preview extent.
std::shared_ptr<const ScreenFrame> loadAttachmentImage(const std::wstring& path, unsigned extent = 640);

struct ChatReply {
    std::string quote;
    std::string_view text;
};

inline constexpr std::string_view replyPrefix = "[Pearsonal reply v1] ";
/// @brief Encodes a reply with its quoted message.
std::string makeChatReply(std::string_view quote, std::string_view text);
/// @brief Extracts the quoted message and reply text.
std::optional<ChatReply> parseChatReply(std::string_view text);
/// @brief Produces readable text for previews and history searches.
std::string describeChatMessage(std::string_view text);

} // namespace pearsonal
