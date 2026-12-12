#include "ui/emoji.hpp"
#include "media/screen_capture.hpp"

#include <GLFW/glfw3.h>
#include <d2d1.h>
#include <dwrite.h>

#include <array>
#include <unordered_map>

namespace pearsonal {
namespace {

constexpr UINT size = 48;
std::unordered_map<std::string, GLuint> textures;

/// @brief Renders a color emoji glyph into an OpenGL texture.
GLuint renderEmoji(std::string_view text) {
    auto wide = winrt::to_hstring(text);
    auto factory = createScreenCodec();
    winrt::com_ptr<IUnknown> writeFactory;
    winrt::com_ptr<ID2D1Factory> drawing;
    winrt::com_ptr<IWICBitmap> bitmap;
    winrt::com_ptr<ID2D1RenderTarget> target;
    winrt::com_ptr<ID2D1SolidColorBrush> brush;
    winrt::com_ptr<IDWriteTextFormat> font;
    if (!factory ||
        FAILED(
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), writeFactory.put())) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, drawing.put())) ||
        FAILED(factory->CreateBitmap(size, size, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                     bitmap.put())) ||
        FAILED(drawing->CreateWicBitmapRenderTarget(
            bitmap.get(),
            D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
            target.put())) ||
        FAILED(target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), brush.put())) ||
        FAILED(static_cast<IDWriteFactory*>(writeFactory.get())
                   ->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 38.0f, L"en-us",
                                      font.put())))
        return 0;
    font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0, 0, 0, 0));
    target->DrawText(wide.c_str(), wide.size(), font.get(), D2D1::RectF(0, 0, size, size), brush.get(),
                     D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    if (FAILED(target->EndDraw()))
        return 0;

    winrt::com_ptr<IWICFormatConverter> converter;
    std::array<BYTE, size * size * 4> pixels{};
    if (FAILED(factory->CreateFormatConverter(converter.put())) ||
        FAILED(converter->Initialize(bitmap.get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(converter->CopyPixels(nullptr, size * 4, pixels.size(), pixels.data())))
        return 0;
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

} // namespace

bool isChatEmoji(unsigned codepoint) {
    return (codepoint >= 0x1f300 && codepoint <= 0x1faff) || (codepoint >= 0x2600 && codepoint <= 0x27bf);
}

unsigned emojiTexture(std::string_view text) {
    const auto key = std::string(text);
    const auto found = textures.find(key);
    if (found != textures.end())
        return found->second;
    if (textures.size() >= 2048)
        return 0;
    return textures.emplace(key, renderEmoji(text)).first->second;
}

void clearEmojiTextures() {
    for (const auto& entry : textures)
        if (entry.second)
            glDeleteTextures(1, &entry.second);
    textures.clear();
}

} // namespace pearsonal
