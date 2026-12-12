#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "media/screen_share.hpp"
#include "voice/audio_gain.hpp"
#include "media/screen_capture.hpp"
#include "media/screen_audio.hpp"
#include "chat/file_store.hpp"
#include "media/media_foundation.hpp"
#include "media/screen_h264.hpp"
#include "ui/chat_window.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

namespace pearsonal::quic {
namespace {

using ScreenClock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto offerInterval = 2s;
constexpr auto watchInterval = 1s;
constexpr auto screenLease = 8s;
constexpr auto routeRetention = 30s;
constexpr int maxPreviewHeight = 1080;
constexpr int maxPreviewWidth = 1920;
constexpr int maxPreviewFps = 30;
constexpr auto h264RecoveryLimit = 2s;
constexpr auto videoBurstAllowance = 250ms;
constexpr std::size_t h264HeaderBytes = screenPacketHeaderBytes + 12;

std::pair<int, int> h264Size(int width, int height, int requestedHeight, bool large) {
    const int maxWidth = large ? maxH264Width : 1920;
    const int maxHeight = large ? maxH264Height : 1080;
    const int outputHeight = std::min({requestedHeight, maxHeight, maxWidth * height / width}) & ~1;
    return {(width * outputHeight / height) & ~1, outputHeight};
}

class CaptureWorker {
    struct FrameSignal {
        std::mutex mutex;
        std::condition_variable wake;
        bool ready = false;
    };

public:
    struct Frame {
        ScreenFrame image;
        winrt::com_ptr<ID3D11Texture2D> surface;
        std::shared_ptr<const ScreenFrame> preview;
        std::pair<int, int> sourceSize;
    };

    ~CaptureWorker() { stop(); }

    void start(ScreenMonitor source, int height) {
        stop();
        worker = std::thread([this, source = std::move(source), height] { run(source, height); });
    }

    void stop() {
        {
            std::lock_guard lock(signal->mutex);
            stopping = true;
            fps = 0;
            encoderSize = {};
            previewHeight = 0;
        }
        signal->wake.notify_one();
        if (worker.joinable())
            worker.join();
        stopping = false;
        failed = false;
        latest.reset();
        signal = std::make_shared<FrameSignal>();
    }

    void setDemand(int value, std::pair<int, int> size = {}, int preview = 0) {
        {
            std::lock_guard lock(signal->mutex);
            if (fps == value && encoderSize == size && previewHeight == preview)
                return;
            if (encoderSize != size)
                latest.reset();
            encoderSize = size;
            previewHeight = preview;
            fps = value;
        }
        signal->wake.notify_one();
    }

    std::shared_ptr<const Frame> frame() {
        const std::lock_guard lock(signal->mutex);
        return latest;
    }

    bool hasFailed() const { return failed; }

private:
    void run(const ScreenMonitor& source, int height) {
        const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            auto codec = createScreenCodec();
            GraphicsCapture graphics;
            graphics.start(source, [signal = signal] {
                {
                    std::lock_guard lock(signal->mutex);
                    signal->ready = true;
                }
                signal->wake.notify_one();
            });
            auto firstFrameDeadline = ScreenClock::time_point{};
            bool receivedFrame = false;
            std::unique_lock lock(signal->mutex);
            auto nextFrame = ScreenClock::now();
            auto nextPreview = ScreenClock::time_point{};
            std::shared_ptr<const ScreenFrame> lastPreview;
            while (!stopping) {
                if (!fps) {
                    signal->wake.wait(lock, [&] { return stopping || fps; });
                    nextFrame = ScreenClock::now();
                    firstFrameDeadline = {};
                    continue;
                }
                const int rate = fps;
                const auto size = encoderSize;
                const int preview = previewHeight;
                const auto changed = [&] {
                    return stopping || fps != rate || encoderSize != size || previewHeight != preview;
                };
                if (signal->wake.wait_until(lock, nextFrame, changed))
                    continue;
                if (firstFrameDeadline == ScreenClock::time_point{})
                    firstFrameDeadline = ScreenClock::now() + 1s;
                if (graphics.active() && !signal->ready) {
                    // A timed check allows startup fallback and source validation even when frames stop.
                    const auto check = receivedFrame ? ScreenClock::now() + 1s : firstFrameDeadline;
                    signal->wake.wait_until(lock, check, [&] { return changed() || signal->ready; });
                    if (changed())
                        continue;
                }
                signal->ready = false;
                lock.unlock();
                const auto now = ScreenClock::now();
                if (source.window) {
                    DWORD process = 0;
                    GetWindowThreadProcessId(reinterpret_cast<HWND>(source.window), &process);
                    if (process != source.process) {
                        failed = true;
                        break;
                    }
                }
                winrt::com_ptr<ID3D11Texture2D> surface;
                std::optional<ScreenFrame> previewFrame;
                std::pair<int, int> sourceSize{};
                const bool previewDue = preview > 0 && (now >= nextPreview || !lastPreview);
                auto frame = graphics.active()
                    ? graphics.read(source.window ? 0 : height, &surface, size.first, size.second,
                                    previewDue ? &previewFrame : nullptr, preview, &sourceSize)
                    : std::nullopt;
                if (previewFrame) {
                    lastPreview = std::make_shared<ScreenFrame>(std::move(*previewFrame));
                    nextPreview = now + std::chrono::microseconds(1'000'000 / maxPreviewFps);
                }
                if (!preview)
                    lastPreview.reset();
                if (frame)
                    receivedFrame = true;
                if (!frame && graphics.active() && !receivedFrame && now >= firstFrameDeadline)
                    graphics.stop();
                if (!graphics.active())
                    frame = source.window ? captureWindow(source) : captureScreen(source, height);
                if (frame && !sourceSize.first)
                    sourceSize = {frame->width, frame->height};
                if (!frame && !source.window && !graphics.active())
                    failed = true;
                if (frame && codec && !source.window && height > 0 && frame->height > height) {
                    const int width = std::max(1, frame->width * height / frame->height);
                    if (auto scaled = scaleScreenFrame(*codec.get(), *frame, width, height))
                        frame = std::move(scaled);
                }
                lock.lock();
                if (fps && encoderSize == size && frame)
                    latest = std::make_shared<Frame>(
                        Frame{std::move(*frame), std::move(surface), lastPreview, sourceSize});
                const auto interval = std::chrono::microseconds(1'000'000 / rate);
                nextFrame = std::max(nextFrame + interval, now + interval / 2);
            }
            if (lock.owns_lock())
                lock.unlock();
            graphics.stop();
        }
        if (SUCCEEDED(apartment))
            CoUninitialize();
    }

    std::thread worker;
    std::shared_ptr<FrameSignal> signal = std::make_shared<FrameSignal>();
    std::shared_ptr<const Frame> latest;
    std::pair<int, int> encoderSize{};
    int previewHeight = 0;
    std::atomic<bool> failed{false};
    int fps = 0;
    bool stopping = false;
};

/// @brief Builds a scaled RGBA frame for the local sharing preview.
std::shared_ptr<const ScreenFrame> makePreview(const ScreenFrame& source, int heightLimit) {
    const int height =
        std::min({source.height, heightLimit, std::max(1, source.height * maxPreviewWidth / source.width)});
    const int width = std::max(1, source.width * height / source.height);
    auto preview = std::make_shared<ScreenFrame>();
    preview->width = width;
    preview->height = height;
    preview->pixels.resize(static_cast<std::size_t>(width) * height * 4);
    const auto* pixels = source.pixels.data();
    auto* out = preview->pixels.data();
    for (int y = 0; y < height; ++y) {
        const auto* row = pixels + static_cast<std::size_t>(y * source.height / height) * source.width * 4;
        for (int x = 0; x < width; ++x) {
            const auto* pixel = row + (x * source.width / width) * 4;
            *out++ = pixel[2];
            *out++ = pixel[1];
            *out++ = pixel[0];
            *out++ = 255;
        }
    }
    return preview;
}

std::string_view screenField(std::string_view& text) {
    const auto space = text.find(' ');
    const auto result = text.substr(0, space);
    text.remove_prefix(space == std::string_view::npos ? text.size() : space + 1);
    return result;
}

template <typename Number> bool screenNumber(std::string_view text, Number& number) {
    if (text.empty())
        return false;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, number);
    return parsed.ec == std::errc{} && parsed.ptr == end && number >= 0;
}

bool screenOrigin(std::string_view value) {
    return value.size() == 32 && value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

struct ReceivedScreenPacket {
    std::string_view source;
    std::string_view viewer;
    std::uint64_t generation;
    std::uint64_t sequence;
    std::string_view payload;
    bool h264 = false;
    std::uint64_t previous = 0;
    int width = 0;
    int height = 0;
    bool snapshot = false;
};

std::uint64_t screenCounter(std::string_view bytes) {
    std::uint64_t value = 0;
    for (unsigned char byte : bytes)
        value = (value << 8) | byte;
    return value;
}

/// @brief Validates a video packet and decodes its route and frame metadata.
std::optional<ReceivedScreenPacket> screenPacket(std::string_view bytes) {
    const auto kind = bytes.substr(0, 2);
    const bool h264 = kind == "S2";
    const auto header = h264 ? h264HeaderBytes : screenPacketHeaderBytes;
    if (bytes.size() <= header || bytes.size() > maxScreenPacketBytes ||
        (!h264 && kind != "S1" && kind != "S3"))
        return std::nullopt;
    const auto source = bytes.substr(2, 32);
    const auto viewer = bytes.substr(34, 32);
    if (!screenOrigin(source) || !screenOrigin(viewer) || source == viewer)
        return std::nullopt;
    const auto generation = screenCounter(bytes.substr(66, 8));
    const auto sequence = screenCounter(bytes.substr(74, 8));
    if (!generation || !sequence)
        return std::nullopt;
    ReceivedScreenPacket packet{source, viewer, generation, sequence, bytes.substr(header), h264};
    packet.snapshot = kind == "S3";
    if (h264) {
        packet.previous = screenCounter(bytes.substr(screenPacketHeaderBytes, 8));
        packet.width = static_cast<int>(screenCounter(bytes.substr(screenPacketHeaderBytes + 8, 2)));
        packet.height = static_cast<int>(screenCounter(bytes.substr(screenPacketHeaderBytes + 10, 2)));
        if (packet.previous >= sequence || packet.width < 2 || packet.width > maxH264Width ||
            packet.width % 2 || packet.height < 2 || packet.height > maxH264Height || packet.height % 2)
            return std::nullopt;
    }
    return packet;
}

/// @brief Encodes the routing and sequence fields before the video payload.
std::string packScreen(std::string_view source, std::string_view viewer, std::uint64_t generation,
                       std::uint64_t seq, std::string_view payload, int width = 0, int height = 0,
                       std::uint64_t previous = 0) {
    std::string packet = width ? "S2" : "S1";
    packet.reserve((width ? h264HeaderBytes : screenPacketHeaderBytes) + payload.size());
    packet += source;
    packet += viewer;
    for (auto value : {generation, seq}) {
        for (int shift = 56; shift >= 0; shift -= 8)
            packet += static_cast<char>((value >> shift) & 0xff);
    }
    if (width) {
        for (int shift = 56; shift >= 0; shift -= 8)
            packet += static_cast<char>((previous >> shift) & 0xff);
        for (const int dimension : {width, height}) {
            packet += static_cast<char>(dimension >> 8);
            packet += static_cast<char>(dimension & 0xff);
        }
    }
    packet += payload;
    return packet;
}

} // namespace

class RoomScreen::State {
    struct WorkerSignal {
        std::mutex mutex;
        std::condition_variable wake;
        bool encoderReady = false;
    };

public:
    State(ChatWindow& window, std::string origin, Send send, Broadcast broadcast, SendFrame sendFrame,
          ConnectionQuality connectionQuality)
        : window(window), origin(std::move(origin)), send(std::move(send)), broadcast(std::move(broadcast)),
          sendFrame(std::move(sendFrame)), connectionQuality(std::move(connectionQuality)),
          audio(this->send) {}

    void start() {
        stopped = false;
        audio.start();
        worker = std::thread([this] { run(); });
    }

    void stop() {
        stopped = true;
        signal->wake.notify_one();
        if (worker.joinable())
            worker.join();
        audio.stop();
    }

    enum class Kind { Announce, Command, Control, Frame };

    struct Event {
        Kind kind;
        int via = 0;
        std::string bytes;
        ScreenCommand command{ScreenCommand::Action::Stop};
    };

    /// @brief Queues a control or video event, dropping excess queued frames.
    void enqueue(Event event) {
        const std::lock_guard lock(signal->mutex);
        if (stopped)
            return;
        if (event.kind == Kind::Frame) {
            const auto packet = screenPacket(event.bytes);
            if (!packet)
                return;
            const auto queued = std::find_if(events.begin(), events.end(), [&](const Event& item) {
                return item.kind == Kind::Frame && item.bytes.compare(0, 74, event.bytes, 0, 74) == 0;
            });
            if (!packet->h264 && queued != events.end()) {
                if (screenPacket(queued->bytes)->sequence < packet->sequence)
                    *queued = std::move(event);
                return;
            }
            if (std::count_if(events.begin(), events.end(),
                              [](const Event& item) { return item.kind == Kind::Frame; }) >= 8)
                return;
        }
        if (events.size() >= 128 && (event.kind == Kind::Frame || event.kind == Kind::Control))
            return;
        events.push_back(std::move(event));
        signal->wake.notify_one();
    }

private:
    struct OfferRoute {
        ScreenOffer screen;
        int via = 0;
        std::uint64_t sequence = 0;
        std::uint64_t generation = 0;
        ScreenClock::time_point expires{};
        ScreenClock::time_point forgetAt{};
    };

    struct Subscription {
        int previous = 0;
        int next = 0;
        int height = 0;
        int fps = 0;
        std::uint64_t sequence = 0;
        std::uint64_t generation = 0;
        ScreenClock::time_point expires{};
        ScreenClock::time_point forgetAt{};
        ScreenClock::time_point nextFrame{};
        bool h264 = false;
        bool h264Large = false;
        ScreenClock::time_point videoBudget{};
    };

    struct SnapshotRoute {
        std::string source;
        std::uint64_t generation;
        int previous;
        int next;
        ScreenClock::time_point expires;
    };

    struct StreamEncoder {
        H264Encoder codec;
        int width = 0, height = 0, fps = 0;
        int bitrateKbps = 0;
        std::uint64_t last = 0;
        bool active = false;
        winrt::com_ptr<ID3D11Device> inputDevice;
        unsigned int emptyFrames = 0;
    };

    struct PlaybackFrame {
        std::shared_ptr<const ScreenFrame> frame;
        bool h264;
    };

    /// @brief Runs the screen worker and schedules capture, playback, and route maintenance.
    void run() {
        const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(apartment))
            codec = createScreenCodec();
        const auto* media = mediaFoundation();
        h264Available =
            SUCCEEDED(apartment) && media && SUCCEEDED(media->startup(MF_VERSION, MFSTARTUP_FULL));
        while (!stopped) {
            std::deque<Event> batch;
            {
                std::unique_lock lock(signal->mutex);
                auto deadline = ScreenClock::now() + 250ms;
                if (monitor)
                    deadline = std::min({deadline, nextOffer, nextCapture});
                if (!view.watching.empty())
                    deadline = std::min(deadline, nextWatch);
                if (!playbackFrames.empty())
                    deadline = std::min(deadline, nextPlayback);
                signal->wake.wait_until(lock, deadline, [&] { return stopped || !events.empty() || signal->encoderReady; });
                signal->encoderReady = false;
                batch.swap(events);
            }
            for (auto& event : batch) {
                if (stopped)
                    break;
                if (event.kind == Kind::Control)
                    control(event.via, event.bytes);
                else if (event.kind == Kind::Frame)
                    frame(event.via, std::move(event.bytes));
                else if (event.kind == Kind::Command)
                    apply(event.command);
                else
                    nextOffer = {};
            }
            if (stopped)
                break;
            tick();
            publish();
        }
        capture.stop();
        audio.update(0, false, {}, {}, {}, 0);
        encoders.clear();
        decoder.reset();
        if (h264Available)
            media->shutdown();
        codec = nullptr;
        if (SUCCEEDED(apartment))
            CoUninitialize();
    }

    /// @brief Copies the current screen state and available offers into the chat view.
    void publish() {
        view.offers.clear();
        view.viewers.clear();
        const auto now = ScreenClock::now();
        for (const auto& entry : offers) {
            if (entry.second.expires > now)
                view.offers.push_back(entry.second.screen);
        }
        if (monitor) {
            for (const auto& [key, subscription] : subscriptions) {
                if (key.first == origin && subscription.generation == shareGeneration &&
                    subscription.fps > 0 && subscription.expires > now)
                    view.viewers.push_back(key.second);
            }
        }
        window.setRoomScreen(view);
    }

    /// @brief Broadcasts the current capture dimensions, rate, and stream generation.
    void sendOffer() {
        const auto [width, height] = monitor ? screenSize(*monitor, shareHeight) : std::pair<int, int>{0, 0};
        broadcast(0, "s1 offer " + origin + ' ' + std::to_string(++sequence) + ' ' +
                         std::to_string(monitor ? shareGeneration : 0) + ' ' + std::to_string(width) + ' ' +
                         std::to_string(height) + ' ' + std::to_string(monitor ? sourceFps() : 0));
        nextOffer = ScreenClock::now() + offerInterval;
    }

    int sourceFps() const {
        const int limit = std::min(monitor->refreshRate, maxStreamFps);
        return shareFps ? std::min(shareFps, limit) : limit;
    }

    /// @brief Sends or refreshes a subscription for the selected screen share.
    void sendWatch(bool enabled) {
        if (view.watching.empty())
            return;
        const auto offer = offers.find(view.watching);
        if (offer == offers.end() || offer->second.expires <= ScreenClock::now())
            return;
        const auto& screen = offer->second.screen;
        const int height =
            view.receiveHeight > 0 ? std::min(view.receiveHeight, screen.height) : screen.height;
        const int limit = std::min(screen.fps, maxStreamFps);
        const int fps = view.receiveFps > 0 ? std::min(view.receiveFps, limit) : limit;
        send(offer->second.via,
             "s1 watch " + origin + ' ' + view.watching + ' ' + std::to_string(++sequence) + ' ' +
                 std::to_string(offer->second.generation) + ' ' + std::to_string(enabled ? height : 0) + ' ' +
                 std::to_string(enabled ? fps : 0));
        if (enabled && h264Available) {
            const auto prefix =
                "s1 codec " + origin + ' ' + view.watching + ' ' + std::to_string(offer->second.generation);
            send(offer->second.via, prefix + (allowH264 ? " h264" : " jpeg"));
            if (allowH264)
                send(offer->second.via, prefix + " h264-4k");
        }
        nextWatch = ScreenClock::now() + watchInterval;
    }

    /// @brief Clears playback state and releases decoder references.
    void stopWatching(const char* status) {
        sendWatch(false);
        view.watching.clear();
        view.frame.reset();
        playbackFrames.clear();
        nextPlayback = {};
        previousFrameArrival = {};
        playbackInterval = {};
        view.watchingH264 = false;
        decoder.reset();
        lastH264 = 0;
        h264Misses = 0;
        h264RecoverySince = {};
        allowH264 = true;
        view.status = status;
        lastFrame = 0;
    }

    /// @brief Closes capture and withdraws the existing stream offer.
    void stopSharing(const char* status) {
        capture.stop();
        monitor.reset();
        view.sharing = false;
        view.adaptingQuality = false;
        view.preview.reset();
        encoders.clear();
        streamRates.clear();
        view.status = status;
        sendOffer();
    }

    /// @brief Handles screen-sharing selections and commands from the UI.
    void apply(const ScreenCommand& command) {
        switch (command.action) {
        case ScreenCommand::Action::Start: {
            const auto monitors =
                command.monitor.compare(0, 4, L"app:") == 0 ? screenApplications() : screenMonitors();
            const auto selected = std::find_if(monitors.begin(), monitors.end(), [&](const auto& item) {
                return item.device == command.monitor;
            });
            if (!codec || selected == monitors.end() || command.height < 0 ||
                command.height > maxScreenDimension || command.fps < 0 || command.fps > maxScreenFps ||
                command.bitrateMbps < 2 || command.bitrateMbps > 32) {
                view.status = "Could not start sharing this source.";
                return;
            }
            encoders.clear();
            streamRates.clear();
            capture.start(*selected, command.height);
            gpuInputRejected = false;
            nextSourceCheck = {};
            monitor = *selected;
            shareGeneration = sequence + 1;
            shareHeight = command.height;
            shareFps = command.fps;
            shareBitrateMbps = command.bitrateMbps;
            shareAudio = command.audio;
            nextCapture = {};
            nextPreview = {};
            view.preview.reset();
            view.sharing = true;
            view.adaptingQuality = false;
            view.status.clear();
            sendOffer();
            break;
        }
        case ScreenCommand::Action::Stop:
            stopSharing("");
            break;
        case ScreenCommand::Action::Watch: {
            const auto source = offers.find(command.target);
            if (!codec || source == offers.end() || source->second.expires <= ScreenClock::now()) {
                view.status = "This stream is unavailable.";
                return;
            }
            if (view.watching != command.target) {
                stopWatching("");
                view.watching = command.target;
                view.receiveHeight = 0;
                view.receiveFps = 0;
            }
            sendWatch(true);
            break;
        }
        case ScreenCommand::Action::StopWatching:
            stopWatching("");
            break;
        case ScreenCommand::Action::ReceiveSettings:
            if (!view.watching.empty()) {
                view.receiveHeight = std::clamp(command.height, 0, maxScreenDimension);
                view.receiveFps = std::clamp(command.fps, 0, maxScreenFps);
                sendWatch(true);
            }
            break;
        case ScreenCommand::Action::ReceiveVolume:
            view.receiveVolumeDb = std::clamp(command.volumeDb, mutedGainDb, maxGainDb);
            break;
        case ScreenCommand::Action::Snapshot: {
            view.snapshot.reset();
            view.snapshotSource = command.target;
            const auto route = offers.find(command.target);
            if (route != offers.end() && route->second.expires > ScreenClock::now()) {
                snapshotRequest = ++sequence;
                const auto message = "s1 snapshot " + origin + ' ' + command.target + ' ' +
                                     std::to_string(route->second.generation) + ' ' +
                                     std::to_string(snapshotRequest);
                send(route->second.via, message);
            }
            break;
        }
        }
    }

    /// @brief Updates the route to a screen source and forwards newer announcements.
    void offer(int via, std::string_view text, const std::string& bytes) {
        const auto source = screenField(text);
        std::uint64_t seq = 0, generation = 0;
        int width = 0, height = 0, fps = 0;
        if (source == origin || !screenOrigin(source) || !screenNumber(screenField(text), seq) || !seq ||
            !screenNumber(screenField(text), generation) || generation > seq ||
            !screenNumber(screenField(text), width) || !screenNumber(screenField(text), height) ||
            !screenNumber(text, fps) || width > maxScreenDimension || height > maxScreenDimension ||
            width * height > maxScreenPixels || fps > maxScreenFps || (!width != !height) ||
            (!width != !fps) || (!width != !generation))
            return;
        auto current = offers.find(source);
        if (current == offers.end() && offers.size() >= 128)
            return;
        if (current != offers.end() && seq <= current->second.sequence)
            return;
        if (view.watching == source &&
            (current == offers.end() || current->second.generation != generation)) {
            stopWatching("The stream ended.");
        }
        const auto now = ScreenClock::now();
        offers[std::string(source)] = {{std::string(source), width, height, fps},
                                       via,
                                       seq,
                                       generation,
                                       width ? now + screenLease : ScreenClock::time_point{},
                                       now + routeRetention};
        broadcast(via, bytes);
    }

    /// @brief Records or forwards a viewer's screen-sharing subscription.
    void watch(int via, std::string_view text, const std::string& bytes) {
        const auto viewer = screenField(text);
        const auto source = screenField(text);
        std::uint64_t seq = 0, generation = 0;
        int height = 0, fps = 0;
        if (viewer == origin || viewer == source || !screenOrigin(viewer) || !screenOrigin(source) ||
            !screenNumber(screenField(text), seq) || !seq || !screenNumber(screenField(text), generation) ||
            !generation || !screenNumber(screenField(text), height) || !screenNumber(text, fps) ||
            height > maxScreenDimension || fps > maxScreenFps || (!height != !fps))
            return;

        const auto route = offers.find(source);
        if (source == origin ? !monitor || generation != shareGeneration
                             : route == offers.end() || generation != route->second.generation)
            return;
        const auto key = std::make_pair(std::string(source), std::string(viewer));
        auto existing = subscriptions.find(key);
        if (existing == subscriptions.end() && subscriptions.size() >= 512)
            return;
        auto& sub = existing == subscriptions.end() ? subscriptions[key] : existing->second;
        if (seq <= sub.sequence)
            return;
        const auto now = ScreenClock::now();
        if (source == origin) {
            const bool sameStream = sub.generation == generation && fps > 0;
            const auto nextFrame = sameStream ? sub.nextFrame : ScreenClock::time_point{};
            const bool h264 = sameStream && sub.h264;
            const bool h264Large = sameStream && sub.h264Large;
            const auto videoBudget = sameStream ? sub.videoBudget : ScreenClock::time_point{};
            if (!sameStream)
                encoders.erase(std::string(viewer));
            sub = {via,
                   0,
                   height,
                   fps,
                   seq,
                   generation,
                   fps ? now + screenLease : ScreenClock::time_point{},
                   now + routeRetention,
                   nextFrame,
                   h264,
                   h264Large,
                   videoBudget};
            return;
        }

        const int next = !fps && sub.next ? sub.next : route->second.via;
        const bool sent = next && next != via && (!fps || route->second.expires > now) && send(next, bytes);
        sub = {via,
               next,
               height,
               fps,
               seq,
               generation,
               sent && fps ? now + screenLease : ScreenClock::time_point{},
               now + routeRetention};
    }

    /// @brief Applies or forwards a codec preference for an active subscription.
    void chooseCodec(int via, std::string_view text, const std::string& bytes) {
        const auto viewer = screenField(text);
        const auto source = screenField(text);
        std::uint64_t generation = 0;
        if (!screenOrigin(viewer) || !screenOrigin(source) || viewer == source ||
            !screenNumber(screenField(text), generation) || !generation ||
            (text != "h264" && text != "h264-4k" && text != "jpeg"))
            return;
        const auto sub = subscriptions.find({std::string(source), std::string(viewer)});
        if (sub == subscriptions.end() || sub->second.generation != generation ||
            sub->second.previous != via || sub->second.expires <= ScreenClock::now())
            return;
        if (source == origin) {
            sub->second.h264 = h264Available && text != "jpeg";
            if (text == "h264-4k")
                sub->second.h264Large = sub->second.h264;
            if (!sub->second.h264) {
                sub->second.h264Large = false;
                encoders.erase(std::string(viewer));
            }
        } else if (sub->second.next && sub->second.next != via)
            send(sub->second.next, bytes);
    }

    /// @brief Dispatches commands from the screen-sharing control protocol.
    void control(int via, const std::string& bytes) {
        std::string_view text = bytes;
        if (screenField(text) != "s1")
            return;
        const auto command = screenField(text);
        if (command == "offer")
            offer(via, text, bytes);
        else if (command == "watch")
            watch(via, text, bytes);
        else if (command == "snapshot")
            requestSnapshot(via, text, bytes);
        else if (command == "codec")
            chooseCodec(via, text, bytes);
        else if (command == "audio")
            receiveAudio(via, text, bytes);
    }

    void requestSnapshot(int via, std::string_view text, const std::string& bytes) {
        const auto viewer = screenField(text);
        const auto source = screenField(text);
        std::uint64_t generation = 0, request = 0;
        const auto now = ScreenClock::now();
        if (!screenOrigin(viewer) || viewer == origin || !screenOrigin(source) || source == viewer ||
            !screenNumber(screenField(text), generation) || !screenNumber(text, request) || !request ||
            snapshotRoutes.size() >= 128)
            return;
        const auto key = std::make_pair(std::string(viewer), request);
        if (snapshotRoutes.count(key))
            return;
        int next = 0;
        if (source == origin) {
            if (!monitor || !codec || generation != shareGeneration)
                return;
            nextCapture = std::min(nextCapture, std::max(now, nextSnapshotCapture));
        } else {
            const auto route = offers.find(source);
            if (route == offers.end() || route->second.expires <= now ||
                route->second.generation != generation || route->second.via == via ||
                !send(route->second.via, bytes))
                return;
            next = route->second.via;
        }
        snapshotRoutes.emplace(key, SnapshotRoute{std::string(source), generation, via, next, now + 4s});
    }

    void sendSnapshots(const ScreenFrame& frame) {
        std::string jpeg;
        for (auto it = snapshotRoutes.begin(); it != snapshotRoutes.end();) {
            const auto& route = it->second;
            if (route.source != origin) {
                ++it;
                continue;
            }
            if (route.generation == shareGeneration) {
                if (jpeg.empty())
                    jpeg = encodeScreenFrame(*codec.get(), frame, 144, 24 * 1024);
                if (!jpeg.empty()) {
                    auto packet =
                        packScreen(origin, it->first.first, shareGeneration, it->first.second, jpeg);
                    packet[1] = '3';
                    sendFrame(route.previous, it->first.first, std::move(packet));
                }
            }
            it = snapshotRoutes.erase(it);
        }
    }

    /// @brief Routes screen audio to the local player or a downstream viewer.
    void receiveAudio(int via, std::string_view text, const std::string& packet) {
        const auto source = screenField(text);
        const auto viewer = screenField(text);
        std::uint64_t generation = 0, number = 0;
        if (!screenOrigin(source) || !screenOrigin(viewer) || !screenNumber(screenField(text), generation) ||
            !screenNumber(screenField(text), number) || !number || text.empty() || text.size() > 1024)
            return;
        const auto now = ScreenClock::now();
        const auto offer = offers.find(source);
        if (offer == offers.end() || offer->second.expires <= now || offer->second.generation != generation)
            return;
        if (viewer == origin) {
            if (view.watching != source || via != offer->second.via)
                return;
            if (auto opus = decodeFileBytes(text))
                audio.receive(std::string(source) + ':' + std::to_string(generation), number,
                              std::move(*opus));
            return;
        }
        const auto sub = subscriptions.find({std::string(source), std::string(viewer)});
        if (sub != subscriptions.end() && sub->second.expires > now && sub->second.next == via &&
            sub->second.generation == generation)
            send(sub->second.previous, packet);
    }

    /// @brief Refreshes stream audio routes and reports capture failures.
    void updateAudio(ScreenClock::time_point now) {
        std::vector<std::pair<int, std::string>> routes;
        if (monitor && shareAudio) {
            for (const auto& [key, sub] : subscriptions) {
                if (key.first != origin || sub.generation != shareGeneration || sub.expires <= now)
                    continue;
                routes.emplace_back(sub.previous, "s1 audio " + origin + ' ' + key.second + ' ' +
                                                      std::to_string(shareGeneration) + ' ');
            }
        }
        std::string session;
        const auto offer = offers.find(view.watching);
        if (!view.watching.empty() && offer != offers.end())
            session = view.watching + ':' + std::to_string(offer->second.generation);
        const auto settings = window.settings();
        const auto process = monitor && monitor->window ? monitor->process : GetCurrentProcessId();
        audio.update(process, monitor && monitor->window, std::move(routes), std::move(session),
                     settings->speakers, view.receiveVolumeDb);
        if (monitor && shareAudio && audio.captureFailed())
            view.status = "Stream audio could not be captured. Retrying.";
        else if (view.status == "Stream audio could not be captured. Retrying.")
            view.status.clear();
    }

    /// @brief Relays video frames or decodes frames addressed to the local viewer.
    void frame(int via, std::string bytes) {
        const auto packet = screenPacket(bytes);
        if (!packet)
            return;
        const auto now = ScreenClock::now();
        if (packet->snapshot) {
            if (packet->payload.size() > 32 * 1024)
                return;
            if (packet->viewer == origin) {
                const auto offer = offers.find(packet->source);
                if (codec && !view.snapshot && view.snapshotSource == packet->source &&
                    snapshotRequest == packet->sequence && offer != offers.end() &&
                    offer->second.generation == packet->generation && offer->second.via == via)
                    view.snapshot = decodeScreenFrame(*codec.get(), packet->payload, 1024, 144);
            } else {
                const auto key = std::make_pair(std::string(packet->viewer), packet->sequence);
                const auto route = snapshotRoutes.find(key);
                if (route != snapshotRoutes.end() && route->second.expires > now &&
                    route->second.next == via && route->second.source == packet->source &&
                    route->second.generation == packet->generation) {
                    sendFrame(route->second.previous, key.first, std::move(bytes));
                    snapshotRoutes.erase(route);
                }
            }
            return;
        }
        if (packet->viewer != origin) {
            const auto sub = subscriptions.find({std::string(packet->source), std::string(packet->viewer)});
            const auto source = offers.find(packet->source);
            if (sub != subscriptions.end() && sub->second.expires > now && sub->second.next == via &&
                source != offers.end() && source->second.expires > now &&
                source->second.generation == packet->generation &&
                sub->second.generation == packet->generation) {
                const std::string viewer(packet->viewer);
                sendFrame(sub->second.previous, viewer, std::move(bytes));
            }
            return;
        }
        if (!codec || view.watching != packet->source || packet->sequence <= lastFrame)
            return;
        const auto offer = offers.find(packet->source);
        if (offer == offers.end() || offer->second.expires <= now ||
            offer->second.generation != packet->generation || offer->second.via != via)
            return;
        const auto& size = offer->second.screen;
        const int height = view.receiveHeight > 0 ? std::min(view.receiveHeight, size.height) : size.height;
        if (packet->h264 &&
            (!h264Available || !allowH264 || packet->width > size.width || packet->height > height))
            return;
        std::shared_ptr<const ScreenFrame> decoded;
        if (packet->h264) {
            if (packet->sequence <= lastH264)
                return;
            if (!packet->previous &&
                (!lastH264 || decoderWidth != packet->width || decoderHeight != packet->height)) {
                if (decoder.open(packet->width, packet->height)) {
                    decoderWidth = packet->width;
                    decoderHeight = packet->height;
                }
                lastH264 = 0;
            }
            const auto result = (!packet->previous || packet->previous == lastH264) &&
                                        decoderWidth == packet->width && decoderHeight == packet->height
                                    ? decoder.decode(packet->payload)
                                    : std::nullopt;
            if (!result) {
                lastH264 = 0;
                ++h264Misses;
                if (h264RecoverySince == ScreenClock::time_point{})
                    h264RecoverySince = now;
                return;
            }
            lastH264 = packet->sequence;
            if (h264Misses)
                --h264Misses;
            decoded = *result;
            if (!decoded && h264RecoverySince == ScreenClock::time_point{})
                h264RecoverySince = now;
        } else {
            decoded = decodeScreenFrame(*codec.get(), packet->payload, size.width, height);
            lastH264 = 0;
        }
        if (decoded) {
            using Microseconds = std::chrono::microseconds;
            const auto nominal = Microseconds(
                1'000'000 /
                std::clamp(view.receiveFps > 0 ? std::min(view.receiveFps, size.fps) : size.fps, 1, 60));
            const auto gap = std::chrono::duration_cast<Microseconds>(now - previousFrameArrival);
            if (previousFrameArrival == ScreenClock::time_point{} ||
                gap > std::max(Microseconds(250ms), nominal * 4)) {
                playbackFrames.clear();
                playbackInterval = nominal;
                nextPlayback = now + std::clamp(nominal, Microseconds(45ms), Microseconds(100ms));
            } else if (gap >= nominal / 2 && gap <= nominal * 3) {
                playbackInterval = std::max(nominal, (playbackInterval * 7 + gap) / 8);
            }
            previousFrameArrival = now;
            if (playbackFrames.size() >= 4)
                playbackFrames.pop_front();
            playbackFrames.push_back({std::move(decoded), packet->h264});
            h264RecoverySince = {};
            lastFrame = packet->sequence;
        }
    }

    /// @brief Paces playback and publishes the next decoded video frame.
    void presentFrame(ScreenClock::time_point now) {
        if (playbackFrames.empty() || now < nextPlayback)
            return;
        auto item = std::move(playbackFrames.front());
        playbackFrames.pop_front();
        view.frame = std::move(item.frame);
        view.watchingH264 = item.h264;
        view.status.clear();
        const auto interval = playbackFrames.size() >= 2 ? playbackInterval * 9 / 10 : playbackInterval;
        nextPlayback = std::max(nextPlayback + interval, now + interval / 2);
    }

    /// @brief Encodes a frame using the viewer's dimensions and current bitrate budget.
    std::string encodeH264(std::string_view viewer, const ScreenFrame& source, int height, int fps,
                           int bitrateKbps, bool large, ID3D11Texture2D* surface) {
        const auto key = std::string(viewer);
        auto found = encoders.find(key);
        if (found == encoders.end() && encoders.size() >= 4)
            return {};
        auto& encoder = found == encoders.end() ? encoders.try_emplace(key).first->second : found->second;
        const auto dimensions = surface ? std::make_pair(source.width, source.height)
                                        : h264Size(source.width, source.height, height, large);
        const auto [width, outputHeight] = dimensions;
        winrt::com_ptr<ID3D11Device> inputDevice;
        if (surface)
            surface->GetDevice(inputDevice.put());
        fps = std::min(fps, 60);
        if (width != encoder.width || outputHeight != encoder.height || fps != encoder.fps ||
            bitrateKbps != encoder.bitrateKbps || inputDevice.get() != encoder.inputDevice.get()) {
            encoder.width = width;
            encoder.height = outputHeight;
            encoder.fps = fps;
            encoder.bitrateKbps = bitrateKbps;
            encoder.last = 0;
            encoder.emptyFrames = 0;
            encoder.inputDevice = inputDevice;
            encoder.active = encoder.codec.open(width, outputHeight, fps, bitrateKbps * 1000, true,
                                                inputDevice.get(), [weak = std::weak_ptr<WorkerSignal>(signal)] {
                if (auto wake = weak.lock()) {
                    {
                        std::lock_guard lock(wake->mutex);
                        wake->encoderReady = true;
                    }
                    wake->wake.notify_one();
                }
            });
        }
        if (!encoder.active)
            return {};
        auto result = encoder.codec.encode(source, surface);
        if (result && result->bytes.empty() && ++encoder.emptyFrames >= 6)
            result.reset();
        return packEncoded(viewer, encoder, std::move(result));
    }

    std::string packEncoded(std::string_view viewer, StreamEncoder& encoder, std::optional<H264Frame> result) {
        if (!result || result->bytes.size() > maxScreenPacketBytes - h264HeaderBytes) {
            if (encoder.inputDevice) {
                gpuInputRejected = true;
                nextCapture = {};
            }
            encoder.active = !encoder.inputDevice && encoder.codec.hardware() &&
                             encoder.codec.open(encoder.width, encoder.height, encoder.fps,
                                                encoder.bitrateKbps * 1000, false);
            encoder.last = 0;
            encoder.emptyFrames = 0;
            return {};
        }
        if (result->bytes.empty() || (!result->keyframe && !encoder.last))
            return {};
        encoder.emptyFrames = 0;
        const auto sequence = ++frameSequence;
        auto packet = packScreen(origin, viewer, shareGeneration, sequence, result->bytes,
                                 encoder.width, encoder.height, result->keyframe ? 0 : encoder.last);
        encoder.last = sequence;
        return packet;
    }

    void sendVideo(Subscription& sub, std::string_view viewer, std::string packet, int bitrateKbps,
                   ScreenClock::time_point now) {
        const auto cost = std::chrono::microseconds((packet.size() * 8000 + bitrateKbps - 1) / bitrateKbps);
        // Save idle bandwidth for keyframes and other short bursts, then charge every transmitted byte.
        sub.videoBudget = std::max(sub.videoBudget, now - videoBurstAllowance) + cost;
        sendFrame(sub.previous, viewer, std::move(packet));
    }

    void drainEncoderOutputs(ScreenClock::time_point now) {
        for (auto& [viewer, encoder] : encoders) {
            const auto route = subscriptions.find({origin, viewer});
            if (!encoder.active || route == subscriptions.end() || route->second.generation != shareGeneration ||
                !route->second.h264 || route->second.expires <= now)
                continue;
            auto packet = packEncoded(viewer, encoder, encoder.codec.takeOutput());
            if (!packet.empty())
                sendVideo(route->second, viewer, std::move(packet), encoder.bitrateKbps, now);
        }
    }

    /// @brief Captures a frame and schedules video per viewer using its route quality.
    void transmit(ScreenClock::time_point now) {
        auto nextFrame = now + 250ms;
        const bool showingPreview = window.isScreenPreviewVisible();
        const bool previewDue = showingPreview && now >= nextPreview;
        const int previewHeight =
            shareHeight > 0 ? std::min(shareHeight, maxPreviewHeight) : maxPreviewHeight;

        std::vector<std::pair<std::string_view, Subscription*>> due;
        std::map<int, int> viewersPerLink;
        std::pair<int, int> gpuSize{};
        bool gpuEligible = !gpuInputRejected;
        const auto [sourceWidth, sourceHeight] = screenSize(*monitor, shareHeight);
        for (auto& [key, sub] : subscriptions) {
            if (key.first != origin || sub.generation != shareGeneration || sub.expires <= now)
                continue;
            ++viewersPerLink[sub.previous];
            if (gpuEligible) {
                const auto size = h264Size(sourceWidth, sourceHeight, std::min(sourceHeight, sub.height),
                                           sub.h264Large);
                gpuEligible = sub.h264 && size.first > 0 && size.second > 0 &&
                              (!gpuSize.first || size == gpuSize);
                gpuSize = size;
            }
            const auto eligible = std::max(sub.nextFrame, sub.videoBudget);
            if (eligible <= now)
                due.emplace_back(key.second, &sub);
            else
                nextFrame = std::min(nextFrame, eligible);
        }

        for (auto it = streamRates.begin(); it != streamRates.end();) {
            if (viewersPerLink.find(it->first) == viewersPerLink.end())
                it = streamRates.erase(it);
            else
                ++it;
        }

        const int bitrateLimit = shareBitrateMbps * 1000;
        view.adaptingQuality = false;
        for (const auto& [via, viewers] : viewersPerLink) {
            auto& rate = streamRates[via];
            if (const auto sample = connectionQuality(via); sample && now - sample->sampledAt < 6s)
                rate.update(*sample);
            view.adaptingQuality |= rate.bitrateKbps(bitrateLimit, viewers) < bitrateLimit;
        }

        nextCapture = showingPreview ? std::min(nextFrame, nextPreview) : nextFrame;
        const bool snapshotPending =
            std::any_of(snapshotRoutes.begin(), snapshotRoutes.end(), [&](const auto& item) {
                return item.second.source == origin && item.second.generation == shareGeneration;
            });
        const bool snapshotDue = snapshotPending && now >= nextSnapshotCapture;
        if (snapshotPending && !snapshotDue) {
            nextFrame = std::min(nextFrame, nextSnapshotCapture);
            nextCapture = std::min(nextCapture, nextSnapshotCapture);
        }
        const int captureRate = !viewersPerLink.empty() ? sourceFps()
                                : showingPreview ? std::min(sourceFps(), maxPreviewFps)
                                : snapshotPending ? 4 : 0;
        if (!gpuEligible)
            gpuSize = {};
        const int readbackHeight = showingPreview ? previewHeight : snapshotPending ? 144 : 0;
        capture.setDemand(captureRate, gpuSize, readbackHeight);
        if (due.empty() && !previewDue && !snapshotDue)
            return;

        if (now >= nextSourceCheck) {
            nextSourceCheck = now + 1s;
            if (monitor->window) {
                DWORD process = 0;
                GetWindowThreadProcessId(reinterpret_cast<HWND>(monitor->window), &process);
                if (process != monitor->process) {
                    stopSharing("The shared application is no longer available.");
                    return;
                }
            } else {
                const auto monitors = screenMonitors();
                const auto selected = std::find_if(monitors.begin(), monitors.end(), [&](const auto& item) {
                    return item.device == monitor->device;
                });
                if (selected == monitors.end()) {
                    stopSharing("The shared display is no longer available.");
                    return;
                }
                if (monitor->width != selected->width || monitor->height != selected->height ||
                    monitor->refreshRate != selected->refreshRate || monitor->x != selected->x ||
                    monitor->y != selected->y) {
                    monitor = *selected;
                    capture.start(*selected, shareHeight);
                    capture.setDemand(captureRate);
                    sendOffer();
                }
            }
        }
        if (capture.hasFailed()) {
            stopSharing(monitor->window ? "The shared application is no longer available."
                                       : "Could not capture the selected display.");
            return;
        }
        const auto capturedFrame = capture.frame();
        if (!capturedFrame) {
            nextCapture = now + 4ms;
            return;
        }
        const auto* captured = &capturedFrame->image;
        const auto surface = capturedFrame->surface.get();
        const auto [capturedWidth, capturedHeight] = capturedFrame->sourceSize;
        if (monitor->window && (monitor->width != capturedWidth || monitor->height != capturedHeight)) {
            monitor->width = capturedWidth;
            monitor->height = capturedHeight;
            sendOffer();
            nextCapture = now + 4ms;
            return;
        }
        if (gpuSize.first && !surface)
            gpuInputRejected = true;
        const auto* previewSource = surface ? capturedFrame->preview.get() : captured;
        if (previewDue && previewSource) {
            view.preview = makePreview(*previewSource, previewHeight);
            nextPreview = now + std::chrono::microseconds(1'000'000 / std::min(sourceFps(), maxPreviewFps));
        }
        if (snapshotDue && previewSource) {
            sendSnapshots(*previewSource);
            nextSnapshotCapture = now + 250ms;
        }
        if (showingPreview)
            nextFrame = std::min(nextFrame, nextPreview);
        std::map<std::tuple<int, int, int>, std::string> encodes;
        for (const auto& [viewer, sub] : due) {
            const int height = std::min(captured->height,
                                        std::min(sub->height, shareHeight ? shareHeight : captured->height));
            const auto& rate = streamRates.at(sub->previous);
            const int fps = rate.frameRate(std::min(sourceFps(), sub->fps));
            const int bitrateKbps = rate.bitrateKbps(bitrateLimit, viewersPerLink.at(sub->previous));
            const auto frameInterval = std::chrono::microseconds(1'000'000 / fps);
            if (sub->h264) {
                auto packet = encodeH264(viewer, *captured, height, fps, bitrateKbps, sub->h264Large, surface);
                const auto encoder = encoders.find(viewer);
                if (!packet.empty() ||
                    (encoder != encoders.end() && encoder->second.active)) {
                    if (!packet.empty())
                        sendVideo(*sub, viewer, std::move(packet), bitrateKbps, now);
                    sub->nextFrame = now + frameInterval;
                    nextFrame = std::min(nextFrame, std::max(sub->nextFrame, sub->videoBudget));
                    continue;
                }
            }
            if (surface) {
                gpuInputRejected = true;
                capture.setDemand(captureRate);
                nextCapture = now + 4ms;
                return;
            }
            auto [encoded, first] = encodes.try_emplace(std::make_tuple(height, fps, bitrateKbps));
            if (first) {
                const auto bytesPerFrame =
                    std::max<std::size_t>(4096, static_cast<std::size_t>(bitrateKbps) * 1000 / 8 / fps);
                const auto target = std::min(maxScreenJpegBytes, bytesPerFrame - screenPacketHeaderBytes);
                encoded->second = encodeScreenFrame(*codec.get(), *captured, height, target);
                if (encoded->second.empty() && height > 720) {
                    // A very detailed native frame may exceed the packet size even at minimum JPEG quality.
                    encoded->second =
                        encodeScreenFrame(*codec.get(), *captured, std::min(1080, height * 2 / 3), target);
                }
                if (encoded->second.empty() && bitrateKbps < bitrateLimit && height > 360) {
                    encoded->second = encodeScreenFrame(*codec.get(), *captured, 360, target);
                }
            }
            if (!encoded->second.empty()) {
                auto packet = packScreen(origin, viewer, shareGeneration, ++frameSequence, encoded->second);
                sendVideo(*sub, viewer, std::move(packet), bitrateKbps, now);
            }
            sub->nextFrame = now + frameInterval;
            nextFrame = std::min(nextFrame, std::max(sub->nextFrame, sub->videoBudget));
        }
        nextCapture = std::max(now + std::chrono::microseconds(1'000'000 / sourceFps()), nextFrame);
    }

    /// @brief Expires screen routes and advances the capture and playback schedules.
    void tick() {
        const auto now = ScreenClock::now();
        for (auto it = snapshotRoutes.begin(); it != snapshotRoutes.end();) {
            if (it->second.expires <= now)
                it = snapshotRoutes.erase(it);
            else
                ++it;
        }
        for (auto it = offers.begin(); it != offers.end();) {
            if (it->second.forgetAt <= now)
                it = offers.erase(it);
            else
                ++it;
        }
        for (auto it = subscriptions.begin(); it != subscriptions.end();) {
            if (it->second.forgetAt <= now) {
                if (it->first.first == origin)
                    encoders.erase(it->first.second);
                it = subscriptions.erase(it);
            } else
                ++it;
        }
        if (monitor && now >= nextOffer)
            sendOffer();
        if (allowH264 && (h264Misses >= 16 || (h264RecoverySince != ScreenClock::time_point{} &&
                                               now - h264RecoverySince >= h264RecoveryLimit))) {
            allowH264 = false;
            h264RecoverySince = {};
            sendWatch(true);
        }
        if (!view.watching.empty() && now >= nextWatch) {
            const auto source = offers.find(view.watching);
            if (source == offers.end() || source->second.expires <= now)
                stopWatching("The stream ended.");
            else
                sendWatch(true);
        }
        updateAudio(now);
        presentFrame(now);
        if (monitor && codec) {
            drainEncoderOutputs(now);
            if (now >= nextCapture)
                transmit(now);
        }
    }

    ChatWindow& window;
    const std::string origin;
    Send send;
    Broadcast broadcast;
    SendFrame sendFrame;
    ConnectionQuality connectionQuality;
    ScreenAudio audio;
    std::atomic<bool> stopped{true};
    std::thread worker;
    std::shared_ptr<WorkerSignal> signal = std::make_shared<WorkerSignal>();
    std::deque<Event> events;
    winrt::com_ptr<IWICImagingFactory> codec;
    std::map<std::string, OfferRoute, std::less<>> offers;
    std::map<std::pair<std::string, std::string>, Subscription> subscriptions;
    std::map<std::pair<std::string, std::uint64_t>, SnapshotRoute> snapshotRoutes;
    std::uint64_t snapshotRequest = 0;
    ScreenClock::time_point nextSnapshotCapture{};
    ScreenView view;
    std::deque<PlaybackFrame> playbackFrames;
    ScreenClock::time_point nextPlayback{};
    ScreenClock::time_point previousFrameArrival{};
    std::chrono::microseconds playbackInterval{};
    H264Decoder decoder;
    std::map<std::string, StreamEncoder, std::less<>> encoders;
    std::map<int, AdaptiveStreamRate> streamRates;
    bool h264Available = false;
    bool allowH264 = true;
    int decoderWidth = 0, decoderHeight = 0;
    std::uint64_t lastH264 = 0;
    unsigned int h264Misses = 0;
    ScreenClock::time_point h264RecoverySince{};
    std::optional<ScreenMonitor> monitor;
    CaptureWorker capture;
    bool gpuInputRejected = false;
    ScreenClock::time_point nextSourceCheck{};
    int shareHeight = 0;
    int shareFps = 0;
    int shareBitrateMbps = defaultScreenBitrateMbps;
    bool shareAudio = false;
    std::uint64_t sequence = 0;
    std::uint64_t shareGeneration = 0;
    std::uint64_t frameSequence = 0;
    std::uint64_t lastFrame = 0;
    ScreenClock::time_point nextOffer{}, nextWatch{}, nextCapture{}, nextPreview{};
};

RoomScreen::RoomScreen(ChatWindow& window, std::string origin, Send send, Broadcast broadcast,
                       SendFrame sendFrame, ConnectionQuality connectionQuality)
    : state(std::make_unique<State>(window, std::move(origin), std::move(send), std::move(broadcast),
                                    std::move(sendFrame), std::move(connectionQuality))) {}

RoomScreen::~RoomScreen() {
    stop();
}

void RoomScreen::start() {
    state->start();
}

void RoomScreen::stop() {
    state->stop();
}

void RoomScreen::announce() {
    state->enqueue({State::Kind::Announce});
}

void RoomScreen::command(ScreenCommand command) {
    state->enqueue({State::Kind::Command, 0, {}, std::move(command)});
}

void RoomScreen::receive(int via, std::string_view control) {
    state->enqueue({State::Kind::Control, via, std::string(control)});
}

void RoomScreen::receiveFrame(int via, std::string bytes) {
    state->enqueue({State::Kind::Frame, via, std::move(bytes)});
}

} // namespace pearsonal::quic
