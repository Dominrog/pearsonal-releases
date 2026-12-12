#pragma once

#include <string_view>

namespace pearsonal {

/// @brief Checks whether the given text should use the emoji renderer.
bool isChatEmoji(unsigned codepoint);
/// @brief Returns a cached texture for the requested emoji and text size.
unsigned emojiTexture(std::string_view text);
/// @brief Releases the OpenGL textures in the emoji cache.
void clearEmojiTextures();

} // namespace pearsonal
