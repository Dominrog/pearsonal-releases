#pragma once

#include <memory>
#include <string>
#include <string_view>

struct QUIC_API_TABLE;

namespace pearsonal {
class ChatWindow;
}

namespace pearsonal::quic {

class LanAdvertisement {
public:
    LanAdvertisement();
    ~LanAdvertisement();
    /// @brief Starts answering local peer discovery probes.
    bool start(std::string_view thumbprint);
    /// @brief Stops discovery replies and joins the advertising thread.
    void stop();

private:
    struct State;
    std::unique_ptr<State> state;
};

/// @brief Finds an available LAN peer or waits for one to connect.
int runLanChat(const QUIC_API_TABLE& api, bool openFirewall, ChatWindow* window = nullptr);
/// @brief Connects to a LAN peer with the specified certificate fingerprint.
int connectLanPeer(const QUIC_API_TABLE& api, std::string_view thumbprint, ChatWindow* window = nullptr);
/// @brief Checks the format of a SHA-1 certificate fingerprint.
bool isCertificateThumbprint(std::string_view thumbprint);
/// @brief Loads or creates the certificate used for local peer identity.
std::string getOrCreateChatThumbprint();
/// @brief Ensures the local LAN firewall rule is configured.
bool configureLanFirewall();
/// @brief Installs the inbound LAN rule from the elevated process.
int installLanFirewallRule();

} // namespace pearsonal::quic
