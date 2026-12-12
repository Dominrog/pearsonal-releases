#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "quic/chat.hpp"
#include "quic/lan.hpp"

#include <msquic.h>
#include <wincrypt.h>
#include "quic/chat_console.hpp"
#include "ui/chat_window.hpp"
#include "quic/mesh_channel.hpp"
#include "quic/punch_link.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <functional>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>

namespace pearsonal::quic {
namespace {

constexpr QUIC_UINT62 chatError = 1;
constexpr DWORD shutdownWaitMs = 5000;
constexpr unsigned int maxPendingVoice = 4;
using MeshClock = std::chrono::steady_clock;
using namespace std::chrono_literals;

bool checkStatus(ChatConsole& console, QUIC_STATUS status, const char* operation) {
    if (QUIC_SUCCEEDED(status)) {
        return true;
    }
    std::ostringstream text;
    text << operation << " failed (0x" << std::hex << status << ").";
    console.printStatus(text.str());
    return false;
}

bool parseThumbprint(std::string_view text, QUIC_CERTIFICATE_HASH& hash) {
    if (text.size() != 2 * sizeof(hash.ShaHash)) {
        return false;
    }
    for (auto& byte : hash.ShaHash) {
        const char* end = text.data() + 2;
        const auto result = std::from_chars(text.data(), end, byte, 16);
        if (result.ec != std::errc{} || result.ptr != end) {
            return false;
        }
        text.remove_prefix(2);
    }
    return true;
}

// Every input line is framed with a newline and stays alive until SEND_COMPLETE.
struct OutgoingMessage {
    explicit OutgoingMessage(const std::string& line) : bytes(line + '\n') {}

    std::string bytes;
    QUIC_BUFFER buffer{static_cast<uint32_t>(bytes.size()), reinterpret_cast<uint8_t*>(bytes.data())};
};

struct OutgoingVoice {
    explicit OutgoingVoice(std::string bytes) : bytes(std::move(bytes)) {}

    std::string bytes;
    QUIC_BUFFER buffer{static_cast<uint32_t>(bytes.size()), reinterpret_cast<uint8_t*>(bytes.data())};
    bool trackLoss = bytes.compare(0, 2, "v1") == 0;
    bool waitingToSend = true;
};

struct ChatSession {
    ChatSession(const QUIC_API_TABLE& api, ChatConsole& console, int localUser, int peerUser,
                const ReceiveMessage* receive = nullptr, MeshChannel* channel = nullptr,
                const ReceiveMessage* receiveVoice = nullptr, const ReceiveScreen* receiveScreen = nullptr)
        : api(api), localUser(localUser), peerUser(peerUser), console(console), receive(receive),
          channel(channel), receiveVoice(receiveVoice), receiveScreen(receiveScreen) {}

    ~ChatSession() {
        if (listener) {
            api.ListenerClose(listener);
        }
        if (const auto handle = connection.load()) {
            if (WaitForSingleObject(closed, 0) != WAIT_OBJECT_0) {
                api.ConnectionShutdown(handle, QUIC_CONNECTION_SHUTDOWN_FLAG_NONE, chatError);
                WaitForSingleObject(closed, shutdownWaitMs);
            }
            api.ConnectionClose(handle);
        }
        if (const auto handle = stream.load()) {
            api.StreamClose(handle);
        }
        if (configuration) {
            api.ConfigurationClose(configuration);
        }
        if (registration) {
            api.RegistrationClose(registration);
        }
        for (const auto event : {connected, streamReady, sendFinished, closed}) {
            if (event) {
                CloseHandle(event);
            }
        }
    }

    bool waitUntil(HANDLE event, DWORD timeout = INFINITE, HANDLE stopped = nullptr) const {
        const HANDLE events[]{closed, event, stopped};
        return WaitForMultipleObjects(stopped ? 3 : 2, events, FALSE, timeout) == WAIT_OBJECT_0 + 1;
    }

    const QUIC_API_TABLE& api;
    const int localUser;
    const int peerUser;
    ChatConsole& console;
    const ReceiveMessage* const receive;
    MeshChannel* const channel;
    const ReceiveMessage* const receiveVoice;
    const ReceiveScreen* const receiveScreen;
    std::atomic<unsigned int> pendingVoice{0};
    std::atomic<bool> pendingScreen{false};
    std::atomic<MeshClock::time_point> screenCooldownUntil{};
    QUIC_CERTIFICATE_HASH expectedCertificate{};
    HQUIC registration = nullptr;
    HQUIC configuration = nullptr;
    HQUIC listener = nullptr;
    std::atomic<HQUIC> connection{nullptr};
    std::atomic<HQUIC> stream{nullptr};
    const HANDLE connected = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE streamReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE sendFinished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> failed{false};

    // MsQuic serializes callbacks for this stream, including fragmented receives.
    std::array<char, maxRingFrameBytes> receiveBytes{};
    size_t received = 0;
};

struct ScreenReceive {
    ChatSession& session;
    std::string bytes;
    bool rejected = false;
};

/// @brief Assembles an incoming video stream subject to the frame size limit.
QUIC_STATUS QUIC_API onScreenReceive(HQUIC stream, void* context, QUIC_STREAM_EVENT* event) {
    auto& frame = *static_cast<ScreenReceive*>(context);
    auto& session = frame.session;
    switch (event->Type) {
    case QUIC_STREAM_EVENT_RECEIVE:
        if (frame.rejected)
            break;
        if (event->RECEIVE.TotalBufferLength > maxScreenPacketBytes - frame.bytes.size()) {
            frame.rejected = true;
            session.api.StreamShutdown(stream, QUIC_STREAM_SHUTDOWN_FLAG_ABORT_RECEIVE, chatError);
            break;
        }
        for (uint32_t i = 0; i < event->RECEIVE.BufferCount; ++i) {
            const auto& buffer = event->RECEIVE.Buffers[i];
            frame.bytes.append(reinterpret_cast<const char*>(buffer.Buffer), buffer.Length);
        }
        break;
    case QUIC_STREAM_EVENT_PEER_SEND_SHUTDOWN:
        if (!frame.rejected && session.channel->connected && !session.channel->cancelled) {
            (*session.receiveScreen)(session.peerUser, std::move(frame.bytes));
        }
        break;
    case QUIC_STREAM_EVENT_SHUTDOWN_COMPLETE:
        session.api.StreamClose(stream);
        delete &frame;
        break;
    default:
        break;
    }
    return QUIC_STATUS_SUCCESS;
}

struct ScreenSend {
    ChatSession& session;
    std::string bytes;
    QUIC_BUFFER buffer{};
    MeshClock::time_point started = MeshClock::now();
};

/// @brief Sets a bounded pause between video frames based on delivery time.
std::chrono::milliseconds screenCooldown(MeshClock::duration deliveryTime) {
    return std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(deliveryTime / 3), 10ms, 90ms);
}

/// @brief Closes a finished video stream and releases its pending frame.
QUIC_STATUS QUIC_API onScreenSend(HQUIC stream, void* context, QUIC_STREAM_EVENT* event) {
    if (event->Type == QUIC_STREAM_EVENT_SHUTDOWN_COMPLETE) {
        auto& frame = *static_cast<ScreenSend*>(context);
        auto& session = frame.session;
        session.api.StreamClose(stream);
        const auto now = MeshClock::now();
        session.screenCooldownUntil = now + screenCooldown(now - frame.started);
        session.pendingScreen = false;
        SetEvent(session.channel->queued);
        delete &frame;
    }
    return QUIC_STATUS_SUCCESS;
}

/// @brief Sends a video frame on a dedicated unidirectional QUIC stream.
void sendScreen(ChatSession& session, std::string bytes) {
    auto frame = new ScreenSend{session, std::move(bytes)};
    frame->buffer.Length = static_cast<uint32_t>(frame->bytes.size());
    frame->buffer.Buffer = reinterpret_cast<uint8_t*>(frame->bytes.data());
    HQUIC stream = nullptr;
    if (QUIC_FAILED(session.api.StreamOpen(session.connection.load(), QUIC_STREAM_OPEN_FLAG_UNIDIRECTIONAL,
                                           onScreenSend, frame, &stream))) {
        delete frame;
        return;
    }
    session.pendingScreen = true;
    const uint16_t screenPriority = 0x1000;
    session.api.SetParam(stream, QUIC_PARAM_STREAM_PRIORITY, sizeof(screenPriority), &screenPriority);
    if (QUIC_FAILED(session.api.StreamSend(stream, &frame->buffer, 1,
                                           QUIC_SEND_FLAG_START | QUIC_SEND_FLAG_FIN, nullptr))) {
        session.api.StreamClose(stream);
        delete frame;
        session.pendingScreen = false;
    }
}

/// @brief Checks the peer certificate against the expected fingerprint and expiry.
bool matchesCertificate(const ChatSession& session, QUIC_CERTIFICATE* certificate) {
    const auto context = static_cast<PCCERT_CONTEXT>(certificate);
    QUIC_CERTIFICATE_HASH actual{};
    DWORD size = sizeof(actual.ShaHash);
    return context && CertVerifyTimeValidity(nullptr, context->pCertInfo) == 0 &&
           CertGetCertificateContextProperty(context, CERT_SHA1_HASH_PROP_ID, actual.ShaHash, &size) &&
           size == sizeof(actual.ShaHash) &&
           std::equal(std::begin(actual.ShaHash), std::end(actual.ShaHash),
                      std::begin(session.expectedCertificate.ShaHash));
}

/// @brief Reassembles newline-delimited chat frames across stream fragments.
void receiveBytes(ChatSession& session, const QUIC_BUFFER& buffer) {
    for (uint32_t i = 0; i < buffer.Length; ++i) {
        const char byte = static_cast<char>(buffer.Buffer[i]);
        if (byte == '\n') {
            if (session.received != 0) {
                const std::string_view message(session.receiveBytes.data(), session.received);
                if (session.receive)
                    (*session.receive)(session.peerUser, message);
                else
                    session.console.printMessage(session.peerUser, message);
            }
            session.received = 0;
        } else if (session.received == (session.receive ? maxRingFrameBytes : maxChatMessageBytes)) {
            session.console.printStatus("Received message is too long.");
            session.failed = true;
            session.api.ConnectionShutdown(session.connection.load(), QUIC_CONNECTION_SHUTDOWN_FLAG_NONE,
                                           chatError);
            return;
        } else {
            session.receiveBytes[session.received++] = byte;
        }
    }
}

/// @brief Handles reliable chat stream activity and fragmented input.
QUIC_STATUS QUIC_API onStream(HQUIC, void* context, QUIC_STREAM_EVENT* event) {
    auto& session = *static_cast<ChatSession*>(context);
    switch (event->Type) {
    case QUIC_STREAM_EVENT_START_COMPLETE:
        if (checkStatus(session.console, event->START_COMPLETE.Status, "StreamStart")) {
            SetEvent(session.streamReady);
        } else {
            session.failed = true;
            session.api.ConnectionShutdown(session.connection.load(), QUIC_CONNECTION_SHUTDOWN_FLAG_NONE,
                                           chatError);
        }
        break;
    case QUIC_STREAM_EVENT_RECEIVE:
        for (uint32_t i = 0; i < event->RECEIVE.BufferCount && !session.failed; ++i) {
            receiveBytes(session, event->RECEIVE.Buffers[i]);
        }
        break;
    case QUIC_STREAM_EVENT_SEND_COMPLETE:
        delete static_cast<OutgoingMessage*>(event->SEND_COMPLETE.ClientContext);
        break;
    case QUIC_STREAM_EVENT_SEND_SHUTDOWN_COMPLETE:
        SetEvent(session.sendFinished);
        break;
    case QUIC_STREAM_EVENT_PEER_SEND_ABORTED:
    case QUIC_STREAM_EVENT_PEER_RECEIVE_ABORTED:
        session.failed = true;
        session.api.ConnectionShutdown(session.connection.load(), QUIC_CONNECTION_SHUTDOWN_FLAG_NONE,
                                       chatError);
        break;
    default:
        break;
    }
    return QUIC_STATUS_SUCCESS;
}

QUIC_STATUS QUIC_API onRejectedStream(HQUIC stream, void* context, QUIC_STREAM_EVENT* event) {
    if (event->Type == QUIC_STREAM_EVENT_SHUTDOWN_COMPLETE) {
        static_cast<ChatSession*>(context)->api.StreamClose(stream);
    }
    return QUIC_STATUS_SUCCESS;
}

/// @brief Updates connection state and dispatches certificate and datagram events.
QUIC_STATUS QUIC_API onConnection(HQUIC connection, void* context, QUIC_CONNECTION_EVENT* event) {
    auto& session = *static_cast<ChatSession*>(context);
    switch (event->Type) {
    case QUIC_CONNECTION_EVENT_PEER_CERTIFICATE_RECEIVED:
        if (!matchesCertificate(session, event->PEER_CERTIFICATE_RECEIVED.Certificate)) {
            session.console.printStatus(
                "The peer certificate does not match the fingerprint or has expired.");
            return QUIC_STATUS_BAD_CERTIFICATE;
        }
        break;
    case QUIC_CONNECTION_EVENT_CONNECTED:
        if (session.channel && session.channel->maxDatagram == 0) {
            BOOLEAN enabled = FALSE;
            uint32_t size = sizeof(enabled);
            // The listener may not get a state-change event when its negotiated limit matches the initial limit.
            if (QUIC_SUCCEEDED(session.api.GetParam(connection, QUIC_PARAM_CONN_DATAGRAM_SEND_ENABLED, &size,
                                                    &enabled)) &&
                enabled)
                session.channel->maxDatagram = maxVoicePacketBytes;
        }
        SetEvent(session.connected);
        break;
    case QUIC_CONNECTION_EVENT_DATAGRAM_STATE_CHANGED:
        if (session.channel) {
            const auto& state = event->DATAGRAM_STATE_CHANGED;
            const auto limit = state.SendEnabled ? state.MaxSendLength : uint16_t{0};
            const auto previous = session.channel->maxDatagram.exchange(limit);
            if (previous != limit && session.channel->connected)
                SetEvent(session.channel->queued);
        }
        break;
    case QUIC_CONNECTION_EVENT_DATAGRAM_RECEIVED:
        if (session.receiveVoice && session.channel->connected && !session.channel->cancelled) {
            const auto& buffer = *event->DATAGRAM_RECEIVED.Buffer;
            if (buffer.Length <= maxVoicePacketBytes) {
                (*session.receiveVoice)(
                    session.peerUser,
                    std::string_view(reinterpret_cast<const char*>(buffer.Buffer), buffer.Length));
            }
        }
        break;
    case QUIC_CONNECTION_EVENT_DATAGRAM_SEND_STATE_CHANGED: {
        auto& send = event->DATAGRAM_SEND_STATE_CHANGED;
        auto* packet = static_cast<OutgoingVoice*>(send.ClientContext);
        if (!packet)
            break;
        const bool finished = QUIC_DATAGRAM_SEND_STATE_IS_FINAL(send.State);
        if (packet->waitingToSend && (send.State == QUIC_DATAGRAM_SEND_SENT || finished)) {
            packet->waitingToSend = false;
            const auto remaining = --session.pendingVoice;
            if (remaining == 0 || remaining == maxPendingVoice - 1)
                SetEvent(session.channel->queued);
        }
        if (finished) {
            if (packet->trackLoss && send.State != QUIC_DATAGRAM_SEND_CANCELED) {
                session.channel->recordVoiceOutcome(send.State == QUIC_DATAGRAM_SEND_LOST_DISCARDED);
            } else if (send.State == QUIC_DATAGRAM_SEND_CANCELED && session.channel->connected &&
                       !session.channel->cancelled) {
                session.channel->recordVoiceDrop();
            }
            delete packet;
            send.ClientContext = nullptr;
        } else if (send.State == QUIC_DATAGRAM_SEND_SENT) {
            std::string{}.swap(packet->bytes);
        }
        break;
    }
    case QUIC_CONNECTION_EVENT_PEER_STREAM_STARTED: {
        const auto stream = event->PEER_STREAM_STARTED.Stream;
        if (session.receiveScreen &&
            (event->PEER_STREAM_STARTED.Flags & QUIC_STREAM_OPEN_FLAG_UNIDIRECTIONAL)) {
            session.api.SetCallbackHandler(stream, reinterpret_cast<void*>(onScreenReceive),
                                           new ScreenReceive{session});
            break;
        }
        HQUIC expected = nullptr;
        if (event->PEER_STREAM_STARTED.Flags == QUIC_STREAM_OPEN_FLAG_NONE &&
            session.stream.compare_exchange_strong(expected, stream)) {
            session.api.SetCallbackHandler(stream, reinterpret_cast<void*>(onStream), &session);
            SetEvent(session.streamReady);
        } else {
            session.api.SetCallbackHandler(stream, reinterpret_cast<void*>(onRejectedStream), &session);
            session.api.StreamShutdown(
                stream, QUIC_STREAM_SHUTDOWN_FLAG_ABORT | QUIC_STREAM_SHUTDOWN_FLAG_IMMEDIATE, chatError);
            session.failed = true;
            session.api.ConnectionShutdown(connection, QUIC_CONNECTION_SHUTDOWN_FLAG_NONE, chatError);
        }
        break;
    }
    case QUIC_CONNECTION_EVENT_SHUTDOWN_INITIATED_BY_TRANSPORT:
        if (!checkStatus(session.console, event->SHUTDOWN_INITIATED_BY_TRANSPORT.Status, "QUIC-Transport")) {
            session.failed = true;
        }
        break;
    case QUIC_CONNECTION_EVENT_SHUTDOWN_INITIATED_BY_PEER:
        if (event->SHUTDOWN_INITIATED_BY_PEER.ErrorCode != 0) {
            session.failed = true;
        }
        break;
    case QUIC_CONNECTION_EVENT_SHUTDOWN_COMPLETE:
        SetEvent(session.closed);
        break;
    default:
        break;
    }
    return QUIC_STATUS_SUCCESS;
}

/// @brief Accepts a single incoming QUIC connection for the selected role.
QUIC_STATUS QUIC_API onListener(HQUIC, void* context, QUIC_LISTENER_EVENT* event) {
    auto& session = *static_cast<ChatSession*>(context);
    if (event->Type != QUIC_LISTENER_EVENT_NEW_CONNECTION) {
        return QUIC_STATUS_SUCCESS;
    }
    const auto connection = event->NEW_CONNECTION.Connection;
    HQUIC expected = nullptr;
    if (!session.connection.compare_exchange_strong(expected, connection)) {
        return QUIC_STATUS_CONNECTION_REFUSED;
    }

    session.api.SetCallbackHandler(connection, reinterpret_cast<void*>(onConnection), &session);
    const auto status = session.api.ConnectionSetConfiguration(connection, session.configuration);
    if (!checkStatus(session.console, status, "ConnectionSetConfiguration")) {
        session.connection = nullptr;
    }
    return status;
}

/// @brief Queues a newline-terminated chat frame on the reliable stream.
bool sendMessage(ChatSession& session, const std::string& line) {
    auto* message = new OutgoingMessage(line);
    if (checkStatus(
            session.console,
            session.api.StreamSend(session.stream.load(), &message->buffer, 1, QUIC_SEND_FLAG_NONE, message),
            "Send message")) {
        return true;
    }
    delete message;
    return false;
}

/// @brief Submits a short-lived voice frame as a prioritized QUIC datagram.
void sendVoice(ChatSession& session, MeshChannel::VoicePacket packet) {
    if (MeshClock::now() >= packet.expires || session.pendingVoice >= maxPendingVoice ||
        packet.bytes.size() > session.channel->maxDatagram || session.channel->cancelled) {
        session.channel->recordVoiceDrop();
        return;
    }
    auto* datagram = new OutgoingVoice(std::move(packet.bytes));
    ++session.pendingVoice;
    if (QUIC_FAILED(session.api.DatagramSend(session.connection.load(), &datagram->buffer, 1,
                                             QUIC_SEND_FLAG_DGRAM_PRIORITY | QUIC_SEND_FLAG_PRIORITY_WORK,
                                             datagram))) {
        --session.pendingVoice;
        session.channel->recordVoiceDrop();
        delete datagram;
    }
}

/// @brief Runs input and shutdown for a single peer chat.
int chat(ChatSession& session, ChatWindow* window) {
    const HANDLE inputStopped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!inputStopped)
        return 1;
    session.console.printStatus("QUIC connection established. You are User-" +
                                std::to_string(session.localUser) +
                                ". Type a message and press Enter. Use /quit to leave the chat.");
    std::mutex sendMutex;
    const auto submit = [&](const std::string& line) {
        const std::lock_guard lock(sendMutex);
        if (line.empty() || WaitForSingleObject(inputStopped, 0) != WAIT_TIMEOUT ||
            WaitForSingleObject(session.closed, 0) != WAIT_TIMEOUT)
            return false;
        if (line == "/quit") {
            SetEvent(inputStopped);
            return true;
        }
        if (line.size() > maxChatMessageBytes) {
            session.console.printStatus("Messages must be at most 4096 UTF-8 bytes long.");
            return false;
        }
        if (!sendMessage(session, line)) {
            if (WaitForSingleObject(session.closed, 0) == WAIT_TIMEOUT)
                session.failed = true;
            SetEvent(inputStopped);
            return false;
        }
        session.console.printMessage(session.localUser, line);
        return true;
    };
    if (window) {
        window->setSender(submit);
        window->setConnected(true);
    }
    std::thread input([&] {
        for (std::string line; WaitForSingleObject(inputStopped, 0) == WAIT_TIMEOUT &&
                               session.console.readLine(line, inputStopped);) {
            submit(line);
        }
    });
    const HANDLE inputThread = input.native_handle();
    const HANDLE events[]{session.closed, inputThread, inputStopped};
    const auto event = WaitForMultipleObjects(3, events, FALSE, INFINITE);
    SetEvent(inputStopped);
    if (window) {
        window->setConnected(false);
        window->setSender({});
    }
    if (event != WAIT_OBJECT_0 + 1) {
        // A disconnect can race with the input thread entering a blocking console or pipe read.
        do {
            CancelSynchronousIo(inputThread);
        } while (WaitForSingleObject(inputThread, 25) == WAIT_TIMEOUT);
    }
    input.join();
    CloseHandle(inputStopped);
    session.console.stopInput();

    if (WaitForSingleObject(session.closed, 0) != WAIT_OBJECT_0) {
        if (!session.failed) {
            const auto status =
                session.api.StreamShutdown(session.stream.load(), QUIC_STREAM_SHUTDOWN_FLAG_GRACEFUL, 0);
            if (!checkStatus(session.console, status, "StreamShutdown") ||
                (!session.waitUntil(session.sendFinished, shutdownWaitMs) &&
                 WaitForSingleObject(session.closed, 0) != WAIT_OBJECT_0)) {
                session.failed = true;
                session.console.printStatus("Could not confirm delivery of pending messages.");
            }
        }
        session.api.ConnectionShutdown(session.connection.load(), QUIC_CONNECTION_SHUTDOWN_FLAG_NONE,
                                       session.failed ? chatError : 0);
        WaitForSingleObject(session.closed, shutdownWaitMs);
    }

    session.console.printStatus("QUIC connection closed.");
    return session.failed ? 1 : 0;
}

/// @brief Configures TLS and opens a QUIC connection over the selected route.
int openChat(ChatSession& session, ChatRole role, std::string_view thumbprint, const char* host,
             bool advertise, PunchLink* punch, HANDLE stopped = nullptr,
             std::string_view ownThumbprint = {}) {
    const auto& api = session.api;
    LanAdvertisement advertisement;
    if (!parseThumbprint(thumbprint, session.expectedCertificate)) {
        session.console.printStatus("The certificate fingerprint must have 40 hexadecimal characters.");
        return 1;
    }

    if (!session.connected || !session.streamReady || !session.sendFinished || !session.closed) {
        session.console.printStatus("Could not create Windows events.");
        return 1;
    }

    const bool listening = role == ChatRole::Listen;
    // Keep the wire protocol identifier for peers using older builds.
    uint8_t alpnBytes[] = {'p', '2', 'p', 'c', 'h', 'a', 't', '/', '1'};
    if (session.receive)
        alpnBytes[8] = '2';
    const QUIC_BUFFER alpn{sizeof(alpnBytes), alpnBytes};
    const QUIC_REGISTRATION_CONFIG registrationConfig{"Pearsonal", QUIC_EXECUTION_PROFILE_LOW_LATENCY};
    QUIC_SETTINGS settings{};
    settings.IsSet.PeerBidiStreamCount = TRUE;
    settings.PeerBidiStreamCount = listening ? 1 : 0;
    if (session.receiveScreen) {
        settings.IsSet.PeerUnidiStreamCount = TRUE;
        settings.PeerUnidiStreamCount = 2;
        settings.IsSet.StreamRecvWindowUnidiDefault = TRUE;
        settings.StreamRecvWindowUnidiDefault = 2 * 1024 * 1024;
    }
    settings.IsSet.IdleTimeoutMs = TRUE;
    settings.IdleTimeoutMs = session.channel ? 10000 : 30000;
    settings.IsSet.KeepAliveIntervalMs = TRUE;
    settings.KeepAliveIntervalMs = session.channel ? 3000 : 5000;
    if (session.receiveVoice) {
        settings.IsSet.DatagramReceiveEnabled = TRUE;
        settings.DatagramReceiveEnabled = TRUE;
    }
    if (punch) {
        // The loopback path's MTU would overestimate the usable size on the Internet path.
        settings.IsSet.MinimumMtu = TRUE;
        settings.IsSet.MaximumMtu = TRUE;
        settings.MinimumMtu = 1280;
        settings.MaximumMtu = 1280;
    }

    if (!checkStatus(session.console, api.RegistrationOpen(&registrationConfig, &session.registration),
                     "RegistrationOpen") ||
        !checkStatus(session.console,
                     api.ConfigurationOpen(session.registration, &alpn, 1, &settings, sizeof(settings),
                                           nullptr, &session.configuration),
                     "ConfigurationOpen")) {
        return 1;
    }

    QUIC_CREDENTIAL_CONFIG credentials{};
    QUIC_CERTIFICATE_HASH ownCertificate{};
    if (!ownThumbprint.empty()) {
        if (!parseThumbprint(ownThumbprint, ownCertificate))
            return 1;
        credentials.Type = QUIC_CREDENTIAL_TYPE_CERTIFICATE_HASH;
        credentials.CertificateHash = &ownCertificate;
        credentials.Flags =
            QUIC_CREDENTIAL_FLAG_INDICATE_CERTIFICATE_RECEIVED |
            QUIC_CREDENTIAL_FLAG_DEFER_CERTIFICATE_VALIDATION |
            (listening ? QUIC_CREDENTIAL_FLAG_REQUIRE_CLIENT_AUTHENTICATION : QUIC_CREDENTIAL_FLAG_CLIENT);
    } else if (listening) {
        credentials.Type = QUIC_CREDENTIAL_TYPE_CERTIFICATE_HASH;
        credentials.CertificateHash = &session.expectedCertificate;
    } else {
        credentials.Type = QUIC_CREDENTIAL_TYPE_NONE;
        credentials.Flags = QUIC_CREDENTIAL_FLAG_CLIENT | QUIC_CREDENTIAL_FLAG_INDICATE_CERTIFICATE_RECEIVED |
                            QUIC_CREDENTIAL_FLAG_DEFER_CERTIFICATE_VALIDATION;
    }
    if (!checkStatus(session.console, api.ConfigurationLoadCredential(session.configuration, &credentials),
                     "ConfigurationLoadCredential")) {
        return 1;
    }

    if (listening) {
        QUIC_ADDR address{};
        QuicAddrSetFamily(&address, QUIC_ADDRESS_FAMILY_INET);
        QuicAddrSetPort(&address, punch ? 0 : chatPort);
        if (InetPtonA(AF_INET, host, &address.Ipv4.sin_addr) != 1) {
            session.console.printStatus("Specify an IPv4 listen address such as 0.0.0.0 or 127.0.0.1.");
            return 1;
        }
        if (!checkStatus(session.console,
                         api.ListenerOpen(session.registration, onListener, &session, &session.listener),
                         "ListenerOpen") ||
            !checkStatus(session.console, api.ListenerStart(session.listener, &alpn, 1, &address),
                         "ListenerStart")) {
            return 1;
        }
        if (advertise && !advertisement.start(thumbprint)) {
            return advertisementUnavailable;
        }
        if (punch) {
            uint32_t length = sizeof(address);
            if (!checkStatus(
                    session.console,
                    api.GetParam(session.listener, QUIC_PARAM_LISTENER_LOCAL_ADDRESS, &length, &address),
                    "Get listener address")) {
                return 1;
            }
            punch->setListenerPort(QuicAddrGetPort(&address));
        } else {
            std::cout << "Listening on " << host << ':' << chatPort << " (UDP)." << std::endl;
        }
    } else {
        HQUIC connection = nullptr;
        if (!checkStatus(session.console,
                         api.ConnectionOpen(session.registration, onConnection, &session, &connection),
                         "ConnectionOpen")) {
            return 1;
        }
        session.connection = connection;
        if (!checkStatus(session.console,
                         api.ConnectionStart(connection, session.configuration, QUIC_ADDRESS_FAMILY_INET,
                                             host, punch ? punch->bridgePort() : chatPort),
                         "ConnectionStart")) {
            api.ConnectionClose(connection);
            session.connection = nullptr;
            return 1;
        }
    }

    if (!session.waitUntil(session.connected, punch ? 20000 : INFINITE, stopped)) {
        session.console.printStatus("Could not establish a QUIC connection.");
        return 1;
    }
    if (punch) {
        punch->markConnected();
    }
    advertisement.stop();
    if (!listening) {
        HQUIC stream = nullptr;
        if (!checkStatus(session.console,
                         api.StreamOpen(session.connection.load(), QUIC_STREAM_OPEN_FLAG_NONE, onStream,
                                        &session, &stream),
                         "StreamOpen")) {
            return 1;
        }
        session.stream = stream;
        if (!checkStatus(session.console,
                         api.StreamStart(stream, QUIC_STREAM_START_FLAG_IMMEDIATE |
                                                     QUIC_STREAM_START_FLAG_FAIL_BLOCKED),
                         "StreamStart")) {
            return 1;
        }
    }
    if (!session.waitUntil(session.streamReady, 10000, stopped)) {
        session.console.printStatus("Could not open the chat stream.");
        return 1;
    }
    return 0;
}

} // namespace

MeshChannel::~MeshChannel() {
    if (stopped)
        CloseHandle(stopped);
    if (queued)
        CloseHandle(queued);
}

void MeshChannel::cancel() {
    cancelled = true;
    if (stopped)
        SetEvent(stopped);
}

bool MeshChannel::enqueue(const std::string& line) {
    const std::lock_guard lock(mutex);
    if (!connected || cancelled || messages.size() >= 128)
        return false;
    messages.push_back(line);
    SetEvent(queued);
    return true;
}

bool MeshChannel::voiceReady() const {
    return connected && !cancelled && maxDatagram >= maxVoicePacketBytes;
}

void MeshChannel::recordVoiceOutcome(bool lost) {
    const std::lock_guard lock(mutex);
    if (lost)
        ++lostVoice;
    else
        ++deliveredVoice;
}

std::optional<int> MeshChannel::sampleVoiceLoss() {
    const std::lock_guard lock(mutex);
    const auto count = deliveredVoice + lostVoice;
    if (count < 25)
        return estimatedVoiceLoss;
    const auto sample = static_cast<int>(std::min(20u, (100 * lostVoice + count / 2) / count));
    // React quickly to rising loss and reduce redundancy as the connection stabilizes.
    estimatedVoiceLoss =
        !estimatedVoiceLoss || sample >= *estimatedVoiceLoss ? sample : (*estimatedVoiceLoss + sample) / 2;
    deliveredVoice = lostVoice = 0;
    return estimatedVoiceLoss;
}

void MeshChannel::recordVoiceDrop() {
    const std::lock_guard lock(mutex);
    ++droppedVoice;
}

void MeshChannel::updateQuality(LinkQuality sample) {
    const std::lock_guard lock(mutex);
    sample.droppedVoice = droppedVoice;
    sample.voiceStalled = droppedVoice > (quality ? quality->droppedVoice : 0) ||
                          (!voice.empty() && voice.front().expires <= sample.sampledAt + 40ms);
    quality = sample;
}

std::optional<LinkQuality> MeshChannel::connectionQuality() {
    const std::lock_guard lock(mutex);
    return connected && !cancelled ? quality : std::nullopt;
}

void MeshChannel::resetForReconnect() {
    const std::lock_guard lock(mutex);
    maxDatagram = 0;
    messages.clear();
    voice.clear();
    deliveredVoice = lostVoice = 0;
    estimatedVoiceLoss.reset();
    droppedVoice = 0;
    quality.reset();
    screen.clear();
}

void MeshChannel::enqueueVoice(std::string_view packet) {
    if (!connected || cancelled)
        return;
    const std::lock_guard lock(mutex);
    if (packet.size() > maxDatagram) {
        ++droppedVoice;
        return;
    }
    if (voice.size() >= 6) {
        voice.pop_front();
        ++droppedVoice;
    }
    voice.push_back({std::string(packet), MeshClock::now() + 100ms});
    SetEvent(queued);
}

std::deque<MeshChannel::VoicePacket> MeshChannel::takeVoice(std::size_t available) {
    std::deque<VoicePacket> batch;
    const std::lock_guard lock(mutex);
    const auto now = MeshClock::now();
    while (!voice.empty() && voice.front().expires <= now) {
        voice.pop_front();
        ++droppedVoice;
    }
    while (batch.size() < available && !voice.empty()) {
        batch.push_back(std::move(voice.front()));
        voice.pop_front();
    }
    return batch;
}

void MeshChannel::enqueueScreen(std::string_view viewer, std::string bytes) {
    if (!connected || cancelled)
        return;
    const std::lock_guard lock(mutex);
    const auto existing =
        bytes.compare(0, 2, "S2") == 0
            ? screen.end()
            : std::find_if(screen.begin(), screen.end(), [&](const ScreenPacket& packet) {
                  return packet.viewer == viewer && packet.bytes.compare(0, 2, bytes, 0, 2) == 0;
              });
    const auto expires = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    if (existing != screen.end()) {
        existing->bytes = std::move(bytes);
        existing->expires = expires;
    } else {
        if (screen.size() >= 8)
            screen.pop_front();
        screen.push_back({std::string(viewer), std::move(bytes), expires});
    }
    SetEvent(queued);
}

std::string MeshChannel::takeScreen() {
    const std::lock_guard lock(mutex);
    const auto now = std::chrono::steady_clock::now();
    while (!screen.empty() && screen.front().expires <= now)
        screen.pop_front();
    if (screen.empty())
        return {};
    auto bytes = std::move(screen.front().bytes);
    screen.pop_front();
    return bytes;
}

std::deque<std::string> MeshChannel::takeMessages() {
    std::deque<std::string> batch;
    const std::lock_guard lock(mutex);
    batch.swap(messages);
    return batch;
}

int runMeshPeer(const QUIC_API_TABLE& api, ChatRole role, std::string_view thumbprint, PunchLink& punch,
                ChatConsole& console, int peer, MeshChannel& channel, const ReceiveMessage& receive,
                const ReceiveMessage& receiveVoice, const ReceiveScreen& receiveScreen,
                const std::function<void(bool connectionChanged)>& stateChanged,
                std::string_view ownThumbprint) {
    ChatSession session(api, console, 0, peer, &receive, &channel, &receiveVoice, &receiveScreen);
    if (const auto status =
            openChat(session, role, thumbprint, "127.0.0.1", false, &punch, channel.stopped, ownThumbprint)) {
        return status;
    }
    channel.connected = true;
    bool voiceReady = channel.voiceReady();
    stateChanged(true);
    console.printStatus("Direct connection established.");
    const HANDLE events[]{session.closed, channel.stopped, channel.queued};
    const auto flush = [&] {
        for (const auto& line : channel.takeMessages()) {
            if (!sendMessage(session, line)) {
                session.failed = true;
                break;
            }
        }
    };
    auto nextQualitySample = MeshClock::time_point{};
    std::optional<QUIC_STATISTICS_V2> previousStats;
    const auto sampleQuality = [&](MeshClock::time_point now) {
        QUIC_STATISTICS_V2 stats{};
        uint32_t size = sizeof(stats);
        if (QUIC_FAILED(
                api.GetParam(session.connection.load(), QUIC_PARAM_CONN_STATISTICS_V2, &size, &stats)) ||
            size < QUIC_STATISTICS_V2_SIZE_1)
            return;
        const auto milliseconds = [](uint32_t us) { return us / 1000 + (us % 1000 >= 500); };
        LinkQuality sample{now, milliseconds(stats.Rtt), milliseconds(stats.MinRtt)};
        if (previousStats && stats.SendRetransmittablePackets >= previousStats->SendRetransmittablePackets &&
            stats.SendSuspectedLostPackets >= previousStats->SendSuspectedLostPackets &&
            stats.SendSpuriousLostPackets >= previousStats->SendSpuriousLostPackets) {
            const auto sent = stats.SendRetransmittablePackets - previousStats->SendRetransmittablePackets;
            if (sent >= 12) {
                const auto suspected =
                    stats.SendSuspectedLostPackets - previousStats->SendSuspectedLostPackets;
                const auto spurious = stats.SendSpuriousLostPackets - previousStats->SendSpuriousLostPackets;
                const auto lost = suspected - std::min(suspected, spurious);
                sample.lossPercent = static_cast<unsigned int>(100.0 * std::min(lost, sent) / sent + 0.5);
            }
        }
        channel.updateQuality(sample);
        previousStats = stats;
    };
    DWORD wait = 0;
    MeshClock::time_point lastVoice{};
    while (!session.failed) {
        const auto event = WaitForMultipleObjects(3, events, FALSE, wait);
        if (event != WAIT_OBJECT_0 + 2 && event != WAIT_TIMEOUT)
            break;
        const auto canSendVoice = channel.voiceReady();
        if (voiceReady != canSendVoice) {
            voiceReady = canSendVoice;
            stateChanged(false);
        }
        const auto now = MeshClock::now();
        if (now >= nextQualitySample) {
            sampleQuality(now);
            nextQualitySample = now + 2s;
        }
        wait =
            static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(nextQualitySample - now).count());
        auto voice = channel.takeVoice(maxPendingVoice - session.pendingVoice.load());
        if (!voice.empty())
            lastVoice = MeshClock::now();
        for (auto& packet : voice)
            sendVoice(session, std::move(packet));
        flush();
        if (!session.failed && !session.pendingScreen && session.pendingVoice == 0) {
            const auto now = MeshClock::now();
            const auto cooldown = session.screenCooldownUntil.load();
            // Let the connection drain between video frames when it is also carrying audio.
            if (now - lastVoice < 300ms && now < cooldown) {
                wait = std::min(
                    wait,
                    static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(cooldown - now).count()));
                continue;
            }
            auto frame = channel.takeScreen();
            if (!frame.empty())
                sendScreen(session, std::move(frame));
        }
    }
    channel.connected = false;
    stateChanged(true);
    if (WaitForSingleObject(session.closed, 0) != WAIT_OBJECT_0) {
        if (!session.failed) {
            flush();
            if (!session.failed && QUIC_SUCCEEDED(session.api.StreamShutdown(
                                       session.stream.load(), QUIC_STREAM_SHUTDOWN_FLAG_GRACEFUL, 0))) {
                session.waitUntil(session.sendFinished, 2000);
            }
        }
        session.api.ConnectionShutdown(session.connection.load(), QUIC_CONNECTION_SHUTDOWN_FLAG_NONE,
                                       session.failed ? chatError : 0);
    }
    console.printStatus("A direct connection closed.");
    return session.failed ? 1 : 0;
}

int runChat(const QUIC_API_TABLE& api, ChatRole role, std::string_view thumbprint, const char* host,
            bool advertise, PunchLink* punch, ChatWindow* window) {
    const int localUser = role == ChatRole::Listen ? 1 : 2;
    if (window)
        window->setContext("Direct chat");
    ChatConsole console(localUser, false, window);
    ChatSession session(api, console, localUser, 3 - localUser);
    const auto status = openChat(session, role, thumbprint, host, advertise, punch);
    return status ? status : chat(session, window);
}

} // namespace pearsonal::quic
