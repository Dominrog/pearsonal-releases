#pragma once

#include <functional>

namespace pearsonal {

class ChatWindow;

/// @brief Runs the GLFW event loop with the chat or update task on a worker thread.
int runWithWindow(ChatWindow& chat, const std::function<int()>& runConsole);

} // namespace pearsonal
