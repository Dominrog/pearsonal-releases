#pragma once

namespace pearsonal {

class ChatWindow;
/// @brief Checks the release repository and launches the updater when a newer build is available.
bool startUpdate(ChatWindow& window);
/// @brief Replaces the installed executable with the staged update.
int applyUpdate();
/// @brief Cleans up the staging files after the updated client starts.
void finishUpdate(int& argc, char**& argv);

} // namespace pearsonal
