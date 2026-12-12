#include "media/chat_video.hpp"
#include "media/media_foundation.hpp"

namespace pearsonal {

ChatVideo::~ChatVideo() {
    stop();
}

bool ChatVideo::start(const std::wstring& path) {
    stop();
    const auto* media = mediaFoundation();
    if (!parent || path.empty() || !media)
        return false;
    constexpr wchar_t className[] = L"PearsonalChatVideo";
    WNDCLASSW type{};
    type.lpfnWndProc = windowProc;
    type.hInstance = GetModuleHandleW(nullptr);
    type.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    type.lpszClassName = className;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;
    window = CreateWindowExW(0, className, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1, parent, nullptr,
                             type.hInstance, this);
    if (!window)
        return false;
    auto playbackPath = path;
    if (playbackPath.size() < MAX_PATH) {
        if (playbackPath.compare(0, 8, L"\\\\?\\UNC\\") == 0)
            playbackPath.replace(0, 8, L"\\\\");
        else if (playbackPath.size() > 5 && playbackPath.compare(0, 4, L"\\\\?\\") == 0 &&
                 playbackPath[5] == L':') {
            playbackPath.erase(0, 4);
        }
    }
    if (FAILED(media->createPlayer(playbackPath.c_str(), TRUE, MFP_OPTION_NONE, nullptr, window,
                                   player.put()))) {
        stop();
        return false;
    }
    return true;
}

void ChatVideo::stop() {
    if (player) {
        player->Shutdown();
        player = nullptr;
    }
    if (window) {
        DestroyWindow(window);
        window = nullptr;
    }
    placed = false;
    bounds = {};
    region = {};
}

void ChatVideo::place(RECT area, RECT clip) {
    RECT visible{};
    placed = window && IntersectRect(&visible, &area, &clip);
    if (!placed)
        return;
    OffsetRect(&visible, -area.left, -area.top);
    if (!EqualRect(&visible, &region)) {
        const auto shape = CreateRectRgnIndirect(&visible);
        if (shape && SetWindowRgn(window, shape, TRUE))
            region = visible;
        else if (shape)
            DeleteObject(shape);
    }
    if (!EqualRect(&area, &bounds)) {
        SetWindowPos(window, HWND_TOP, area.left, area.top, area.right - area.left, area.bottom - area.top,
                     SWP_NOACTIVATE);
        bounds = area;
    }
}

void ChatVideo::present(bool visible) {
    if (!window)
        return;
    if (!visible || !placed) {
        stop();
        return;
    }
    if (!IsWindowVisible(window))
        ShowWindow(window, SW_SHOWNOACTIVATE);
    placed = false;
}

LRESULT CALLBACK ChatVideo::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto* video = reinterpret_cast<ChatVideo*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (message == WM_SIZE && video && video->player)
        video->player->UpdateVideo();
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        if (!video || !video->player || FAILED(video->player->UpdateVideo())) {
            FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace pearsonal
