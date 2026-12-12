#include "quic/mesh_room.hpp"
#include "quic/lan.hpp"
#include "quic/ring_messages.hpp"
#include "quic/room_http.hpp"
#include "quic/room_identity.hpp"
#include "ui/chat_window.hpp"

#include <sstream>

namespace pearsonal::quic {
namespace {

bool validCode(std::string_view code) {
    return code.size() == 12 && code.find_first_not_of("0123456789abcdefABCDEF") == std::string_view::npos;
}

bool validToken(std::string_view token) {
    return token.size() == 36 && token.find_first_not_of("0123456789abcdef-") == std::string_view::npos;
}

std::string roomError(const RoomResponse& response) {
    switch (response.status) {
    case 0:
        return "Could not reach the tracker over HTTPS.";
    case 401:
        return "Incorrect room code or password.";
    case 404:
        return "The room service is unavailable.";
    case 409:
        return "Ask everyone to rejoin using the latest version of Pearsonal.";
    case 410:
        return "The room session expired.";
    case 429:
        return "Too many attempts. Wait a minute and try again.";
    default:
        return "The room service returned an error (HTTP " + std::to_string(response.status) + ").";
    }
}

/// @brief Creates or joins a tracker room and starts its peer connection loop.
std::string joinRoom(const QUIC_API_TABLE& api, ChatWindow& window, ChatWindow::RoomRequest& request) {
    struct ClearPassword {
        std::string& password;

        ~ClearPassword() {
            SecureZeroMemory(password.data(), password.size());
        }
    } clearPassword{request.password};

    if (!request.code.empty() && !validCode(request.code)) {
        return "Room codes contain 12 characters (0-9 and A-F).";
    }
    const auto tracker = Tracker::fromSettings(*request.roomSettings);
    if (!tracker)
        return "Enter a valid HTTPS tracker URL in Connections.";
    const auto first = request.username.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return "Enter a username with 1 to 30 characters.";
    request.username = request.username.substr(first, request.username.find_last_not_of(" \t\r") - first + 1);
    if (!validUsername(request.username))
        return "Enter a username with 1 to 30 characters.";
    const bool useSavedPassword =
        request.rememberPassword && request.password.empty() && !request.code.empty();
    if (useSavedPassword && !readRoomPassword(tracker->roomKey(request.code), request.password)) {
        return "Enter the room password.";
    }
    if (request.password.size() > 256 || request.password.find_first_not_of(" \t\r") == std::string::npos ||
        request.password.find_first_of("\r\n\0", 0, 3) != std::string::npos) {
        return "Enter a non-empty password of up to 256 UTF-8 bytes.";
    }

    const auto fingerprint = getOrCreateChatThumbprint();
    if (fingerprint.empty())
        return "Could not load or create the local Pearsonal certificate.";

    if (request.code.empty()) {
        const auto created = tracker->post(L"/rooms", request.password);
        if (created.status != 201)
            return roomError(created);
        if (!validCode(created.body))
            return "The room service did not return a valid room code.";
        request.code = created.body;
    }

    const auto path = L"/rooms/" + std::wstring(request.code.begin(), request.code.end());
    auto body = fingerprint + '\n' + request.password;
    const auto roomKey = tracker->roomKey(request.code);
    const RoomIdentity identity(roomKey);
    const auto joined = tracker->post(path + L"/ring-join", body, identity.key());
    SecureZeroMemory(body.data(), body.size());
    if (joined.status == 401 && useSavedPassword)
        return "The saved password was rejected. Enter the current room password.";
    if (joined.status != 201 && joined.status != 200)
        return roomError(joined);

    std::istringstream membership(joined.body);
    int user = 0;
    std::string token, extra;
    if (!(membership >> user >> token) || user <= 0 || !validToken(token) || (membership >> extra)) {
        return "The room service did not return a valid session.";
    }

    const auto passwordToRemember = request.rememberPassword && !useSavedPassword
                                        ? std::optional<std::string_view>{request.password}
                                        : std::nullopt;
    window.enterRoom(roomKey, request.username, passwordToRemember, !request.rememberPassword);
    SecureZeroMemory(request.password.data(), request.password.size());
    if (joined.status == 200)
        window.setStatus("Restored your previous room identity.");
    if (runMeshRoom(api, *tracker, path, roomKey, token, user, fingerprint, request.username, window)) {
        return "The room session ended. You can try joining again.";
    }
    return {};
}

} // namespace

int runRoomChat(const QUIC_API_TABLE& api, ChatWindow& window) {
    window.enableLobby();
    while (auto request = window.waitForRoom()) {
        if (request->contact) {
            const auto& contact = *request->contact;
            const auto& name = contact.peer.name;
            window.enterDirectRoom("DIRECT-" + contact.peer.invite.fingerprint,
                                   name.empty() ? std::string("Direct chat") : "Direct chat | " + name);
            const auto result = runDirectRoom(api, contact, request->username, window);
            const char* status = "Direct chat ended.";
            switch (result) {
            case DirectRoomResult::UdpUnavailable:
                status = "Request accepted, but no UDP connection. Try fresh invite codes.";
                break;
            case DirectRoomResult::QuicFailed:
                status = "UDP worked, but the QUIC connection failed.";
                break;
            case DirectRoomResult::ReconnectFailed:
                status = "Direct chat ended after reconnecting failed.";
                break;
            default:
                break;
            }
            window.showLobby(status);
            continue;
        }
        auto error = joinRoom(api, window, *request);
        window.showLobby(std::move(error), validCode(request->code) ? request->code : std::string{});
    }
    return 0;
}

} // namespace pearsonal::quic
