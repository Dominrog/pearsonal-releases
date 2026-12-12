#include "quic/chat.hpp"
#include "quic/lan.hpp"
#include "app/update.hpp"
#include "ui/chat_window.hpp"
#include "ui/window.hpp"

#include <iostream>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <msquic.h>
#include <io.h>

namespace {

constexpr std::string_view usage =
    "Usage: Pearsonal [--help | --version | --licenses]\n"
    "        Pearsonal punch [local-UDP-port]\n"
    "        Pearsonal connect [--no-firewall]\n"
    "        Pearsonal connect <certificate-thumbprint> [IPv4 address]\n"
    "        Pearsonal listen <certificate-thumbprint> [IPv4 address [--open-firewall]]\n"
    "        Pearsonal fingerprint\n"
    "        Pearsonal punch listen <Peer-IPv4> <Peer-UDP-Port> [local-UDP-port]\n"
    "        Pearsonal punch connect <certificate-thumbprint> <Peer-IPv4> <Peer-UDP-Port> [local-UDP-port]\n";

/// @brief Connects CLI commands to the caller's console while preserving redirected streams.
void attachCommandConsole() {
    const auto hasStream = [](FILE* stream) {
        const auto fd = _fileno(stream);
        return fd >= 0 && _get_osfhandle(fd) != -1;
    };
    const bool input = hasStream(stdin);
    const bool output = hasStream(stdout);
    const bool error = hasStream(stderr);
    if ((!input || !output || !error) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* reopened = nullptr;
        if (!input)
            freopen_s(&reopened, "CONIN$", "r", stdin);
        if (!output)
            freopen_s(&reopened, "CONOUT$", "w", stdout);
        if (!error)
            freopen_s(&reopened, "CONOUT$", "w", stderr);
    }
}

/// @brief Writes the embedded license and third-party notices to stdout.
int printLicenses() {
    const auto module = GetModuleHandleW(nullptr);
    for (const auto* name :
         {L"PEARSONAL_LICENSE", L"MSQUIC_LICENSE", L"MSQUIC_NOTICES", L"XDP_LICENSE", L"OPUS_LICENSE",
          L"RNNOISE_LICENSE", L"GLFW_LICENSE", L"IMGUI_LICENSE", L"IMGUI_NOTICES"}) {
        const auto resource = FindResourceW(module, name, MAKEINTRESOURCEW(10));
        if (!resource)
            return 1;
        const auto bytes = static_cast<const char*>(LockResource(LoadResource(module, resource)));
        if (!bytes)
            return 1;
        std::cout.write(bytes, SizeofResource(module, resource)) << "\n\n";
    }
    return std::cout ? 0 : 1;
}

} // namespace

/// @brief Dispatches CLI commands or starts the desktop lobby and networking worker.
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    using namespace pearsonal::quic;
    int argc = __argc;
    char** argv = __argv;

    if (argc > 1 && std::string_view(argv[1]) == "--pearsonal-apply-update") {
        return pearsonal::applyUpdate();
    }
    const bool restarted = argc > 1 && std::string_view(argv[1]) == "--pearsonal-finish-update";
    if (restarted)
        pearsonal::finishUpdate(argc, argv);

    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (argc > 1 && mode != "--install-lan-firewall")
        attachCommandConsole();
    if (argc == 2 && mode == "--help") {
        std::cout << usage;
        return 0;
    }
    if (argc == 2 && mode == "--version") {
        std::cout << "Pearsonal v" PEARSONAL_VERSION "\n";
        return 0;
    }
    if (argc == 2 && mode == "--licenses")
        return printLicenses();
    if (argc == 2 && mode == "--install-lan-firewall") {
        return installLanFirewallRule();
    }
    if (argc == 2 && mode == "fingerprint") {
        const auto thumbprint = getOrCreateChatThumbprint();
        if (thumbprint.empty()) {
            return 1;
        }
        std::cout << thumbprint << '\n';
        return 0;
    }
    const bool noFirewall = argc == 3 && std::string_view(argv[2]) == "--no-firewall";
    const bool automatic = mode == "connect" && (argc == 2 || noFirewall);
    const bool connectWithThumbprint = mode == "connect" && !automatic && (argc == 3 || argc == 4);
    const bool openFirewall = mode == "listen" && argc == 5 && std::string_view(argv[4]) == "--open-firewall";
    const bool manualListen = mode == "listen" && (argc == 3 || argc == 4 || openFirewall);
    const bool punchListen =
        mode == "punch" && (argc == 5 || argc == 6) && std::string_view(argv[2]) == "listen";
    const bool punchConnect =
        mode == "punch" && (argc == 6 || argc == 7) && std::string_view(argv[2]) == "connect";
    const bool roomChat = argc == 1;
    const bool interactivePunch = mode == "punch" && (argc == 2 || argc == 3);
    if (!roomChat && !interactivePunch && !automatic && !connectWithThumbprint && !manualListen &&
        !punchListen && !punchConnect) {
        std::cerr << usage;
        return 1;
    }

    pearsonal::ChatWindow window(roomChat);
    return pearsonal::runWithWindow(window, [&] {
        if (!restarted && pearsonal::startUpdate(window))
            return 0;
        if (window.isClosing())
            return 0;
        const QUIC_API_TABLE* quic = nullptr;
        const QUIC_STATUS status = MsQuicOpen2(&quic);
        if (QUIC_FAILED(status)) {
            if (roomChat) {
                window.setLobbyStatus("Could not initialize MsQuic.");
                window.waitForRoom();
            } else {
                std::cerr << "Could not initialize MsQuic (0x" << std::hex << status << ").\n";
            }
            return 1;
        }

        if (!roomChat)
            std::cout << "Pearsonal started. MsQuic is ready.\n" << std::flush;
        int result = 0;
        if (roomChat) {
            result = runRoomChat(*quic, window);
        } else if (interactivePunch) {
            result = runInteractivePunch(*quic, argc == 3 ? argv[2] : "", &window);
        } else if (punchListen) {
            result = runPunchChat(*quic, ChatRole::Listen, {}, argv[3], argv[4], argc == 6 ? argv[5] : "",
                                  &window);
        } else if (punchConnect) {
            result = runPunchChat(*quic, ChatRole::Connect, argv[3], argv[4], argv[5],
                                  argc == 7 ? argv[6] : "", &window);
        } else if (automatic) {
            result = runLanChat(*quic, !noFirewall, &window);
        } else if (connectWithThumbprint && argc == 3) {
            result = connectLanPeer(*quic, argv[2], &window);
        } else if (openFirewall && !configureLanFirewall()) {
            result = 1;
        } else {
            const auto role = manualListen ? ChatRole::Listen : ChatRole::Connect;
            const char* address = argc >= 4 ? argv[3] : (manualListen ? "127.0.0.1" : "localhost");
            result = runChat(*quic, role, argv[2], address, false, nullptr, &window);
        }
        MsQuicClose(quic);
        return result;
    });
}
