#include "quic/chat_console.hpp"
#include "ui/chat_window.hpp"

#include <algorithm>
#include <iostream>

namespace pearsonal::quic {
namespace {

std::wstring toWide(std::string_view text) {
    std::wstring wide(text.size(), L'\0');
    const auto length =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                            wide.data(), static_cast<int>(wide.size()));
    wide.resize(length);
    return wide;
}

bool isConsole(HANDLE handle) {
    DWORD mode = 0;
    return GetConsoleMode(handle, &mode) != 0;
}

void writeWide(HANDLE output, std::wstring_view text) {
    if (!text.empty()) {
        WriteConsoleW(output, text.data(), static_cast<DWORD>(text.size()), nullptr, nullptr);
    }
}

std::string toUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const auto length = static_cast<int>(wide.size());
    const int size =
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), length, nullptr, 0, nullptr, nullptr);
    if (size == 0) {
        return {};
    }
    std::string text(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), length, text.data(), size, nullptr,
                        nullptr);
    return text;
}

size_t previousCharacter(std::wstring_view text, size_t position) {
    --position;
    if (position > 0 && IS_LOW_SURROGATE(text[position]) && IS_HIGH_SURROGATE(text[position - 1])) {
        --position;
    }
    return position;
}

size_t nextCharacter(std::wstring_view text, size_t position) {
    const bool paired = IS_HIGH_SURROGATE(text[position]) && position + 1 < text.size() &&
                        IS_LOW_SURROGATE(text[position + 1]);
    return position + (paired ? 2 : 1);
}

} // namespace

ChatConsole::ChatConsole(int localUser, bool waitForPeer, ChatWindow* window)
    : ChatConsole("User-" + std::to_string(localUser), waitForPeer, window) {}

ChatConsole::ChatConsole(std::string_view username, bool waitForPeer, ChatWindow* window)
    : widePrefix(L"<" + toWide(username) + L"> :  "), window(window),
      consoleInput(isConsole(input) && (waitForPeer || isConsole(output))), consoleOutput(isConsole(output)),
      escapeQuits(waitForPeer), inputEnabled(!waitForPeer) {}

ChatConsole::~ChatConsole() {
    stopInput();
}

void ChatConsole::stopInput() {
    const std::lock_guard lock(outputMutex);
    finishInput();
}

void ChatConsole::finishInput() {
    if (promptVisible) {
        clearInputRows(2);
        promptVisible = false;
    }
    draft.clear();
    cursor = 0;
}

void ChatConsole::clearInputRows(short rows) const {
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    if (GetConsoleScreenBufferInfo(output, &screen)) {
        const auto firstRow = screen.dwCursorPosition.Y - rows + 1;
        const COORD start{0, static_cast<short>(firstRow > 0 ? firstRow : 0)};
        const auto cells = static_cast<DWORD>(screen.dwSize.X * (screen.dwCursorPosition.Y - start.Y + 1));
        DWORD written = 0;
        FillConsoleOutputCharacterW(output, L' ', cells, start, &written);
        SetConsoleCursorPosition(output, start);
    }
}

void ChatConsole::drawInputArea() const {
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    if (GetConsoleScreenBufferInfo(output, &screen) && screen.dwSize.X > 0) {
        // Leave the last column free so the separator doesn't wrap a second time.
        const std::wstring separator(static_cast<size_t>(screen.dwSize.X - 1), L'-');
        writeWide(output, separator);
        writeWide(output, L"\r\n");
    }
    drawPrompt();
}

void ChatConsole::drawPrompt() const {
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    if (!GetConsoleScreenBufferInfo(output, &screen)) {
        return;
    }
    const auto columns = static_cast<size_t>(screen.dwSize.X);
    // Keep the draft on one row. Allow two columns per character for scripts that can use them.
    const bool wideCharacters =
        std::any_of(draft.begin(), draft.end(), [](wchar_t c) { return c >= L'\x0300'; });
    const auto remaining = columns > widePrefix.size() + 1 ? columns - widePrefix.size() - 1 : 0;
    const auto capacity = wideCharacters ? remaining / 2 : remaining;
    size_t first = cursor > capacity ? cursor - capacity : 0;
    if (first < cursor && IS_LOW_SURROGATE(draft[first])) {
        ++first;
    }
    const std::wstring_view visible(draft.data() + first, draft.size() - first);
    size_t length = visible.size() < capacity ? visible.size() : capacity;
    if (length < visible.size() && IS_LOW_SURROGATE(visible[length]) && length != 0) {
        --length;
    }

    const size_t caret = cursor - first;
    writeWide(output, std::wstring_view(widePrefix).substr(0, columns > 0 ? columns - 1 : 0));
    writeWide(output, visible.substr(0, caret));
    if (length > caret && GetConsoleScreenBufferInfo(output, &screen)) {
        writeWide(output, visible.substr(caret, length - caret));
        SetConsoleCursorPosition(output, screen.dwCursorPosition);
    }
}

void ChatConsole::edit(const KEY_EVENT_RECORD& key) {
    for (WORD repeat = 0; repeat < key.wRepeatCount; ++repeat) {
        switch (key.wVirtualKeyCode) {
        case VK_BACK:
            if (cursor > 0) {
                const auto previous = previousCharacter(draft, cursor);
                draft.erase(previous, cursor - previous);
                cursor = previous;
            }
            break;
        case VK_DELETE:
            if (cursor < draft.size()) {
                draft.erase(cursor, nextCharacter(draft, cursor) - cursor);
            }
            break;
        case VK_LEFT:
            if (cursor > 0) {
                cursor = previousCharacter(draft, cursor);
            }
            break;
        case VK_RIGHT:
            if (cursor < draft.size()) {
                cursor = nextCharacter(draft, cursor);
            }
            break;
        case VK_HOME:
            cursor = 0;
            break;
        case VK_END:
            cursor = draft.size();
            break;
        default:
            if (key.uChar.UnicodeChar >= L' ' && key.uChar.UnicodeChar != L'\x7f') {
                draft.insert(cursor++, 1, key.uChar.UnicodeChar);
            }
            break;
        }
    }
}

bool ChatConsole::readLine(std::string& line, HANDLE closed) {
    if (!consoleInput) {
        while (std::getline(std::cin, line)) {
            const std::lock_guard lock(outputMutex);
            if (inputEnabled || line == "/quit")
                return true;
        }
        return false;
    }
    {
        const std::lock_guard lock(outputMutex);
        if (inputEnabled && consoleOutput) {
            promptVisible = true;
            drawInputArea();
        }
    }

    const HANDLE events[]{closed, input};
    while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        INPUT_RECORD event{};
        DWORD count = 0;
        const std::lock_guard lock(outputMutex);
        if (!GetNumberOfConsoleInputEvents(input, &count))
            break;
        if (!count)
            continue; // A state change may have flushed queued keys.
        if (!ReadConsoleInputW(input, &event, 1, &count) || count == 0) {
            break;
        }

        if (event.EventType == KEY_EVENT && event.Event.KeyEvent.bKeyDown) {
            const auto& key = event.Event.KeyEvent;
            if (escapeQuits && !inputEnabled && key.wVirtualKeyCode == VK_ESCAPE) {
                finishInput();
                return false;
            }
            if (!inputEnabled)
                continue;
            const auto character = key.uChar.UnicodeChar;
            if (key.wVirtualKeyCode == VK_RETURN || character == L'\r' || character == L'\n' ||
                character == L'\x1a') {
                line = toUtf8(draft);
                finishInput();
                return character != L'\x1a';
            }
            edit(key);
            if (promptVisible) {
                clearInputRows(1);
                drawPrompt();
            }
        } else if (event.EventType == WINDOW_BUFFER_SIZE_EVENT && promptVisible) {
            clearInputRows(2);
            drawInputArea();
        }
    }
    stopInput();
    return false;
}

void ChatConsole::printMessage(int user, std::string_view message, std::string_view channel,
                               std::string_view origin) {
    printMessage("User-" + std::to_string(user), message, channel, origin);
}

void ChatConsole::printMessage(std::string_view username, std::string_view message, std::string_view channel,
                               std::string_view origin) {
    const std::lock_guard lock(outputMutex);
    const auto wide = toWide(message);
    if (window) {
        window->addMessage(username, wide.empty() ? "[invalid UTF-8]" : message,
                           channel.empty() ? generalChannel : channel, false, false, origin);
        if (window->hasRoomForm())
            return;
    }
    if (promptVisible) {
        clearInputRows(2);
    }
    const auto prefix = "<" + std::string(username) + "> :  ";
    std::cout.flush();
    if (consoleOutput)
        writeWide(output, toWide(prefix));
    else
        std::cout << prefix << std::flush;
    if (wide.empty()) {
        std::cout << "[invalid UTF-8]";
    } else if (consoleOutput)
        writeWide(output, wide);
    else
        std::cout << message;
    std::cout << "\n\n" << std::flush;
    if (promptVisible) {
        drawInputArea();
    }
}

void ChatConsole::printStatus(std::string_view status) {
    const std::lock_guard lock(outputMutex);
    if (window) {
        window->setStatus(status);
        if (window->hasRoomForm())
            return;
    }
    if (promptVisible) {
        clearInputRows(2);
    }
    if (consoleOutput) {
        std::cout.flush();
        writeWide(output, toWide(status));
        writeWide(output, L"\r\n");
    } else {
        std::cout << status << std::endl;
    }
    if (promptVisible) {
        drawInputArea();
    }
}

} // namespace pearsonal::quic
