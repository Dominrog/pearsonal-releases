#pragma once

#include <windows.h>

#include <mutex>
#include <string>
#include <string_view>

namespace pearsonal {
class ChatWindow;
}

namespace pearsonal::quic {

class ChatConsole {
public:
    explicit ChatConsole(int localUser, bool waitForPeer = false, ChatWindow* window = nullptr);
    explicit ChatConsole(std::string_view username, bool waitForPeer = false, ChatWindow* window = nullptr);
    ~ChatConsole();

    /// @brief Reads a chat line until input closes or the connection ends.
    bool readLine(std::string& line, HANDLE closed);
    /// @brief Clears the prompt and finishes the current input session.
    void stopInput();
    /// @brief Displays a message in the chat window or console.
    void printMessage(int user, std::string_view message, std::string_view channel = {},
                      std::string_view origin = {});
    /// @brief Displays a message in the chat window or console.
    void printMessage(std::string_view username, std::string_view message, std::string_view channel = {},
                      std::string_view origin = {});
    /// @brief Updates the chat window or console with connection status.
    void printStatus(std::string_view status);

private:
    /// @brief Erases the prompt and separator from the console.
    void clearInputRows(short rows) const;
    /// @brief Redraws the separator, prompt, and editable text.
    void drawInputArea() const;
    /// @brief Draws the portion of the draft that fits in the console.
    void drawPrompt() const;
    /// @brief Processes a key event for the current console draft.
    void edit(const KEY_EVENT_RECORD& key);
    /// @brief Clears the prompt and resets draft editing state.
    void finishInput();

    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    const std::wstring widePrefix;
    ChatWindow* const window;
    std::mutex outputMutex;
    const bool consoleInput;
    const bool consoleOutput;
    const bool escapeQuits;
    const bool inputEnabled;
    bool promptVisible = false;
    std::wstring draft;
    size_t cursor = 0;
};

} // namespace pearsonal::quic
