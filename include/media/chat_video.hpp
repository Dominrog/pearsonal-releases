#pragma once

#include <windows.h>
#include <mfplay.h>
#include <winrt/base.h>

#include <string>

namespace pearsonal {

class ChatVideo {
public:
    ~ChatVideo();

    /// @brief Sets the native window that owns the video preview.
    void setParent(HWND parentWindow) {
        parent = parentWindow;
    }

    /// @brief Opens an embedded preview for a local video file.
    bool start(const std::wstring& path);

    /// @brief Reports whether a video preview is open.
    bool active() const {
        return window != nullptr;
    }

    /// @brief Closes playback and releases the preview window.
    void stop();
    /// @brief Sets the preview bounds within the app window.
    void place(RECT area, RECT clip);
    /// @brief Updates the preview visibility and playback surface.
    void present(bool visible);

private:
    /// @brief Dispatches native window messages for the embedded preview.
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

    HWND parent = nullptr;
    HWND window = nullptr;
    winrt::com_ptr<IMFPMediaPlayer> player;
    RECT bounds{};
    RECT region{};
    bool placed = false;
};

} // namespace pearsonal
