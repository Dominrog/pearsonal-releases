#pragma once

#include <windows.h>

#include <array>

namespace pearsonal {

struct MouseBinding {
    int key;
    const char* name;
};

// GLFW and ImGui report the three main mouse buttons followed by the two side buttons.
inline constexpr std::array<MouseBinding, 5> pushToTalkMouseButtons{{
    {VK_LBUTTON, "Left mouse button"},
    {VK_RBUTTON, "Right mouse button"},
    {VK_MBUTTON, "Middle mouse button"},
    {VK_XBUTTON1, "Mouse 4 (X1)"},
    {VK_XBUTTON2, "Mouse 5 (X2)"},
}};

/// @brief Looks up the configured Windows mouse button binding.
inline const MouseBinding* pushToTalkMouseBinding(int key) {
    for (const auto& button : pushToTalkMouseButtons) {
        if (button.key == key)
            return &button;
    }
    return nullptr;
}

} // namespace pearsonal
