#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "ui/window.hpp"
#include "ui/chat_window.hpp"
#include "media/media_foundation.hpp"
#include "ui/emoji.hpp"
#include "voice/audio_gain.hpp"
#include "ui/profile_image.hpp"
#include "chat/chat_attachment.hpp"
#include "chat/mentions.hpp"
#include "media/chat_video.hpp"
#include "chat/file_store.hpp"
#include "ui/push_to_talk.hpp"
#include "quic/mesh_channel.hpp"
#include "quic/ring_messages.hpp"
#include "quic/room_http.hpp"
#include "voice/voice_chat.hpp"
#include "media/screen_capture.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <ole2.h>
#include <shellapi.h>
#include <wincodec.h>
#include <winrt/base.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <atomic>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <thread>
#include <unordered_set>

namespace pearsonal {
namespace {

struct SettingsDialog {
    AppSettings draft;
    std::optional<std::size_t> appearancePreset;
    std::array<char, 121> presetName{};
    bool renamingPreset = false;
    AudioEndpoints devices;
    quic::MicrophoneTest microphoneTest;
    std::string selectedRoom;
    std::string roomToDelete;
    std::unordered_map<std::string, bool> roomChatChanges;
    bool open = false;
    bool appChanged = false;
    const char* saveError = nullptr;
    const char* historyDeleteStatus = nullptr;
    bool detectingKey = false;
    std::array<char, 521> trackerUrl{};
    std::future<std::string> trackerTest;
    std::string testedTracker;
    std::string trackerResult;
    std::array<bool, 256> keyDown{};
};

enum class ChannelAction { Remove, DeleteHistory };

struct ChannelSettingsDialog {
    std::array<char, 4 * quic::maxUsernameCharacters + 1> name{};
    std::string selected;
    std::string pendingRoom;
    std::string pendingChannel;
    ChannelAction pendingAction = ChannelAction::Remove;
    const char* status = nullptr;
};

struct RoomPaneLayout {
    std::optional<float> sidebarShare;
    float widthAtGrab = 0.0f;
};

struct StreamTexture {
    GLuint id = 0;
    std::shared_ptr<const ScreenFrame> frame;
};

struct PictureInPicture {
    GLFWwindow* window = nullptr;
    std::string room;
    std::string source;
    bool preview = false;
};

struct StreamPanel {
    std::vector<ScreenMonitor> monitors;
    int monitor = 0;
    int shareHeight = 0;
    int shareFps = 0;
    int shareBitrateMbps = defaultScreenBitrateMbps;
    bool shareApplication = false;
    bool shareAudio = false;
    std::string requestedStream;
    bool scrollChatToBottom = false;
    bool fullscreen = false;
    bool fullscreenPreview = false;
    bool previewVisible = false;
    bool selectPreview = false;
    bool toggleFullscreen = false;
    bool windowWasMaximized = false;
    bool windowWasFloating = false;
    bool windowWasDecorated = true;
    int windowX = 0, windowY = 0, windowWidth = 0, windowHeight = 0;
    std::string fullscreenRoom;
    std::string fullscreenSource;
    ImVec2 fullscreenMouse{};
    double fullscreenHintUntil = 0.0;
    StreamTexture receivedTexture;
    StreamTexture previewTexture;
    PictureInPicture picture;
};

struct LobbyLogo {
    GLuint texture = 0;
    float aspect = 1.0f;
};

struct AttachmentTexture {
    GLuint id = 0;
    float aspect = 1.0f;
    std::wstring path;
    std::size_t previewStamp = 0;
    int lastUsed = 0;
};

struct ChatSearch {
    std::array<char, 256> query{};
    std::shared_ptr<std::atomic<bool>> cancel{std::make_shared<std::atomic<bool>>(false)};
    std::future<std::vector<ChatSearchResult>> pending;
    std::vector<ChatSearchResult> results;
    bool open = false;
    bool completed = false;
    std::string channel;
    std::optional<RoomMessagePage> context;
    std::optional<std::uint64_t> scrollTo;
    std::optional<std::uint64_t> highlight;
};

struct SoundboardDialog {
    enum class Action { Browse, Add, Rename, Delete };
    Action action = Action::Browse;
    std::array<char, maxSoundNameBytes + 1> name{};
    std::wstring path;
    std::string hash;
    std::string caption;
    std::string gainHash;
    int gainDb = 0;
    bool focusName = false;
};

struct MentionComposer {
    std::vector<std::string> candidates;
    std::optional<std::size_t> start;
    std::string prefix;
    std::string pending;
    std::size_t selected = 0;
    bool scrollToSelection = false;

    void clear() {
        *this = {};
    }
};

struct ChatFrame {
    MentionComposer mentions;
    ImVec2 mentionInputMin{}, mentionInputMax{};
    bool showMentionSuggestions = false;
    bool mentionInputActive = false;
    std::uint64_t lastMentionNotification = 0;
    std::string joinedSoundRoom;
    std::unordered_set<std::string> joinedSoundPeers;
    bool showLobby = false;
    bool lastLobby = true;
    float pageOpacity = 1.0f;
    std::string hoverStream;
    ImVec2 hoverStreamAnchor{};
    double hoverStreamUntil = 0.0;
    StreamTexture hoverStreamTexture;
    std::shared_ptr<const ScreenFrame> previousHoverSnapshot;
    bool updatePromptShown = false;
    ChatWindow::View view;
    double roomCodeFeedbackUntil = 0.0;
    bool roomCodeCopySucceeded = false;
    bool mediaNoticePending = !mediaFoundation();
    ImFont* authorFont = nullptr;
    std::array<char, quic::maxChatMessageBytes + 1> draft{};
    bool focusInput = false;
    bool fileDragHovered = false;
    bool showFilesTab = false;
    bool showChatTab = false;
    SettingsDialog settings;
    ChannelSettingsDialog channelSettings;
    SoundboardDialog soundboard;
    RoomPaneLayout roomPanes;
    StreamPanel stream;
    LobbyLogo lobbyLogo;
    std::uint32_t frameColor = 0;
    AttachmentTexture profileTexture;
    AttachmentTexture profileDraftTexture;

    struct RoomAvatar {
        std::shared_ptr<const std::string> jpeg;
        AttachmentTexture texture;
    };

    std::unordered_map<std::string, RoomAvatar> roomAvatars;
    ChatVideo attachmentVideo;
    ImGuiID videoRow = 0;
    std::string roomWithMedia;
    std::string videoError;
    std::unordered_map<std::string, AttachmentTexture> thumbnails;
    std::optional<ChatAttachment> focusedImage;
    AttachmentTexture focusedImageTexture;
    bool openImageViewer = false;
    std::unordered_map<std::string, std::string> channelDrafts;
    std::unordered_map<std::string, std::vector<std::wstring>> attachmentDrafts;
    std::unordered_map<std::string, std::string> replyDrafts;
    ChatSearch search;
    bool showingLiveChat = false;
    ImDrawListSplitter messageLayers;
};

enum class LobbyEntryType { Contact, SavedRoom };

struct LobbyRemoval {
    LobbyEntryType type;
    std::string id;
    std::string name;
    bool pending = true;
    bool skipConfirmation = false;
};

struct RoomForm {
    std::future<std::map<std::string, int>> roomCountQuery;
    std::map<std::string, int> roomCounts;
    std::chrono::steady_clock::time_point nextRoomCount{};
    std::future<std::string> trackerHealth;
    std::string trackerAddress;
    std::string pendingTrackerAddress;
    std::chrono::steady_clock::time_point nextTrackerHealth{};
    bool trackerReady = false;

    struct ContactOffer {
        ChatWindow::ContactExchange exchange;
        std::string name;
        std::chrono::steady_clock::time_point deadline;
        bool confirmed = false;
        bool sent = false;
    };

    ImFont* titleFont = nullptr;
    std::array<char, 13> code{};
    std::array<char, 4 * quic::maxUsernameCharacters + 1> username{};
    std::array<char, 257> password{};
    std::string suggestedCode;
    std::string passwordRoom;
    std::string editingRoom;
    std::array<char, 241> roomName{};
    const char* roomNameError = nullptr;
    std::vector<SavedContact> contacts;
    quic::ContactCalls contactCalls;
    std::chrono::steady_clock::time_point nextContactSave{};
    std::array<char, 225> contactCode{};
    std::array<char, 4 * quic::maxUsernameCharacters + 1> contactName{};
    std::string editingContact;
    std::string contactError;
    std::string contactFeedback;
    std::string invitingRoom;
    std::string invitationId;
    std::string notifiedInvitationId;
    std::string notifiedContactOfferId;
    std::string invitationLabel;
    int invitationSeconds = 0;
    bool invitationIncoming = false;
    bool invitationAccepting = false;
    float invitationOpacity = 0.0f;
    std::array<char, 225> guestCode{};
    std::string guestError;
    std::string contactRoom;
    std::optional<ContactOffer> offerToSend;
    std::optional<ContactOffer> offerReceived;
    std::string shownOffer;
    std::optional<LobbyRemoval> removal;
    bool usernameLoaded = false;
    bool profileOpen = false;
    bool openProfile = false;
    std::string profileImage;
    ProfileCrop profileCrop;
    const char* profileError = nullptr;
    bool focusPassword = false;
    bool reloadPassword = false;
    bool rememberPassword = false;
    bool rememberPasswordEdited = false;

    ~RoomForm() {
        SecureZeroMemory(password.data(), password.size());
    }
};

ImVec4 surface(0.10f, 0.12f, 0.12f, 1.0f);
ImVec4 accent(0.56f, 0.82f, 0.69f, 1.0f);
ImVec4 primaryHover;
ImVec4 hoverRoomRow;
ImVec4 activeRoomRow;
ImVec4 roomConversation;
ImVec4 roomBorder;

ImVec4 mixColor(ImVec4 first, ImVec4 second, float amount) {
    return ImVec4(first.x + (second.x - first.x) * amount, first.y + (second.y - first.y) * amount,
                  first.z + (second.z - first.z) * amount, first.w + (second.w - first.w) * amount);
}

ImVec4 paletteColor(std::uint32_t color) {
    return ImVec4(((color >> 16) & 255) / 255.0f, ((color >> 8) & 255) / 255.0f, (color & 255) / 255.0f,
                  1.0f);
}

bool editPaletteColor(const char* label, std::uint32_t& color, std::uint32_t defaultColor) {
    ImGui::PushID(label);
    auto value = paletteColor(color);
    const auto& style = ImGui::GetStyle();
    const float resetWidth = ImGui::CalcTextSize("Reset").x + 2 * style.FramePadding.x;
    ImGui::TextUnformatted(label);
    if (ImGui::ColorButton("##Color swatch", value, ImGuiColorEditFlags_NoAlpha))
        ImGui::OpenPopup("Color picker");
    ImGui::SameLine(0, style.ItemInnerSpacing.x);
    ImGui::SetNextItemWidth(
        std::max(1.0f, ImGui::GetContentRegionAvail().x - resetWidth - style.ItemSpacing.x));
    bool changed = ImGui::ColorEdit3("##Color value", &value.x,
                                     ImGuiColorEditFlags_NoSmallPreview | ImGuiColorEditFlags_NoPicker |
                                         ImGuiColorEditFlags_DisplayHex);
    if (ImGui::BeginPopup("Color picker")) {
        ImGui::TextUnformatted(label);
        ImGui::SetNextItemWidth(250.0f);
        changed |= ImGui::ColorPicker3("##Color", &value.x,
                                       ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_NoSidePreview);
        if (ImGui::Button("Done"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (changed) {
        color = (static_cast<std::uint32_t>(value.x * 255 + 0.5f) << 16) |
                (static_cast<std::uint32_t>(value.y * 255 + 0.5f) << 8) |
                static_cast<std::uint32_t>(value.z * 255 + 0.5f);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(color == defaultColor);
    if (ImGui::Button("Reset")) {
        color = defaultColor;
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return changed;
}

/// @brief Updates UI colors from the current application preferences.
void applyPalette(const AppSettings& settings) {
    surface = paletteColor(settings.panelColor);
    accent = paletteColor(settings.accentColor);
    primaryHover = paletteColor(settings.primaryHoverColor);
    hoverRoomRow = paletteColor(settings.rowHoverColor);
    const auto lighter = [](ImVec4 value, float amount) {
        return ImVec4(value.x + (1 - value.x) * amount, value.y + (1 - value.y) * amount,
                      value.z + (1 - value.z) * amount, 1.0f);
    };
    auto* colors = ImGui::GetStyle().Colors;
    colors[ImGuiCol_WindowBg] = paletteColor(settings.backgroundColor);
    colors[ImGuiCol_ChildBg] = colors[ImGuiCol_TitleBgActive] = colors[ImGuiCol_PopupBg] = surface;
    colors[ImGuiCol_Border] = lighter(surface, 0.11f);
    colors[ImGuiCol_ResizeGrip] = mixColor(surface, accent, 0.22f);
    colors[ImGuiCol_ResizeGripHovered] = mixColor(surface, accent, 0.56f);
    colors[ImGuiCol_ResizeGripActive] = accent;
    colors[ImGuiCol_FrameBg] = colors[ImGuiCol_Button] = colors[ImGuiCol_Tab] = lighter(surface, 0.055f);
    colors[ImGuiCol_FrameBgHovered] = colors[ImGuiCol_ButtonHovered] = colors[ImGuiCol_TabHovered] =
        colors[ImGuiCol_HeaderHovered] = paletteColor(settings.controlHoverColor);
    colors[ImGuiCol_FrameBgActive] = colors[ImGuiCol_ButtonActive] = colors[ImGuiCol_TabSelected] =
        lighter(surface, 0.17f);
    colors[ImGuiCol_NavCursor] = colors[ImGuiCol_CheckMark] = colors[ImGuiCol_SliderGrab] =
        colors[ImGuiCol_SliderGrabActive] = colors[ImGuiCol_TabSelectedOverline] = accent;
    colors[ImGuiCol_TextSelectedBg] = ImVec4(accent.x, accent.y, accent.z, 0.35f);
    const float brightness = surface.x * 0.2126f + surface.y * 0.7152f + surface.z * 0.0722f;
    colors[ImGuiCol_Text] =
        brightness >= 0.58f ? ImVec4(0.08f, 0.09f, 0.10f, 1) : ImVec4(0.91f, 0.92f, 0.94f, 1);
    colors[ImGuiCol_TextDisabled] =
        brightness >= 0.58f ? ImVec4(0.28f, 0.30f, 0.32f, 1) : ImVec4(0.64f, 0.67f, 0.71f, 1);
    roomConversation = mixColor(surface, colors[ImGuiCol_Text], 0.032f);
    roomBorder = mixColor(colors[ImGuiCol_Border], accent, 0.12f);
    activeRoomRow = mixColor(surface, accent, 0.18f);
}

constexpr ImVec4 mutedRoomRow(0.26f, 0.17f, 0.18f, 1.0f);
constexpr ImVec4 mutedText(0.95f, 0.64f, 0.59f, 1.0f);
constexpr ImVec4 streamingRow(0.15f, 0.24f, 0.33f, 1.0f);
constexpr ImVec4 streamingText(0.67f, 0.83f, 0.99f, 1.0f);
constexpr ImVec2 roomPanePadding(12, 14);
constexpr ImVec2 roomTabPadding(10, 6);
constexpr float lobbyLabelFontSize = 23.0f;

/// @brief Initializes ImGui spacing, colors, and fonts.
ImFont* applyTheme() {
    auto& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(20, 20);
    style.FramePadding = ImVec2(12, 8);
    style.ItemSpacing = ImVec2(10, 10);
    style.WindowBorderSize = 0;
    style.ChildRounding = 14;
    style.PopupRounding = 12;
    style.FrameRounding = 7;
    style.GrabRounding = 4;
    style.ScrollbarRounding = 6;
    style.ScrollbarSize = 9;
    auto* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.063f, 0.075f, 0.079f, 1.0f);
    colors[ImGuiCol_ChildBg] = surface;
    colors[ImGuiCol_Border] = ImVec4(0.18f, 0.22f, 0.22f, 1.0f);
    colors[ImGuiCol_Text] = ImVec4(0.91f, 0.94f, 0.93f, 1.0f);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.61f, 0.67f, 0.67f, 1.0f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.17f, 0.17f, 1.0f);
    colors[ImGuiCol_Button] = colors[ImGuiCol_FrameBg];
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.23f, 0.23f, 1.0f);
    colors[ImGuiCol_ButtonHovered] = colors[ImGuiCol_FrameBgHovered];
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.23f, 0.28f, 0.27f, 1.0f);
    colors[ImGuiCol_ButtonActive] = colors[ImGuiCol_FrameBgActive];
    colors[ImGuiCol_NavCursor] = accent;
    colors[ImGuiCol_CheckMark] = accent;
    colors[ImGuiCol_SliderGrab] = accent;
    colors[ImGuiCol_SliderGrabActive] = accent;
    colors[ImGuiCol_Tab] = colors[ImGuiCol_FrameBg];
    colors[ImGuiCol_TabHovered] = colors[ImGuiCol_FrameBgHovered];
    colors[ImGuiCol_TabSelected] = colors[ImGuiCol_FrameBgActive];
    colors[ImGuiCol_TabSelectedOverline] = accent;
    colors[ImGuiCol_TitleBgActive] = surface;
    colors[ImGuiCol_PopupBg] = surface;
    colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.02f, 0.03f, 0.03f, 0.72f);
    colors[ImGuiCol_TextSelectedBg] = ImVec4(0.34f, 0.56f, 0.46f, 0.6f);

    char windowsDir[MAX_PATH]{};
    const auto length = GetWindowsDirectoryA(windowsDir, MAX_PATH);
    if (length && length < MAX_PATH) {
        const auto fontsDir = std::string(windowsDir) + "\\Fonts\\";
        const auto fontPath = fontsDir + "segoeui.ttf";
        if (GetFileAttributesA(fontPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            auto* fonts = ImGui::GetIO().Fonts;
            if (fonts->AddFontFromFileTTF(fontPath.c_str(), 17.0f)) {
                const auto emojiPath = fontsDir + "seguiemj.ttf";
                if (GetFileAttributesA(emojiPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    ImFontConfig emoji;
                    emoji.MergeMode = true;
                    fonts->AddFontFromFileTTF(emojiPath.c_str(), 17.0f, &emoji);
                }
                const auto boldPath = fontsDir + "segoeuib.ttf";
                if (GetFileAttributesA(boldPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    return fonts->AddFontFromFileTTF(boldPath.c_str(), 40.0f);
                }
            }
        }
    }
    return nullptr;
}

/// @brief Matches the native title bar to the current palette.
void applyWindowFrame(GLFWwindow* window, std::uint32_t color) {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON))
        return;
    const HWND handle = glfwGetWin32Window(window);
    const BOOL useDarkMode = TRUE;
    DwmSetWindowAttribute(handle, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDarkMode, sizeof(useDarkMode));
    const auto rgb = paletteColor(color);
    const bool light = rgb.x * 0.2126f + rgb.y * 0.7152f + rgb.z * 0.0722f >= 0.58f;
    const COLORREF background = RGB((color >> 16) & 255, (color >> 8) & 255, color & 255);
    const COLORREF text = light ? RGB(22, 24, 24) : RGB(233, 240, 237);
    const COLORREF border = background;
    DwmSetWindowAttribute(handle, DWMWA_CAPTION_COLOR, &background, sizeof(background));
    DwmSetWindowAttribute(handle, DWMWA_TEXT_COLOR, &text, sizeof(text));
    DwmSetWindowAttribute(handle, DWMWA_BORDER_COLOR, &border, sizeof(border));
}

bool primaryButton(const char* label, ImVec2 size) {
    ImGui::PushStyleColor(ImGuiCol_Button, accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, primaryHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          ImVec4(accent.x * 0.87f, accent.y * 0.87f, accent.z * 0.87f, 1.0f));
    const auto& style = ImGui::GetStyle();
    const auto textSize = ImGui::CalcTextSize(label);
    const auto start = ImGui::GetCursorScreenPos();
    const auto buttonSize = ImGui::CalcItemSize(size, textSize.x + 2 * style.FramePadding.x,
                                                textSize.y + 2 * style.FramePadding.y);
    const bool hovered =
        !(ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) &&
        ImGui::IsWindowHovered() &&
        ImGui::IsMouseHoveringRect(start, ImVec2(start.x + buttonSize.x, start.y + buttonSize.y));
    const auto& background = hovered && !ImGui::IsMouseDown(ImGuiMouseButton_Left) ? primaryHover : accent;
    const float brightness = background.x * 0.2126f + background.y * 0.7152f + background.z * 0.0722f;
    ImGui::PushStyleColor(ImGuiCol_Text, brightness >= 0.54f ? ImVec4(0.07f, 0.10f, 0.09f, 1.0f)
                                                             : ImVec4(0.95f, 0.96f, 0.96f, 1.0f));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

/// @brief Copies current preferences into a draft and opens the settings modal.
void openSettings(ChatWindow& chat, SettingsDialog& dialog) {
    chat.setPushToTalkPressed(false);
    dialog.draft = *chat.settings();
    dialog.appearancePreset.reset();
    for (std::size_t i = 0; i < dialog.draft.appearancePresets.size(); ++i) {
        if (dialog.draft.appearancePresets[i].palette.colors() == dialog.draft.colors()) {
            dialog.appearancePreset = i;
            break;
        }
    }
    dialog.presetName.fill('\0');
    dialog.renamingPreset = false;
    dialog.trackerUrl.fill('\0');
    dialog.draft.customTrackerUrl.copy(dialog.trackerUrl.data(), dialog.trackerUrl.size() - 1);
    dialog.trackerResult.clear();
    dialog.testedTracker.clear();
    dialog.open = true;
    dialog.detectingKey = false;
    if (chat.hasRoomForm())
        dialog.devices = listAudioEndpoints();
    dialog.appChanged = false;
    dialog.roomChatChanges.clear();
    dialog.saveError = nullptr;
    dialog.historyDeleteStatus = nullptr;
    ImGui::OpenPopup("Settings");
}

/// @brief Reads the current Windows key state, including swapped mouse buttons.
bool keyHeld(int key) {
    if ((key == VK_LBUTTON || key == VK_RBUTTON) && GetSystemMetrics(SM_SWAPBUTTON)) {
        key = key == VK_LBUTTON ? VK_RBUTTON : VK_LBUTTON;
    }
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

/// @brief Gets the display name for a push-to-talk key or mouse button.
std::string keyName(int key) {
    if (const auto* mouse = pushToTalkMouseBinding(key))
        return mouse->name;
    const UINT scan = MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC_EX);
    const LONG scanParameter = static_cast<LONG>((scan & 0xFF) << 16) | (scan > 0xFF ? 1L << 24 : 0);
    wchar_t text[64]{};
    char name[256]{};
    if (scan && GetKeyNameTextW(scanParameter, text, 64) > 0 &&
        WideCharToMultiByte(CP_UTF8, 0, text, -1, name, sizeof(name), nullptr, nullptr) > 0)
        return name;
    std::snprintf(name, sizeof(name), "Key 0x%02X", static_cast<unsigned int>(key));
    return name;
}

void bindPushToTalk(SettingsDialog& dialog, int key) {
    dialog.appChanged |= dialog.draft.pushToTalkKey != key;
    dialog.draft.pushToTalkKey = key;
    dialog.detectingKey = false;
}

/// @brief Detects the next newly pressed key for a push-to-talk binding.
void pollKeyDetection(SettingsDialog& dialog, bool focused) {
    if (!dialog.open || !dialog.detectingKey)
        return;
    if (!focused) {
        dialog.detectingKey = false;
        return;
    }
    for (int key = VK_BACK; key <= 0xFE; ++key) {
        // Windows also reports the combined modifier keys. Keep the left and right bindings distinct.
        if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU || key == VK_ESCAPE)
            continue;
        const bool held = keyHeld(key);
        if (held && !dialog.keyDown[key]) {
            bindPushToTalk(dialog, key);
            return;
        }
        dialog.keyDown[key] = held;
    }
}

/// @brief Renders the current binding and handles key detection.
void drawPushToTalkBinding(SettingsDialog& dialog) {
    ImGui::BeginDisabled(!dialog.draft.pushToTalk);
    const auto selected = keyName(dialog.draft.pushToTalkKey);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(selected.c_str());
    ImGui::SameLine();
    if (ImGui::Button(dialog.detectingKey ? "Stop detection###detect-binding"
                                          : "Auto detect###detect-binding")) {
        dialog.detectingKey = !dialog.detectingKey;
        if (dialog.detectingKey) {
            for (int key = VK_BACK; key <= 0xFE; ++key)
                dialog.keyDown[key] = keyHeld(key);
        }
    }
    if (dialog.detectingKey) {
        ImGui::TextWrapped("Press a keyboard key or click below with the mouse button you want to bind.");
        ImGui::Button("Click here with the desired mouse button", ImVec2(-FLT_MIN, 0));
        if (ImGui::IsItemHovered()) {
            for (int i = 0; i < static_cast<int>(pushToTalkMouseButtons.size()); ++i) {
                if (ImGui::IsMouseClicked(i)) {
                    bindPushToTalk(dialog, pushToTalkMouseButtons[i].key);
                    break;
                }
            }
        }
        ImGui::TextDisabled("Left, right, middle, Mouse 4 (X1), Mouse 5 (X2)");
    }
    ImGui::EndDisabled();
}

/// @brief Displays available audio endpoints and preserves an unavailable selection.
bool deviceCombo(const char* label, std::string& selected, const std::vector<AudioEndpoint>& devices) {
    const auto selectedDevice = std::find_if(
        devices.begin(), devices.end(), [&](const AudioEndpoint& device) { return device.id == selected; });
    const char* preview = selected.empty()                  ? "Windows default"
                          : selectedDevice == devices.end() ? "Selected device unavailable"
                                                            : selectedDevice->name.c_str();
    ImGui::PushID(label);
    ImGui::TextUnformatted(label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    bool changed = false;
    if (ImGui::BeginCombo("##endpoint", preview)) {
        if (ImGui::Selectable("Windows default", selected.empty()) && !selected.empty()) {
            selected.clear();
            changed = true;
        }
        for (const auto& device : devices) {
            ImGui::PushID(device.id.c_str());
            if (ImGui::Selectable(device.name.c_str(), device.id == selected) && device.id != selected) {
                selected = device.id;
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

/// @brief Draws a compact checkbox with the standard ImGui interaction.
bool compactCheckbox(const char* label, bool& value) {
    ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    const bool changed = ImGui::Checkbox(label, &value);
    ImGui::PopStyleVar(2);
    return changed;
}

void menuSection(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Text, accent);
    ImGui::PushStyleColor(ImGuiCol_Separator, roomBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_SeparatorTextBorderSize, 1.0f);
    ImGui::SeparatorText(label);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

/// @brief Edits local history preferences for a saved room.
void drawLocalRooms(ChatWindow& chat, SettingsDialog& dialog, const std::vector<SavedRoom>& rooms) {
    if (rooms.empty()) {
        ImGui::TextDisabled("Your rooms appear here after you join them.");
        return;
    }

    auto selected = std::find_if(rooms.begin(), rooms.end(),
                                 [&](const SavedRoom& room) { return room.code == dialog.selectedRoom; });
    if (selected == rooms.end())
        selected = rooms.begin();
    const auto roomLabel = [](const SavedRoom& room) {
        const auto code = quic::trackerRoomCode(room.code);
        return room.name.empty() ? code : room.name + " (" + code + ")";
    };
    menuSection("Chat history");
    ImGui::TextUnformatted("Saved room");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##saved-room", roomLabel(*selected).c_str())) {
        for (auto room = rooms.begin(); room != rooms.end(); ++room) {
            ImGui::PushID(room->code.c_str());
            if (ImGui::Selectable(roomLabel(*room).c_str(), room == selected))
                selected = room;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (dialog.selectedRoom != selected->code) {
        dialog.selectedRoom = selected->code;
        dialog.historyDeleteStatus = nullptr;
    }

    const auto pending = dialog.roomChatChanges.find(selected->code);
    bool saveChatHistory =
        pending == dialog.roomChatChanges.end() ? selected->saveChatHistory : pending->second;
    if (compactCheckbox("Save chat history on this device", saveChatHistory)) {
        if (saveChatHistory == selected->saveChatHistory)
            dialog.roomChatChanges.erase(selected->code);
        else
            dialog.roomChatChanges[selected->code] = saveChatHistory;
    }
    ImGui::TextWrapped("Turning this off stops saving new messages. Previously saved messages are kept.");

    menuSection("Delete saved messages");
    if (ImGui::Button("Delete local chat history...")) {
        dialog.roomToDelete = selected->code;
        dialog.historyDeleteStatus = nullptr;
        ImGui::OpenPopup("Delete local chat history?");
    }
    if (ImGui::BeginPopupModal("Delete local chat history?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::Text("Room %s", dialog.roomToDelete.c_str());
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 350.0f);
        ImGui::TextUnformatted(
            "This permanently deletes the saved chat history for this room on this device.");
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Delete history")) {
            dialog.historyDeleteStatus = chat.deleteRoomChatHistory(dialog.roomToDelete)
                                             ? "Local chat history deleted."
                                             : "Could not delete the local chat history.";
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (dialog.historyDeleteStatus)
        ImGui::TextUnformatted(dialog.historyDeleteStatus);
}

/// @brief Opens a modal using the shared settings style.
bool beginSettingsModal(const char* title, bool* open, ImGuiWindowFlags flags = 0) {
    // ImGui uses the title font size for the close button's hit area.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushFont(nullptr, 26.0f);
    const bool visible = ImGui::BeginPopupModal(title, open, flags | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopFont();
    ImGui::PopStyleVar(2);
    return visible;
}

constexpr auto scrollInsideModal = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

/// @brief Keeps a dialog inside the main window when the viewport changes.
void sizeSettingsModal(const char* title, float width, float height, float minWidth = 340,
                       float minHeight = 250) {
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 limit(std::max(1.0f, viewport->WorkSize.x - 32.0f),
                       std::max(1.0f, viewport->WorkSize.y - 32.0f));
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(width, limit.x), std::min(height, limit.y)),
                             ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(minWidth, limit.x), std::min(minHeight, limit.y)),
                                        limit);
    const auto* modal = ImGui::FindWindowByName(title);
    if (modal && modal->WasActive) {
        const ImVec2 size(std::min(modal->SizeFull.x, limit.x), std::min(modal->SizeFull.y, limit.y));
        if (size.x != modal->SizeFull.x || size.y != modal->SizeFull.y)
            ImGui::SetNextWindowSize(size);
        const ImVec2 top(viewport->WorkPos.x + 16.0f, viewport->WorkPos.y + 16.0f);
        const ImVec2 pos(std::clamp(modal->Pos.x, top.x, top.x + limit.x - size.x),
                         std::clamp(modal->Pos.y, top.y, top.y + limit.y - size.y));
        if (pos.x != modal->Pos.x || pos.y != modal->Pos.y)
            ImGui::SetNextWindowPos(pos);
    }
}

float menuButtonWidth(const char* label) {
    return ImGui::CalcTextSize(label).x + 2.0f * ImGui::GetStyle().FramePadding.x;
}

void alignMenuActions(const char* primary, const char* secondary = nullptr) {
    const float width = menuButtonWidth(primary) +
                        (secondary ? menuButtonWidth(secondary) + ImGui::GetStyle().ItemSpacing.x : 0.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
}

/// @brief Arranges settings in columns when space permits and stacks them otherwise.
template <typename Left, typename Right>
void drawMenuColumns(const char* id, float minimumWidth, Left left, Right right) {
    if (ImGui::GetContentRegionAvail().x < minimumWidth) {
        left();
        ImGui::Spacing();
        right();
    } else {
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(12, 4));
        if (ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableNextColumn();
            left();
            ImGui::TableNextColumn();
            right();
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
    }
}

void menuField(const char* label) {
    ImGui::TextUnformatted(label);
    ImGui::SetNextItemWidth(-FLT_MIN);
}

/// @brief Explains how to restore optional Windows media components.
void drawMediaFeatureNotice(bool& pending) {
    constexpr char title[] = "Windows media features";
    if (pending) {
        ImGui::OpenPopup(title);
        pending = false;
    }
    if (!ImGui::IsPopupOpen(title))
        return;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(460, 0), ImGuiCond_Appearing);
    bool open = true;
    if (!beginSettingsModal(title, &open))
        return;
    ImGui::TextWrapped(
        "Windows media components are unavailable. Chat and JPEG screen sharing are still available.");
    ImGui::TextWrapped(
        "On Windows N, add the Media Feature Pack in Optional features, then restart Windows.");
    if (primaryButton("Open Windows settings", ImVec2(0, 0))) {
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"ms-settings:optionalfeatures",
                                                    nullptr, nullptr, SW_SHOWNORMAL)) > 32)
            ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Continue"))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void stopMicrophoneTest(ChatWindow& chat, SettingsDialog& dialog) {
    dialog.microphoneTest.stop();
    chat.setMicrophoneTesting(false);
}

bool gainSlider(const char* label, int& gain) {
    return ImGui::SliderInt(label, &gain, mutedGainDb, maxGainDb, gain == mutedGainDb ? "Silent" : "%+d dB",
                            ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
}

/// @brief Restores audio fields in the settings draft.
void restoreAudioDefaults(SettingsDialog& dialog) {
    const AppSettings defaults;
    auto& settings = dialog.draft;
    settings.microphone = defaults.microphone;
    settings.bypassMicrophoneEffects = defaults.bypassMicrophoneEffects;
    settings.speakers = defaults.speakers;
    settings.microphoneGainDb = defaults.microphoneGainDb;
    settings.playbackGainDb = defaults.playbackGainDb;
    settings.pushToTalk = defaults.pushToTalk;
    settings.pushToTalkKey = defaults.pushToTalkKey;
    settings.noiseReduction = defaults.noiseReduction;
    settings.voiceBitrate = defaults.voiceBitrate;
    settings.voicePacketLoss = defaults.voicePacketLoss;
    settings.automaticVoicePacketLoss = defaults.automaticVoicePacketLoss;
    settings.voiceComplexity = defaults.voiceComplexity;
    settings.voiceDtx = defaults.voiceDtx;
    dialog.detectingKey = false;
    dialog.appChanged = true;
    dialog.saveError = nullptr;
}

/// @brief Restores appearance and application fields in the settings draft.
void restoreAppDefaults(SettingsDialog& dialog) {
    const AppSettings defaults;
    auto& settings = dialog.draft;
    settings.shareGameActivity = defaults.shareGameActivity;
    settings.autoDownloadChatImages = defaults.autoDownloadChatImages;
    settings.autoDownloadImageLimitMb = defaults.autoDownloadImageLimitMb;
    settings.confirmLobbyRemoval = defaults.confirmLobbyRemoval;
    dialog.appChanged = true;
    dialog.saveError = nullptr;
}

void restoreAppearanceDefaults(SettingsDialog& dialog) {
    static_cast<AppPalette&>(dialog.draft) = AppPalette{};
    dialog.draft.textSize = AppSettings{}.textSize;
    dialog.appearancePreset.reset();
    dialog.renamingPreset = false;
    dialog.presetName.fill('\0');
    dialog.appChanged = true;
}

enum class NotificationTone { Mention, Invitation, RoomJoin };

void playNotificationSound(NotificationTone tone, int volume, bool preview = false);

void restoreNotificationDefaults(SettingsDialog& dialog) {
    dialog.draft.mentionSound = {};
    dialog.draft.invitationSound = {};
    dialog.draft.joinSound = {};
    dialog.appChanged = true;
}

void drawNotificationSettings(SettingsDialog& dialog) {
    const auto drawSound = [&](const char* title, NotificationTone tone, NotificationSoundSettings& sound) {
        ImGui::PushID(title);
        menuSection(title);
        dialog.appChanged |= compactCheckbox("Active", sound.enabled);
        menuField("Volume");
        dialog.appChanged |=
            ImGui::SliderInt("##volume", &sound.volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
        ImGui::BeginDisabled(sound.volume == 0);
        if (ImGui::Button("Play sound"))
            playNotificationSound(tone, sound.volume, true);
        ImGui::EndDisabled();
        ImGui::PopID();
    };
    drawSound("Mentions", NotificationTone::Mention, dialog.draft.mentionSound);
    drawSound("Invitations", NotificationTone::Invitation, dialog.draft.invitationSound);
    drawSound("Room joins", NotificationTone::RoomJoin, dialog.draft.joinSound);
}

void drawAppearancePresets(SettingsDialog& dialog) {
    auto& settings = dialog.draft;
    auto& presets = settings.appearancePresets;
    auto& selected = dialog.appearancePreset;
    auto& renaming = dialog.renamingPreset;
    menuSection("Color presets");
    const auto select = [&](std::optional<std::size_t> index, const AppPalette& palette) {
        selected = index;
        static_cast<AppPalette&>(settings) = palette;
        renaming = false;
        dialog.presetName.fill('\0');
        dialog.appChanged = true;
    };
    const char* preview = selected                                     ? presets[*selected].name.c_str()
                          : settings.colors() == AppPalette{}.colors() ? "Default"
                                                                       : "Current colors";
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##palette-preset", preview)) {
        if (ImGui::Selectable("Default", !selected && settings.colors() == AppPalette{}.colors()))
            select(std::nullopt, AppPalette{});
        for (std::size_t i = 0; i < presets.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const auto label = presets[i].name + "###saved-preset";
            if (ImGui::Selectable(label.c_str(), selected == i))
                select(i, presets[i].palette);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }

    ImGui::BeginDisabled(!selected);
    if (ImGui::Button("Rename")) {
        dialog.presetName.fill('\0');
        presets[*selected].name.copy(dialog.presetName.data(), dialog.presetName.size() - 1);
        renaming = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete")) {
        presets.erase(presets.begin() + *selected);
        selected.reset();
        renaming = false;
        dialog.presetName.fill('\0');
        dialog.appChanged = true;
    }
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool submit = ImGui::InputTextWithHint("##preset-name", renaming ? "New name" : "Preset name",
                                                 dialog.presetName.data(), dialog.presetName.size(),
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string_view name(dialog.presetName.data());
    const bool available =
        quic::validUsername(name) && name != "Default" &&
        std::none_of(presets.begin(), presets.end(), [&](const auto& preset) { return preset.name == name; });
    ImGui::BeginDisabled(!available);
    if ((ImGui::Button(renaming ? "Save name" : "Save current colors") || submit) && available) {
        if (renaming) {
            presets[*selected].name = name;
        } else {
            presets.push_back({std::string(name), settings});
            selected = presets.size() - 1;
        }
        renaming = false;
        dialog.presetName.fill('\0');
        dialog.appChanged = true;
    }
    ImGui::EndDisabled();
    if (renaming) {
        ImGui::SameLine();
        if (ImGui::Button("Cancel rename")) {
            renaming = false;
            dialog.presetName.fill('\0');
        }
    }
    if (!available && !name.empty() && dialog.presetName.front())
        ImGui::TextDisabled("Use a unique name with up to 30 characters.");
}

void drawAppearanceSettings(SettingsDialog& dialog) {
    auto& s = dialog.draft;
    const AppPalette defaults;
    drawMenuColumns(
        "Appearance layout", 680,
        [&] {
            drawAppearancePresets(dialog);
            menuSection("Text");
            dialog.appChanged |=
                ImGui::SliderInt("Text size", &s.textSize, 14, 22, "%d px", ImGuiSliderFlags_AlwaysClamp);
            ImGui::PushFont(nullptr, static_cast<float>(s.textSize) / ImGui::GetStyle().FontScaleMain);
            ImGui::TextUnformatted("<Sam> See you in the chat");
            ImGui::PopFont();
        },
        [&] {
            menuSection("Colors");
            dialog.appChanged |= editPaletteColor("Background", s.backgroundColor, defaults.backgroundColor);
            dialog.appChanged |= editPaletteColor("Panels", s.panelColor, defaults.panelColor);
            dialog.appChanged |= editPaletteColor("Accent", s.accentColor, defaults.accentColor);
            menuSection("Hover colors");
            dialog.appChanged |=
                editPaletteColor("Controls", s.controlHoverColor, defaults.controlHoverColor);
            dialog.appChanged |=
                editPaletteColor("Primary buttons", s.primaryHoverColor, defaults.primaryHoverColor);
            dialog.appChanged |=
                editPaletteColor("Lists and channels", s.rowHoverColor, defaults.rowHoverColor);
        });
}

/// @brief Resets local chat-history preferences in the dialog draft.
void restoreLocalRoomDefaults(SettingsDialog& dialog, const LobbyHistory& history) {
    dialog.roomChatChanges.clear();
    const bool saveHistory = SavedRoom{}.saveChatHistory;
    for (const auto& room : history.rooms) {
        if (room.saveChatHistory != saveHistory)
            dialog.roomChatChanges.emplace(room.code, saveHistory);
    }
    dialog.saveError = nullptr;
}

/// @brief Draws a dBFS meter for one stage of microphone processing.
void drawMicrophoneMeter(const char* label, float db) {
    char level[24]{};
    if (db <= -60.0f)
        std::snprintf(level, sizeof(level), "-60 dBFS");
    else
        std::snprintf(level, sizeof(level), "%.0f dBFS", db);
    const auto width = ImGui::GetContentRegionAvail().x;
    const auto left = ImGui::GetCursorPosX();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(std::max(left + ImGui::CalcTextSize(label).x + ImGui::GetStyle().ItemSpacing.x,
                             left + width - ImGui::CalcTextSize(level).x));
    ImGui::TextDisabled("%s", level);

    constexpr float height = 8.0f;
    const auto start = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, height));
    auto* draw = ImGui::GetWindowDrawList();
    const auto xAt = [&](float value) {
        return start.x + width * std::clamp((value + 60.0f) / 60.0f, 0.0f, 1.0f);
    };
    const auto bottom = start.y + height;
    draw->AddRectFilled(start, ImVec2(start.x + width, bottom), ImGui::GetColorU32(ImGuiCol_FrameBg), 3.0f);
    if (db > -60.0f)
        draw->AddRectFilled(start, ImVec2(xAt(db), bottom), ImGui::GetColorU32(accent), 3.0f);
    if (db > -12.0f) {
        draw->AddRectFilled(ImVec2(xAt(-12.0f), start.y), ImVec2(xAt(db), bottom),
                            ImGui::GetColorU32(ImVec4(0.94f, 0.69f, 0.42f, 1.0f)));
    }
    if (db > -3.0f) {
        draw->AddRectFilled(ImVec2(xAt(-3.0f), start.y), ImVec2(xAt(db), bottom),
                            ImGui::GetColorU32(mutedText));
    }
    for (const float mark : {-36.0f, -24.0f, -12.0f, -3.0f}) {
        const auto x = xAt(mark);
        draw->AddLine(ImVec2(x, start.y), ImVec2(x, bottom), ImGui::GetColorU32(ImGuiCol_WindowBg));
    }
}

/// @brief Controls local audio monitoring and displays its readings.
void drawMicrophoneTest(ChatWindow& chat, SettingsDialog& dialog) {
    using TestState = quic::MicrophoneTest::State;
    const auto reading = dialog.microphoneTest.reading();
    const bool running = reading.state == TestState::Starting || reading.state == TestState::Listening;
    if (!running)
        chat.setMicrophoneTesting(false);
    if (primaryButton(running ? "Stop microphone test" : "Test microphone", ImVec2(0, 0))) {
        if (running) {
            stopMicrophoneTest(chat, dialog);
        } else {
            chat.setMicrophoneTesting(true);
            dialog.microphoneTest.start(dialog.draft);
        }
    }
    if (reading.state == TestState::Starting)
        ImGui::TextDisabled("Opening microphone...");
    if (reading.state == TestState::Unavailable)
        ImGui::TextWrapped("The selected microphone is unavailable.");
    if (reading.state == TestState::OutputUnavailable)
        ImGui::TextWrapped("The selected audio output is unavailable.");
    if (reading.state == TestState::Listening) {
        using InputMode = quic::MicrophoneTest::InputMode;
        if (reading.inputMode == InputMode::Direct)
            ImGui::TextDisabled("Direct microphone input active");
        else if (reading.inputMode == InputMode::Fallback) {
            ImGui::TextWrapped("Direct capture unavailable. Using standard microphone capture.");
        } else
            ImGui::TextDisabled("Standard microphone capture");
        drawMicrophoneMeter("Microphone", reading.inputDb);
        drawMicrophoneMeter("Processed", reading.processedDb);
        if (reading.clipping)
            ImGui::TextColored(mutedText, "Clipping detected");
        else
            ImGui::TextDisabled("No clipping");
        ImGui::TextWrapped("Speak to hear yourself. Room transmission is paused.");
        if (dialog.draft.playbackGainDb == mutedGainDb)
            ImGui::TextDisabled("Playback volume is set to Silent.");
    }
}

void restoreConnectionDefaults(SettingsDialog& dialog) {
    dialog.draft.customTrackerUrl.clear();
    dialog.trackerUrl.fill('\0');
    dialog.testedTracker.clear();
    dialog.trackerResult.clear();
    dialog.appChanged = true;
}

void drawConnectionSettings(SettingsDialog& dialog) {
    auto& settings = dialog.draft;
    menuSection("Room tracker");
    ImGui::TextWrapped("Enter the HTTPS address of the tracker you want to use for rooms.");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##tracker-url", "https://your-tracker.example", dialog.trackerUrl.data(),
                                 dialog.trackerUrl.size())) {
        settings.customTrackerUrl = dialog.trackerUrl.data();
        dialog.appChanged = true;
    }
    const auto tracker = quic::Tracker::fromSettings(settings);
    const auto& selected = settings.customTrackerUrl;
    if (dialog.trackerTest.valid() &&
        dialog.trackerTest.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        dialog.trackerResult = dialog.trackerTest.get();
    ImGui::BeginDisabled(!tracker || dialog.trackerTest.valid());
    if (ImGui::Button("Test connection") && tracker) {
        dialog.testedTracker = selected;
        dialog.trackerResult.clear();
        dialog.trackerTest =
            std::async(std::launch::async, [endpoint = *tracker] { return endpoint.test(); });
    }
    ImGui::EndDisabled();
    if (dialog.testedTracker == selected) {
        if (dialog.trackerTest.valid())
            ImGui::TextDisabled("Testing tracker...");
        else if (!dialog.trackerResult.empty())
            ImGui::TextWrapped("%s", dialog.trackerResult.c_str());
    }
    if (!tracker)
        ImGui::TextDisabled("Enter an HTTPS tracker address without a path.");
    ImGui::Spacing();
    ImGui::TextWrapped("Tracker changes apply when you next create or join a room.");
}

/// @brief Renders the settings tabs and applies the draft on request.
void drawSettingsDialog(ChatWindow& chat, SettingsDialog& dialog, const LobbyHistory& history) {
    if (!dialog.open)
        return;
    const auto& style = ImGui::GetStyle();
    const float footerWidth = menuButtonWidth("Restore all") + menuButtonWidth("Cancel") +
                              menuButtonWidth("Apply") + 2 * style.ItemSpacing.x + 2 * style.WindowPadding.x;
    sizeSettingsModal("Settings", 800, 700, std::max(400.0f, footerWidth), 320);
    const bool visible = beginSettingsModal("Settings", &dialog.open, scrollInsideModal);
    if (!visible) {
        if (!dialog.open)
            stopMicrophoneTest(chat, dialog);
        return;
    }
    auto& settings = dialog.draft;
    bool audioTab = false;
    const float footerHeight = ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y;
    if (ImGui::BeginTabBar("Settings tabs", ImGuiTabBarFlags_FittingPolicyShrink)) {
        const auto tab = [&](const char* label, auto drawPage, auto resetPage) {
            if (!ImGui::BeginTabItem(label))
                return false;
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, 7.0f));
            if (ImGui::BeginChild("Settings page", ImVec2(0, -footerHeight))) {
                drawPage();
                ImGui::Separator();
                if (ImGui::Button("Restore to default"))
                    resetPage();
                if (dialog.saveError)
                    ImGui::TextWrapped("%s", dialog.saveError);
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::EndTabItem();
            return true;
        };
        if (chat.hasRoomForm()) {
            audioTab = tab(
                "Audio",
                [&] {
                    menuSection("Microphone test");
                    drawMicrophoneTest(chat, dialog);
                    drawMenuColumns(
                        "Audio layout", 680,
                        [&] {
                            menuSection("Microphone");
                            dialog.appChanged |=
                                deviceCombo("Input device", settings.microphone, dialog.devices.microphones);
                            dialog.appChanged |=
                                compactCheckbox("Direct microphone input", settings.bypassMicrophoneEffects);
                            ImGui::SetItemTooltip(
                                "Bypass Windows microphone effects when supported. Effects built into your device may still apply.");
                            menuField("Microphone level");
                            dialog.appChanged |= gainSlider("##microphone-level", settings.microphoneGainDb);
                            menuField("Noise reduction");
                            dialog.appChanged |=
                                ImGui::SliderInt("##noise-reduction", &settings.noiseReduction, 0, 100,
                                                 "%d%%", ImGuiSliderFlags_AlwaysClamp);
                            ImGui::SetItemTooltip("RNNoise strength. 0%% bypasses noise reduction.");
                            menuSection("Playback");
                            dialog.appChanged |=
                                deviceCombo("Output device", settings.speakers, dialog.devices.speakers);
                            menuField("Playback volume");
                            dialog.appChanged |= gainSlider("##playback-volume", settings.playbackGainDb);
                            ImGui::SetItemTooltip(
                                "0 dB leaves the level unchanged. The lowest setting is silent.");
                            if (ImGui::Button("Refresh devices"))
                                dialog.devices = listAudioEndpoints();
                        },
                        [&] {
                            menuSection("Voice controls");
                            menuField("Voice mode");
                            int inputMode = settings.pushToTalk ? 1 : 0;
                            if (ImGui::Combo("##voice-mode", &inputMode, "Open microphone\0Push to talk\0")) {
                                settings.pushToTalk = inputMode == 1;
                                dialog.detectingKey = false;
                                dialog.appChanged = true;
                            }
                            if (settings.pushToTalk)
                                drawPushToTalkBinding(dialog);
                            menuSection("Voice quality");
                            menuField("Voice bitrate");
                            dialog.appChanged |=
                                ImGui::SliderInt("##voice-bitrate", &settings.voiceBitrate, 16, 64, "%d kbps",
                                                 ImGuiSliderFlags_AlwaysClamp);
                            menuField("Encoder complexity");
                            dialog.appChanged |=
                                ImGui::SliderInt("##encoder-complexity", &settings.voiceComplexity, 0, 10,
                                                 "%d", ImGuiSliderFlags_AlwaysClamp);
                            ImGui::SetItemTooltip(
                                "Higher values give the encoder more processing time to improve speech quality.");
                            dialog.appChanged |=
                                compactCheckbox("Silence suppression (DTX)", settings.voiceDtx);
                            ImGui::SetItemTooltip("Reduces the data rate during pauses in speech.");
                            menuSection("Packet loss");
                            dialog.appChanged |= compactCheckbox("Automatic packet loss protection",
                                                                 settings.automaticVoicePacketLoss);
                            ImGui::SetItemTooltip(
                                "Adapts Opus repair data to the loss measured on your active voice connections.");
                            ImGui::BeginDisabled(settings.automaticVoicePacketLoss);
                            menuField("Expected packet loss");
                            dialog.appChanged |=
                                ImGui::SliderInt("##expected-loss", &settings.voicePacketLoss, 0, 20, "%d%%",
                                                 ImGuiSliderFlags_AlwaysClamp);
                            ImGui::SetItemTooltip(
                                "Adds repair data to outgoing voice. 0%% disables protection.");
                            ImGui::EndDisabled();
                        });
                },
                [&] { restoreAudioDefaults(dialog); });
        }
        tab(
            "Appearance", [&] { drawAppearanceSettings(dialog); },
            [&] { restoreAppearanceDefaults(dialog); });
        tab(
            "App",
            [&] {
                drawMenuColumns(
                    "App layout", 680,
                    [&] {
                        if (!chat.hasRoomForm())
                            return;
                        menuSection("Chat images");
                        dialog.appChanged |= compactCheckbox("Automatically download chat images",
                                                             settings.autoDownloadChatImages);
                        ImGui::BeginDisabled(!settings.autoDownloadChatImages);
                        menuField("Maximum image size");
                        dialog.appChanged |=
                            ImGui::SliderInt("##image-limit", &settings.autoDownloadImageLimitMb, 1, 100,
                                             "%d MB", ImGuiSliderFlags_AlwaysClamp);
                        ImGui::EndDisabled();
                    },
                    [&] {
                        if (!chat.hasRoomForm())
                            return;
                        menuSection("Activity");
                        dialog.appChanged |=
                            compactCheckbox("Share game activity", settings.shareGameActivity);
                        menuSection("Start screen");
                        dialog.appChanged |= compactCheckbox("Confirm removal", settings.confirmLobbyRemoval);
                        ImGui::SetItemTooltip(
                            "Ask before removing contacts or saved rooms from this device.");
                    });
            },
            [&] { restoreAppDefaults(dialog); });
        if (chat.hasRoomForm()) {
            tab(
                "Notifications", [&] { drawNotificationSettings(dialog); },
                [&] { restoreNotificationDefaults(dialog); });
            tab(
                "Connections", [&] { drawConnectionSettings(dialog); },
                [&] { restoreConnectionDefaults(dialog); });
            tab(
                "Local rooms", [&] { drawLocalRooms(chat, dialog, history.rooms); },
                [&] { restoreLocalRoomDefaults(dialog, history); });
        }
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    if (ImGui::Button("Restore all")) {
        restoreAudioDefaults(dialog);
        restoreAppDefaults(dialog);
        restoreAppearanceDefaults(dialog);
        restoreNotificationDefaults(dialog);
        restoreConnectionDefaults(dialog);
        restoreLocalRoomDefaults(dialog, history);
    }
    ImGui::SameLine();
    alignMenuActions("Apply", "Cancel");
    if (ImGui::Button("Cancel")) {
        dialog.open = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!dialog.appChanged && dialog.roomChatChanges.empty());
    if (primaryButton("Apply", ImVec2(0, 0))) {
        if (settings.customTrackerUrl.find_first_not_of(" \t") != std::string::npos &&
            !quic::Tracker::fromSettings(settings)) {
            dialog.saveError = "Enter a valid HTTPS tracker URL.";
        } else if (dialog.appChanged && !chat.applySettings(settings)) {
            dialog.saveError = "Could not save your app settings.";
        } else if (!chat.applyRoomChatSettings(dialog.roomChatChanges)) {
            dialog.appChanged = false;
            dialog.saveError = "Could not save your local room settings.";
        } else {
            dialog.appChanged = false;
            dialog.roomChatChanges.clear();
            dialog.saveError = nullptr;
        }
    }
    ImGui::EndDisabled();
    if (dialog.saveError)
        ImGui::SetItemTooltip("%s", dialog.saveError);
    if (audioTab)
        dialog.microphoneTest.update(settings);
    ImGui::EndPopup();
    if (!audioTab || !dialog.open)
        stopMicrophoneTest(chat, dialog);
}

void statusLine(const std::string& status, float width = 0.0f, ImGuiCol color = ImGuiCol_TextDisabled) {
    if (width <= 0.0f)
        width = ImGui::GetContentRegionAvail().x;
    const auto start = ImGui::GetCursorScreenPos();
    const auto height = ImGui::GetTextLineHeight();
    ImGui::Dummy(ImVec2(width, height));
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(start, ImVec2(start.x + width, start.y + height), true);
    draw->AddText(start, ImGui::GetColorU32(color), status.c_str());
    draw->PopClipRect();
    if (ImGui::CalcTextSize(status.c_str()).x > width && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", status.c_str());
    }
}

void drawLobbyLabel(const char* label) {
    ImGui::PushFont(nullptr, lobbyLabelFontSize);
    ImGui::TextUnformatted(label);
    ImGui::PopFont();
}

void drawProfileAvatar(AttachmentTexture& texture, const std::string& path, float size, ProfileCrop crop,
                       ProfileCrop* editable = nullptr);

/// @brief Renders the local username and profile picture on the start screen.
void drawLobbyIdentity(ChatWindow& chat, const ChatWindow::View& view, RoomForm& form,
                       AttachmentTexture& avatar) {
    const auto preferences = chat.settings();
    if (!form.usernameLoaded) {
        const auto& username =
            preferences->profileName.empty() ? view.history.username : preferences->profileName;
        std::copy(username.begin(), username.end(), form.username.begin());
        form.usernameLoaded = true;
    }
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 6.0f);
    ImGui::BeginDisabled(!view.ready || view.joining);
    drawProfileAvatar(avatar, preferences->profileImage, ImGui::GetFrameHeight(), preferences->profileCrop);
    ImGui::SameLine();
    if (ImGui::Button("Edit profile picture")) {
        form.profileImage = preferences->profileImage;
        form.profileCrop = preferences->profileCrop;
        form.profileError = nullptr;
        form.openProfile = true;
    }
    drawLobbyLabel("Username");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##username", form.username.data(), form.username.size());
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        std::string name = form.username.data();
        const auto first = name.find_first_not_of(" \t\r");
        if (first != std::string::npos)
            name = name.substr(first, name.find_last_not_of(" \t\r") - first + 1);
        if (quic::validUsername(name) && name != preferences->profileName) {
            auto updated = *preferences;
            updated.profileName = std::move(name);
            if (!chat.applySettings(std::move(updated)))
                chat.setLobbyStatus("Could not save your username locally.");
        }
    }
    ImGui::EndDisabled();
    ImGui::PopStyleVar();
}

/// @brief Checks the configured tracker without blocking the lobby.
void updateLobbyTracker(RoomForm& form, const std::string& address,
                        const std::optional<quic::Tracker>& tracker) {
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    if (form.trackerAddress != address) {
        form.trackerAddress = address;
        form.trackerReady = false;
        form.nextTrackerHealth = {};
    }
    if (form.trackerHealth.valid() && form.trackerHealth.wait_for(0s) == std::future_status::ready) {
        auto result = form.trackerHealth.get();
        if (form.pendingTrackerAddress == address) {
            form.trackerReady = result == quic::Tracker::readyMessage;
            form.nextTrackerHealth = now + (form.trackerReady ? 15s : 5s);
        }
    }
    if (tracker && !form.trackerHealth.valid() && now >= form.nextTrackerHealth) {
        form.pendingTrackerAddress = address;
        form.trackerHealth = std::async(std::launch::async, [endpoint = *tracker] { return endpoint.test(); });
    }
}

/// @brief Handles room creation, joining, and saved-password entry.
void drawRoomForm(ChatWindow& chat, const ChatWindow::View& view, RoomForm& form) {
    if (view.context.empty() && form.suggestedCode != view.roomCode) {
        form.suggestedCode = view.roomCode;
        if (view.roomCode.size() == 12) {
            std::copy(view.roomCode.begin(), view.roomCode.end(), form.code.begin());
            form.code[view.roomCode.size()] = '\0';
        }
    }
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 6.0f);
    ImGui::BeginDisabled(!view.ready || view.joining);
    drawLobbyLabel("Room code");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##Room code", "Leave blank to create a room", form.code.data(),
                             form.code.size(),
                             ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase);
    const auto settings = chat.settings();
    const auto tracker = quic::Tracker::fromSettings(*settings);
    updateLobbyTracker(form, settings->customTrackerUrl, tracker);
    const auto code = tracker ? tracker->roomKey(form.code.data()) : std::string{};
    const bool savedPassword =
        std::any_of(view.history.rooms.begin(), view.history.rooms.end(), [&](const SavedRoom& room) {
            return room.code == code && !room.protectedPassword.empty();
        });
    if (form.passwordRoom != code || form.reloadPassword) {
        SecureZeroMemory(form.password.data(), form.password.size());
        form.passwordRoom = code;
        if (!form.rememberPasswordEdited)
            form.rememberPassword = savedPassword;
        if (savedPassword) {
            std::string password;
            if (readRoomPassword(code, password))
                std::copy(password.begin(), password.end(), form.password.begin());
            SecureZeroMemory(password.data(), password.size());
        }
        form.reloadPassword = false;
    }
    drawLobbyLabel("Password");
    if (form.focusPassword) {
        ImGui::SetKeyboardFocusHere();
        form.focusPassword = false;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool enter = ImGui::InputTextWithHint(
        "##Password", savedPassword && form.rememberPassword ? "Saved password" : "", form.password.data(),
        form.password.size(), ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 9.0f);
    if (compactCheckbox("Remember password", form.rememberPassword))
        form.rememberPasswordEdited = true;
    ImGui::PushFont(form.titleFont, lobbyLabelFontSize);
    const auto footerHeight = ImGui::GetFrameHeightWithSpacing();
    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY() + 6.0f, ImGui::GetWindowContentRegionMax().y -
                                                                     footerHeight - ImGui::GetFontSize()));
    const bool canSubmit = tracker && form.trackerReady && form.username.front();
    ImGui::BeginDisabled(!canSubmit);
    const bool clicked = primaryButton(form.code.front() ? "Join room" : "Create room", ImVec2(-FLT_MIN, 0));
    ImGui::EndDisabled();
    ImGui::PopFont();
    ImGui::EndDisabled();
    if (canSubmit && view.ready && !view.joining && (clicked || enter)) {
        if (chat.submitRoom(
                {form.code.data(), form.username.data(), form.password.data(), form.rememberPassword})) {
            SecureZeroMemory(form.password.data(), form.password.size());
            form.rememberPasswordEdited = false;
        }
    }
    if (!tracker)
        statusLine("Set a tracker in Settings > Connections.", 0.0f, ImGuiCol_Text);
    else if (!form.trackerReady)
        statusLine(form.trackerHealth.valid() ? "Checking tracker..." : "Tracker unavailable. Retrying...",
                   0.0f, ImGuiCol_Text);
    else
        statusLine(view.lobbyStatus.empty() ? "Tracker ready" : view.lobbyStatus);
    ImGui::PopStyleVar();
}

enum class LobbyEntryAction { None, Rename, Remove };

constexpr float lobbyEntryActionGap = 2.0f;
constexpr float lobbyEntryActionWidth = 26.0f;

struct LobbyEntryRow {
    ImVec2 min;
    ImVec2 max;
    float mainWidth;
    bool showActions;
};

/// @brief Reserves space for row actions while the entry is hovered or focused.
LobbyEntryRow lobbyEntryRow(const char* itemId, float height) {
    const auto min = ImGui::GetCursorScreenPos();
    const auto width = ImGui::GetContentRegionAvail().x;
    const ImVec2 max(min.x + width, min.y + height);
    const auto& context = *ImGui::GetCurrentContext();
    const bool focused = context.NavCursorVisible && (context.NavId == ImGui::GetID(itemId) ||
                                                      context.NavId == ImGui::GetID("##rename-entry") ||
                                                      context.NavId == ImGui::GetID("##remove-entry"));
    const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                         ImGui::IsMouseHoveringRect(min, max);
    const bool showActions = focused || hovered;
    const float actionSpace = showActions ? 2 * (lobbyEntryActionWidth + lobbyEntryActionGap) : 0.0f;
    return {min, max, std::max(1.0f, width - actionSpace), showActions};
}

constexpr ImVec4 connectedGreen(0.52f, 0.72f, 0.61f, 1.0f);

bool lobbyEntryButton(const char* id, const LobbyEntryRow& row, bool selected, bool connected = false) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0, 0, 0, 0));
    const bool clicked = ImGui::Button(id, ImVec2(row.mainWidth, row.max.y - row.min.y));
    ImGui::PopStyleColor(3);
    const auto background = selected ? activeRoomRow
                                     : ImGui::GetStyleColorVec4(ImGui::IsItemActive() ? ImGuiCol_ButtonActive
                                                                : row.showActions     ? ImGuiCol_ButtonHovered
                                                                                      : ImGuiCol_Button);
    const auto outline = connected ? connectedGreen
                         : ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible ? accent
                         : selected ? mixColor(roomBorder, accent, 0.6f)
                                    : roomBorder;
    auto* draw = ImGui::GetWindowDrawList();
    const auto rounding = ImGui::GetStyle().FrameRounding;
    draw->AddRectFilled(row.min, row.max, ImGui::GetColorU32(background), rounding);
    draw->AddRect(row.min, row.max, ImGui::GetColorU32(outline), rounding, 0, connected ? 1.5f : 1.0f);
    return clicked;
}

/// @brief Draws a rename or removal icon with a matching hit area.
bool lobbyEntryActionButton(const char* id, const char* tooltip, float rowHeight, bool remove) {
    ImGui::SameLine(0, lobbyEntryActionGap);
    const bool clicked =
        ImGui::InvisibleButton(id, ImVec2(lobbyEntryActionWidth, rowHeight), ImGuiButtonFlags_EnableNav);
    const auto min = ImGui::GetItemRectMin();
    const auto max = ImGui::GetItemRectMax();
    const ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
    auto* draw = ImGui::GetWindowDrawList();
    const bool hovered = ImGui::IsItemHovered();
    if (remove || hovered) {
        const auto color = remove ? mixColor(mutedRoomRow, mutedText, hovered ? 0.2f : 0.06f)
                                  : ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
        draw->AddRectFilled(ImVec2(center.x - 11, center.y - 11), ImVec2(center.x + 11, center.y + 11),
                            ImGui::GetColorU32(color), 5.0f);
    }
    const auto ink = remove ? ImGui::GetColorU32(mutedText) : ImGui::GetColorU32(ImGuiCol_Text);
    if (remove) {
        draw->AddLine(ImVec2(center.x - 5, center.y - 4), ImVec2(center.x + 5, center.y - 4), ink, 1.3f);
        draw->AddLine(ImVec2(center.x - 2, center.y - 6), ImVec2(center.x + 2, center.y - 6), ink, 1.3f);
        draw->AddRect(ImVec2(center.x - 3.5f, center.y - 2), ImVec2(center.x + 3.5f, center.y + 5), ink,
                      1.0f);
    } else {
        draw->AddLine(ImVec2(center.x - 3, center.y + 3), ImVec2(center.x + 4, center.y - 4), ink, 2.4f);
        draw->AddTriangleFilled(ImVec2(center.x - 5, center.y + 5), ImVec2(center.x - 4, center.y + 1),
                                ImVec2(center.x - 1, center.y + 4), ink);
    }
    ImGui::SetItemTooltip("%s", tooltip);
    return clicked;
}

/// @brief Returns the edit action selected on a visible list entry.
LobbyEntryAction drawLobbyEntryActions(const LobbyEntryRow& row) {
    if (!row.showActions)
        return LobbyEntryAction::None;
    const float height = row.max.y - row.min.y;
    const bool rename = lobbyEntryActionButton("##rename-entry", "Rename", height, false);
    const bool remove = lobbyEntryActionButton("##remove-entry", "Remove", height, true);
    return remove ? LobbyEntryAction::Remove : rename ? LobbyEntryAction::Rename : LobbyEntryAction::None;
}

std::string fitLabel(const std::string& text, float width);

/// @brief Edits the local name of a saved room.
void drawRenameRoomDialog(ChatWindow& chat, RoomForm& form) {
    constexpr char title[] = "Rename room";
    if (!ImGui::IsPopupOpen(title))
        return;
    ImGui::SetNextWindowSize(ImVec2(390, 0), ImGuiCond_Appearing);
    bool open = true;
    if (!beginSettingsModal(title, &open))
        return;
    menuField("Name on this device");
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool enter =
        ImGui::InputTextWithHint("##room-name", "Local name", form.roomName.data(), form.roomName.size(),
                                 ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (form.roomNameError)
        ImGui::TextWrapped("%s", form.roomNameError);
    ImGui::Separator();
    alignMenuActions("Save", "Cancel");
    if (ImGui::Button("Cancel"))
        ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (primaryButton("Save", ImVec2(0, 0)) || enter) {
        if (chat.editSavedRoom(form.editingRoom, form.roomName.data()))
            ImGui::CloseCurrentPopup();
        else
            form.roomNameError = "Could not save your room list.";
    }
    ImGui::EndPopup();
}

void updateRoomCounts(ChatWindow& chat, const ChatWindow::View& view, RoomForm& form) {
    if (form.roomCountQuery.valid()) {
        if (form.roomCountQuery.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            form.roomCounts = form.roomCountQuery.get();
        else
            return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < form.nextRoomCount)
        return;
    const auto tracker = quic::Tracker::fromSettings(*chat.settings());
    std::vector<std::string> keys;
    if (tracker) {
        for (const auto& room : view.history.rooms)
            if (tracker->ownsRoom(room.code))
                keys.push_back(room.code);
    }
    if (keys.empty())
        return;
    form.nextRoomCount = now + std::chrono::seconds(10);
    form.roomCountQuery = std::async(std::launch::async, [tracker = *tracker, keys = std::move(keys)] {
        std::map<std::string, int> counts;
        std::string body;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (!body.empty())
                body += '\n';
            body += quic::trackerRoomCode(keys[i]);
            if ((i + 1) % 24 && i + 1 < keys.size())
                continue;
            const auto response = tracker.post(L"/room-counts", body);
            body.clear();
            if (response.status == 404 || response.status == 405) {
                for (const auto& key : keys)
                    counts.try_emplace(key, -1);
                break;
            }
            if (response.status != 200)
                break;
            std::istringstream rows(response.body);
            std::string code;
            int count;
            while (rows >> code >> count) {
                if (code.size() == 12 && count >= 0)
                    counts[tracker.roomKey(code)] = count;
            }
        }
        return counts;
    });
}

/// @brief Renders saved rooms and handles their local actions.
void drawSavedRooms(ChatWindow& chat, const ChatWindow::View& view, RoomForm& form, bool& showLobby) {
    updateRoomCounts(chat, view, form);
    drawLobbyLabel("Saved rooms");
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 6.0f);
    ImGui::BeginDisabled(view.joining);
    bool rename = false;
    const auto tracker = quic::Tracker::fromSettings(*chat.settings());
    for (const auto& room : view.history.rooms) {
        if (!tracker || !tracker->ownsRoom(room.code))
            continue;
        const auto visibleCode = quic::trackerRoomCode(room.code);
        ImGui::PushID(room.code.c_str());
        const auto& style = ImGui::GetStyle();
        const float lineHeight = ImGui::GetTextLineHeight();
        const float codeSize = std::round(ImGui::GetFontSize() * 0.8f);
        const float height = 2 * style.FramePadding.y + lineHeight + codeSize + 2.0f;
        const bool selected = visibleCode == form.code.data();
        const bool current = !view.direct && !view.context.empty() && room.code == view.roomCode;
        const auto row = lobbyEntryRow("##room", height);
        if (lobbyEntryButton("##room", row, selected, current)) {
            if (current) {
                showLobby = false;
            } else {
                if (visibleCode != form.code.data())
                    form.rememberPasswordEdited = false;
                std::copy(visibleCode.begin(), visibleCode.end(), form.code.begin());
                form.code[visibleCode.size()] = '\0';
                form.focusPassword = true;
                form.reloadPassword = true;
            }
        }
        const float padding = std::min(style.FramePadding.x, 8.0f);
        const float textWidth = std::max(0.0f, row.mainWidth - 2 * padding);
        const ImVec2 text(row.min.x + padding, row.min.y + style.FramePadding.y);
        auto* draw = ImGui::GetWindowDrawList();
        const auto& label = room.name.empty() ? visibleCode : room.name;
        const auto caption = fitLabel(label, textWidth);
        draw->AddText(text, ImGui::GetColorU32(ImGuiCol_Text), caption.c_str());
        bool codeClipped = false;
        {
            ImGui::PushFont(nullptr, codeSize / style.FontScaleMain);
            const auto count = form.roomCounts.find(room.code);
            const auto presence =
                current                          ? std::string(view.connected ? "Connected" : "In room")
                : count == form.roomCounts.end() ? std::string("Status unavailable")
                : count->second < 0              ? std::string("Tracker update needed")
                : count->second == 0
                    ? std::string("Empty")
                    : std::to_string(count->second) + (count->second == 1 ? " participant" : " participants");
            auto prefix = room.name.empty() ? std::string{} : visibleCode + " | ";
            if (ImGui::CalcTextSize(prefix.c_str()).x + ImGui::CalcTextSize(presence.c_str()).x > textWidth)
                prefix.clear();
            const float prefixWidth = ImGui::CalcTextSize(prefix.c_str()).x;
            const ImVec2 detailPosition(text.x, text.y + lineHeight + 2.0f);
            const auto neutral = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            const auto statusColor = current || (count != form.roomCounts.end() && count->second > 0)
                                         ? ImGui::GetColorU32(connectedGreen)
                                         : neutral;
            const auto detail = fitLabel(presence, std::max(0.0f, textWidth - prefixWidth));
            const auto code = fitLabel(prefix, textWidth);
            draw->AddText(detailPosition, neutral, code.c_str());
            draw->AddText(ImVec2(detailPosition.x + prefixWidth, detailPosition.y), statusColor,
                          detail.c_str());
            codeClipped = code != prefix || detail != presence;
            ImGui::PopFont();
        }
        if (caption != label || codeClipped) {
            if (room.name.empty())
                ImGui::SetItemTooltip("%s", visibleCode.c_str());
            else
                ImGui::SetItemTooltip("%s\n%s", room.name.c_str(), visibleCode.c_str());
        }
        const auto action = drawLobbyEntryActions(row);
        if (action == LobbyEntryAction::Rename) {
            std::copy(room.name.begin(), room.name.end(), form.roomName.begin());
            form.roomName[room.name.size()] = '\0';
            form.editingRoom = room.code;
            form.roomNameError = nullptr;
            rename = true;
        } else if (action == LobbyEntryAction::Remove) {
            form.removal = LobbyRemoval{LobbyEntryType::SavedRoom, room.code, label};
        }
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    ImGui::PopStyleVar();
    if (rename)
        ImGui::OpenPopup("Rename room");
    drawRenameRoomDialog(chat, form);
}

bool copyAsciiText(HWND owner, std::string_view text);

std::string contactLabel(const SavedContact& contact) {
    return contact.name.empty() ? "Contact " + contact.invite.fingerprint.substr(0, 8) : contact.name;
}

bool saveContact(RoomForm& form, ContactInvite invite, std::string_view name = {}) {
    const auto fingerprint = invite.fingerprint;
    if (!updateContacts(form.contacts, [&](auto& contacts) {
            const auto prior = std::find_if(contacts.begin(), contacts.end(), [&](const auto& item) {
                return item.invite.fingerprint == fingerprint;
            });
            if (prior == contacts.end())
                contacts.push_back({std::move(invite), std::string(name)});
            else
                prior->invite = std::move(invite);
        }))
        return false;
    form.contactCalls.resetPresence(fingerprint);
    return true;
}

bool validContactUsername(RoomForm& form) {
    if (quic::validUsername(form.username.data()))
        return true;
    form.contactFeedback = "Enter your username first.";
    return false;
}

/// @brief Batches recent contact sightings into the saved contact list.
void saveContactSightings(RoomForm& form, bool force = false) {
    const auto& sightings = form.contactCalls.pendingSightings();
    const auto now = std::chrono::steady_clock::now();
    if (sightings.empty() || (!force && now < form.nextContactSave))
        return;
    form.nextContactSave = now + std::chrono::seconds(15);
    if (updateContacts(form.contacts, [&](auto& contacts) {
            for (auto& contact : contacts) {
                const auto time = sightings.find(contact.invite.fingerprint);
                if (time != sightings.end())
                    contact.lastSeen = std::max(contact.lastSeen, std::optional{time->second});
            }
        })) {
        form.contactCalls.clearSightings();
    }
}

/// @brief Renders the active or last-seen information for a contact.
void drawContactPresence(const quic::ContactPresence& presence, ImVec2 pos, float width, float fontSize) {
    ImGui::PushFont(nullptr, fontSize / ImGui::GetStyle().FontScaleMain);
    auto* draw = ImGui::GetWindowDrawList();
    const char* status = presence.active ? "Active" : "Last seen";
    draw->AddText(pos, ImGui::GetColorU32(presence.active ? accent : mutedText), status);
    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    const float statusWidth = ImGui::CalcTextSize(status).x + gap;
    std::string detail = "never";
    const auto timestamp = presence.active ? presence.activeSince : presence.lastSeen;
    if (timestamp) {
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm localTime{}, today{};
        char time[24]{};
        if (localtime_s(&localTime, &*timestamp) == 0) {
            const bool sameDay = localtime_s(&today, &now) == 0 && today.tm_year == localTime.tm_year &&
                                 today.tm_yday == localTime.tm_yday;
            if (std::strftime(time, sizeof(time), sameDay ? "%H:%M" : "%d.%m. %H:%M", &localTime)) {
                detail = presence.active ? std::string("since ") + time : time;
                if (ImGui::CalcTextSize(detail.c_str()).x > width - statusWidth) {
                    if (sameDay)
                        detail = time;
                    else if (std::strftime(time, sizeof(time), "%d.%m.%Y", &localTime))
                        detail = time;
                }
            }
        }
    }
    const auto caption = fitLabel(detail, std::max(0.0f, width - statusWidth));
    draw->AddText(ImVec2(pos.x + statusWidth, pos.y), ImGui::GetColorU32(ImGuiCol_TextDisabled),
                  caption.c_str());
    ImGui::PopFont();
}

void contactTooltip(const SavedContact& contact, const std::string& label,
                    const quic::ContactPresence& presence) {
    std::tm localTime{};
    char timestamp[32]{};
    if (presence.lastSeen && localtime_s(&localTime, &*presence.lastSeen) == 0 &&
        std::strftime(timestamp, sizeof(timestamp), "%d.%m.%Y %H:%M:%S", &localTime)) {
        ImGui::SetItemTooltip("Connect to %s\n%s\nLast seen %s", label.c_str(),
                              contact.invite.fingerprint.c_str(), timestamp);
    } else {
        ImGui::SetItemTooltip("Connect to %s\n%s", label.c_str(), contact.invite.fingerprint.c_str());
    }
}

/// @brief Handles adding a contact by invite code and renaming it locally.
void drawContactDialogs(RoomForm& form) {
    bool addOpen = true;
    if (ImGui::IsPopupOpen("Add contact"))
        ImGui::SetNextWindowSize(ImVec2(390, 0), ImGuiCond_Appearing);
    if (beginSettingsModal("Add contact", &addOpen)) {
        menuField("Invite code");
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        const bool enter =
            ImGui::InputTextWithHint("##invite", "Paste invite code", form.contactCode.data(),
                                     form.contactCode.size(), ImGuiInputTextFlags_EnterReturnsTrue);
        if (!form.contactError.empty())
            ImGui::TextWrapped("%s", form.contactError.c_str());
        ImGui::Separator();
        alignMenuActions("Add", "Cancel");
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (primaryButton("Add", ImVec2(0, 0)) || enter) {
            if (auto invite = parseContactInvite(form.contactCode.data())) {
                if (saveContact(form, std::move(*invite))) {
                    form.contactFeedback = "Contact saved.";
                    ImGui::CloseCurrentPopup();
                } else
                    form.contactError = "Could not save your contacts.";
            } else
                form.contactError = "Enter a valid Pearsonal invite code.";
        }
        ImGui::EndPopup();
    }

    bool renameOpen = true;
    if (ImGui::IsPopupOpen("Rename contact"))
        ImGui::SetNextWindowSize(ImVec2(390, 0), ImGuiCond_Appearing);
    if (beginSettingsModal("Rename contact", &renameOpen)) {
        menuField("Name on this device");
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        const bool enter =
            ImGui::InputTextWithHint("##alias", "Local name", form.contactName.data(),
                                     form.contactName.size(), ImGuiInputTextFlags_EnterReturnsTrue);
        if (!form.contactError.empty())
            ImGui::TextWrapped("%s", form.contactError.c_str());
        ImGui::Separator();
        alignMenuActions("Save", "Cancel");
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (primaryButton("Save", ImVec2(0, 0)) || enter) {
            std::string name = form.contactName.data();
            const auto first = name.find_first_not_of(" \t");
            name = first == std::string::npos ? std::string{}
                                              : name.substr(first, name.find_last_not_of(" \t") - first + 1);
            if (!name.empty() && !quic::validUsername(name)) {
                form.contactError = "Use up to 30 characters.";
            } else if (updateContacts(form.contacts, [&](auto& contacts) {
                           for (auto& item : contacts)
                               if (item.invite.fingerprint == form.editingContact)
                                   item.name = name;
                       })) {
                form.contactFeedback = "Contact name saved.";
                ImGui::CloseCurrentPopup();
            } else
                form.contactError = "Could not save your contacts.";
        }
        ImGui::EndPopup();
    }
}

/// @brief Routes accepted calls either to the lobby or to the current direct chat.
void updateContactCalls(GLFWwindow* window, ChatWindow& chat, const ChatWindow::View& view, RoomForm& form) {
    auto& calls = form.contactCalls;
    const bool acceptsCalls =
        view.ready && !view.joining && (view.context.empty() || !view.direct || view.directInvitations);
    if (!form.invitingRoom.empty() && view.roomCode != form.invitingRoom) {
        if (calls.currentPeer() && !calls.incoming())
            calls.dismiss();
        form.invitingRoom.clear();
    }
    calls.tick(form.contacts, acceptsCalls);
    saveContactSightings(form);
    if (const auto code = calls.takeInviteCode()) {
        form.contactFeedback = copyAsciiText(glfwGetWin32Window(window), *code)
                                   ? "Invite code copied."
                                   : "Could not copy the invite code.";
    }

    if (auto key = calls.takeRoomInvitation()) {
        const auto code = quic::trackerRoomCode(*key);
        std::copy(code.begin(), code.end(), form.code.begin());
        form.code[code.size()] = '\0';
        form.suggestedCode = view.roomCode;
        form.focusPassword = true;
        form.reloadPassword = true;
        form.rememberPasswordEdited = false;
        const auto tracker = quic::Tracker::fromSettings(*chat.settings());
        std::string password;
        if (*key == view.roomCode && !view.context.empty()) {
            chat.setLobbyStatus("You're already in this room.");
        } else if (!tracker || !tracker->ownsRoom(*key)) {
            chat.setLobbyStatus("Select the invite sender's tracker before joining.");
        } else if (readRoomPassword(*key, password)) {
            chat.submitRoom({code, form.username.data(), std::move(password), true});
        } else {
            chat.setLobbyStatus("Enter the invited room's password to join.");
        }
    }
    if (auto contact = calls.takeConnection()) {
        if (contact->incoming || !contact->joinsExistingChat) {
            ChatWindow::RoomRequest request;
            request.username = form.username.data();
            request.contact = std::move(contact);
            chat.submitRoom(std::move(request));
        } else if (!contact->incoming && contact->joinsExistingChat && !form.invitingRoom.empty()) {
            chat.setStatus(chat.queueDirectLink(form.invitingRoom, std::move(*contact))
                               ? "Invitation accepted. Connecting participant..."
                               : "Could not add the participant to this chat.");
            form.invitingRoom.clear();
        }
    }
    if (!calls.currentPeer())
        form.invitingRoom.clear();
}

/// @brief Updates the animation for a call card outside the contacts list.
void animateInvitation(RoomForm& form, bool show) {
    auto& calls = form.contactCalls;
    if (const auto* peer = show ? calls.currentPeer() : nullptr) {
        if (form.invitationId != calls.callId()) {
            form.invitationId = calls.callId();
            form.invitationLabel =
                calls.incoming()
                    ? contactLabel(*peer) + (calls.groupInvitation() ? " invited you" : " wants to chat")
                    : "Calling " + contactLabel(*peer);
            if (calls.incoming() && !calls.invitedRoom().empty())
                form.invitationLabel =
                    contactLabel(*peer) + " invited you to " + quic::trackerRoomCode(calls.invitedRoom());
            form.invitationOpacity = 0.0f;
        }
        form.invitationSeconds = calls.remainingSeconds();
        form.invitationIncoming = calls.incoming();
        form.invitationAccepting = calls.accepting();
        form.invitationOpacity = std::min(1.0f, form.invitationOpacity + ImGui::GetIO().DeltaTime / 0.20f);
    } else {
        form.invitationOpacity = std::max(0.0f, form.invitationOpacity - ImGui::GetIO().DeltaTime / 0.25f);
        if (form.invitationOpacity == 0.0f)
            form.invitationId.clear();
    }
}

constexpr ImVec2 invitationPadding(12.0f, 6.0f);

void drawInvitationCard(RoomForm& form, ImVec2 size) {
    auto& calls = form.contactCalls;
    const bool active = calls.currentPeer() && calls.callId() == form.invitationId;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * form.invitationOpacity);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, invitationPadding);
    if (ImGui::BeginChild("Chat invitation", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
        const char* confirm = form.invitationAccepting ? "Joining..." : "Accept";
        const char* cancel = form.invitationIncoming ? "Decline" : "Cancel";
        char countdown[16]{};
        std::snprintf(countdown, sizeof(countdown), "%d:%02d", form.invitationSeconds / 60,
                      form.invitationSeconds % 60);
        const auto spacing = ImGui::GetStyle().ItemSpacing.x;
        const auto available = ImGui::GetContentRegionAvail().x;
        const auto actionsWidth = ImGui::CalcTextSize(countdown).x + menuButtonWidth(cancel) + spacing +
                                  (form.invitationIncoming ? menuButtonWidth(confirm) + spacing : 0.0f);
        const auto actionsX = ImGui::GetCursorPosX() + std::max(0.0f, available - actionsWidth);
        const auto caption =
            fitLabel(form.invitationLabel, std::max(0.0f, available - actionsWidth - spacing));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(caption.c_str());
        if (caption != form.invitationLabel)
            ImGui::SetItemTooltip("%s", form.invitationLabel.c_str());
        ImGui::SameLine(actionsX);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", countdown);
        ImGui::SameLine();
        ImGui::BeginDisabled(!active);
        if (form.invitationIncoming) {
            ImGui::BeginDisabled(form.invitationAccepting);
            if (primaryButton(confirm, ImVec2(0, 0)) && validContactUsername(form)) {
                form.contactFeedback.clear();
                calls.accept();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (ImGui::Button(cancel))
            calls.dismiss();
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
}

/// @brief Renders the contact list and its address-book actions.
void drawContacts(const ChatWindow::View& view, RoomForm& form, bool& showLobby) {
    auto& calls = form.contactCalls;
    const bool ready =
        view.ready && !view.joining && (view.context.empty() || !view.direct || view.directInvitations);
    drawLobbyLabel("Contacts");

    bool rename = false;
    const float footer = 2 * ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing();
    if (ImGui::BeginChild("Contact list", ImVec2(0, -footer), 0, ImGuiWindowFlags_NoBackground)) {
        const auto& style = ImGui::GetStyle();
        const float presenceFontSize = std::round(ImGui::GetFontSize() * 0.8f);
        const float cardHeight = ImGui::GetFrameHeight() + presenceFontSize + 2.0f;
        if (form.contacts.empty())
            ImGui::TextDisabled("No contacts yet");
        ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 6.0f);
        ImGui::BeginDisabled(view.joining || calls.currentPeer() != nullptr);
        for (const auto& contact : form.contacts) {
            ImGui::PushID(contact.invite.fingerprint.c_str());
            const auto label = contactLabel(contact);
            const auto* active = calls.currentPeer();
            const bool selected = active && active->invite.fingerprint == contact.invite.fingerprint;
            const bool connected =
                view.direct && view.connected &&
                std::any_of(view.participants.begin(), view.participants.end(), [&](const auto& peer) {
                    return !peer.self && peer.fingerprint == contact.invite.fingerprint &&
                           peer.link == ChatWindow::ParticipantLink::Direct;
                });
            ImGui::BeginDisabled(!ready || calls.lookingUp());
            const auto row = lobbyEntryRow("##contact", cardHeight);
            if (lobbyEntryButton("##contact", row, selected, connected)) {
                if (connected) {
                    showLobby = false;
                } else if (validContactUsername(form)) {
                    form.contactFeedback.clear();
                    calls.dial(contact);
                }
            }
            const float padding = std::min(style.FramePadding.x, 8.0f);
            const float textWidth = std::max(0.0f, row.mainWidth - 2 * padding);
            const auto caption = fitLabel(label, textWidth);
            auto* draw = ImGui::GetWindowDrawList();
            const ImVec2 text(row.min.x + padding, row.min.y + style.FramePadding.y);
            draw->PushClipRect(text, ImVec2(text.x + textWidth, row.max.y), true);
            draw->AddText(text, ImGui::GetColorU32(ImGuiCol_Text), caption.c_str());
            const auto presence = calls.presence(contact);
            const ImVec2 detail(text.x, text.y + ImGui::GetTextLineHeight() + 2.0f);
            if (connected) {
                ImGui::PushFont(nullptr, presenceFontSize / style.FontScaleMain);
                draw->AddText(detail, ImGui::GetColorU32(connectedGreen), "Connected");
                ImGui::PopFont();
            } else {
                drawContactPresence(presence, detail, textWidth, presenceFontSize);
            }
            draw->PopClipRect();
            contactTooltip(contact, label, presence);
            ImGui::EndDisabled();
            const auto action = drawLobbyEntryActions(row);
            if (action == LobbyEntryAction::Rename) {
                form.editingContact = contact.invite.fingerprint;
                std::copy(contact.name.begin(), contact.name.end(), form.contactName.begin());
                form.contactName[contact.name.size()] = '\0';
                rename = true;
            } else if (action == LobbyEntryAction::Remove) {
                form.removal = LobbyRemoval{LobbyEntryType::Contact, contact.invite.fingerprint, label};
            }
            ImGui::PopID();
        }
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    if (rename) {
        form.contactError.clear();
        ImGui::OpenPopup("Rename contact");
    }

    ImGui::BeginDisabled(view.joining || calls.currentPeer() != nullptr);
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, 6.0f);
    if (ImGui::Button("Add contact", ImVec2(-FLT_MIN, 0))) {
        form.contactError.clear();
        form.contactCode.front() = '\0';
        ImGui::OpenPopup("Add contact");
    }
    if (ImGui::Button("Copy invite code", ImVec2(-FLT_MIN, 0))) {
        form.contactFeedback.clear();
        calls.requestInvite();
    }
    ImGui::SetItemTooltip("The invite contains your public IP address, UDP port and contact identity.");
    ImGui::PopStyleVar();
    ImGui::EndDisabled();
    statusLine(form.contactFeedback.empty() ? calls.status() : form.contactFeedback);
    drawContactDialogs(form);
}

/// @brief Removes a saved room or contact from this device.
bool removeLobbyEntry(ChatWindow& chat, RoomForm& form, const LobbyRemoval& removal) {
    if (removal.type == LobbyEntryType::SavedRoom) {
        const bool removed = chat.editSavedRoom(removal.id, std::nullopt);
        if (!removed)
            chat.setLobbyStatus("Could not save your room list.");
        return removed;
    }

    const bool removed = updateContacts(form.contacts, [&](auto& contacts) {
        contacts.erase(
            std::remove_if(contacts.begin(), contacts.end(),
                           [&](const auto& item) { return item.invite.fingerprint == removal.id; }),
            contacts.end());
    });
    if (removed) {
        form.contactCalls.discardSighting(removal.id);
        form.contactCalls.resetPresence(removal.id);
    }
    form.contactFeedback = removed ? "Contact removed." : "Could not save your contacts.";
    return removed;
}

/// @brief Confirms removal and saves the opt-out choice after success.
void drawLobbyRemoval(ChatWindow& chat, RoomForm& form) {
    if (!form.removal)
        return;
    auto& removal = *form.removal;
    const char* title = removal.type == LobbyEntryType::Contact ? "Remove contact?" : "Remove saved room?";
    if (std::exchange(removal.pending, false)) {
        if (!chat.settings()->confirmLobbyRemoval) {
            removeLobbyEntry(chat, form, removal);
            form.removal.reset();
            return;
        }
        ImGui::OpenPopup(title);
    }
    if (!ImGui::IsPopupOpen(title)) {
        form.removal.reset();
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(390, 0), ImGuiCond_Appearing);
    bool open = true;
    if (!beginSettingsModal(title, &open))
        return;
    ImGui::TextWrapped("Remove \"%s\" from this device?", removal.name.c_str());
    compactCheckbox("Don't ask again", removal.skipConfirmation);
    ImGui::Separator();
    alignMenuActions("Remove", "Cancel");
    if (ImGui::Button("Cancel"))
        ImGui::CloseCurrentPopup();
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, mutedRoomRow);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, mixColor(mutedRoomRow, mutedText, 0.22f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, mixColor(mutedRoomRow, mutedText, 0.32f));
    const bool confirmed = ImGui::Button("Remove");
    ImGui::PopStyleColor(3);
    if (confirmed) {
        if (removeLobbyEntry(chat, form, removal) && removal.skipConfirmation) {
            auto settings = *chat.settings();
            settings.confirmLobbyRemoval = false;
            if (!chat.applySettings(std::move(settings)))
                chat.setLobbyStatus("Could not save confirmation preference.");
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

/// @brief Decodes the embedded logo and uploads it as an OpenGL texture.
LobbyLogo loadLobbyLogo() {
    const auto module = GetModuleHandleW(nullptr);
    const auto resource = FindResource(module, TEXT("PEARSONAL_LOGO"), RT_RCDATA);
    if (!resource)
        return {};
    const auto loaded = LoadResource(module, resource);
    const auto data = static_cast<BYTE*>(LockResource(loaded));
    const auto size = SizeofResource(module, resource);
    if (!data || !size)
        return {};

    winrt::com_ptr<IWICImagingFactory> factory;
    winrt::com_ptr<IWICStream> stream;
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICBitmapScaler> scaler;
    winrt::com_ptr<IWICFormatConverter> converter;
    UINT width = 0, height = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.put()))) ||
        FAILED(factory->CreateStream(stream.put())) || FAILED(stream->InitializeFromMemory(data, size)) ||
        FAILED(factory->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnLoad,
                                                decoder.put())) ||
        FAILED(decoder->GetFrame(0, frame.put())) || FAILED(frame->GetSize(&width, &height)) || !width ||
        !height)
        return {};
    constexpr float maxTextureSize = 192.0f;
    const auto scale = std::min(1.0f, maxTextureSize / std::max(width, height));
    width = std::max(1u, static_cast<UINT>(width * scale));
    height = std::max(1u, static_cast<UINT>(height * scale));
    if (FAILED(factory->CreateBitmapScaler(scaler.put())) ||
        FAILED(scaler->Initialize(frame.get(), width, height, WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateFormatConverter(converter.put())) ||
        FAILED(converter->Initialize(scaler.get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return {};

    std::vector<BYTE> pixels(width * height * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data())))
        return {};
    LobbyLogo logo;
    logo.aspect = static_cast<float>(width) / height;
    glGenTextures(1, &logo.texture);
    glBindTexture(GL_TEXTURE_2D, logo.texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return logo;
}

/// @brief Arranges the contact list, room form, and saved rooms.
bool leaveRoomButton() {
    ImGui::PushStyleColor(ImGuiCol_Button, mutedRoomRow);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, mixColor(mutedRoomRow, mutedText, 0.22f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, mixColor(mutedRoomRow, mutedText, 0.32f));
    const bool clicked = ImGui::Button("Leave room");
    ImGui::PopStyleColor(3);
    return clicked;
}

void drawActiveRoomCard(ChatWindow& chat, const ChatWindow::View& view, bool& showLobby, ImVec2 size) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, invitationPadding);
    if (ImGui::BeginChild("Active room", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
        std::string title = view.context;
        if (!view.direct) {
            const auto saved =
                std::find_if(view.history.rooms.begin(), view.history.rooms.end(), [&](const auto& room) {
                    return room.code == view.roomCode && !room.name.empty();
                });
            if (saved != view.history.rooms.end())
                title = saved->name;
        }
        using Link = ChatWindow::ParticipantLink;
        const auto participants =
            std::count_if(view.participants.begin(), view.participants.end(), [](const auto& member) {
                return member.self || member.link == Link::Direct || member.link == Link::Relayed;
            });
        using Connection = ChatWindow::RoomConnection;
        const char* status = view.connected                                    ? "Connected"
                             : view.roomConnection == Connection::Reconnecting ? "Reconnecting"
                             : view.roomConnection == Connection::Searching    ? "Waiting for peers"
                             : view.roomConnection == Connection::LocalOnly    ? "No peer connection"
                                                                               : "Connecting";
        const auto detail =
            std::to_string(participants) + (participants == 1 ? " participant" : " participants");
        const auto start = ImGui::GetCursorPos();
        const auto& style = ImGui::GetStyle();
        constexpr char label[] = "Back to room";
        const float buttonWidth = menuButtonWidth(label);
        const float actionsWidth = buttonWidth + style.ItemSpacing.x + menuButtonWidth("Leave room");
        const float available = ImGui::GetContentRegionAvail().x;
        const float textWidth = std::max(1.0f, available - actionsWidth - style.ItemSpacing.x);
        statusLine(title, textWidth, ImGuiCol_Text);
        const auto meta = std::string(status) + "  |  " + detail;
        const auto caption = fitLabel(meta, textWidth);
        ImGui::TextColored(view.connected ? connectedGreen : style.Colors[ImGuiCol_TextDisabled], "%s",
                           caption.c_str());
        if (caption != meta)
            ImGui::SetItemTooltip("%s", meta.c_str());
        ImGui::SetCursorPos(
            ImVec2(start.x + available - actionsWidth,
                   start.y + (size.y - 2 * invitationPadding.y - ImGui::GetFrameHeight()) * 0.5f));
        if (primaryButton(label, ImVec2(buttonWidth, 0)))
            showLobby = false;
        ImGui::SameLine();
        ImGui::PushID(view.roomCode.c_str());
        constexpr char prompt[] = "Leave room?";
        ImGui::BeginDisabled(view.joining);
        if (leaveRoomButton())
            ImGui::OpenPopup(prompt);
        ImGui::EndDisabled();
        if (ImGui::IsPopupOpen(prompt)) {
            ImGui::SetNextWindowSize(ImVec2(390, 0), ImGuiCond_Appearing);
            if (beginSettingsModal(prompt, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::TextWrapped("Leave \"%s\" and end your current connection?", title.c_str());
                ImGui::Separator();
                alignMenuActions("Leave room", "Cancel");
                if (ImGui::Button("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::SetItemDefaultFocus();
                ImGui::SameLine();
                if (leaveRoomButton()) {
                    chat.leaveRoom();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

void drawLobby(ChatWindow& chat, const ChatWindow::View& view, RoomForm& form, const LobbyLogo& logo,
               AttachmentTexture& avatar, bool& showLobby) {
    animateInvitation(form, true);
    const auto size = ImGui::GetContentRegionAvail();
    const auto start = ImGui::GetCursorPos();
    const auto tracker = quic::Tracker::fromSettings(*chat.settings());
    const bool hasRooms =
        tracker && std::any_of(view.history.rooms.begin(), view.history.rooms.end(),
                               [&](const auto& room) { return tracker->ownsRoom(room.code); });
    const auto& style = ImGui::GetStyle();
    const float gap = style.ItemSpacing.x;
    const float columnSpace = size.x - gap * (hasRooms ? 2 : 1);
    const float contactsWidth = std::clamp(columnSpace * (hasRooms ? 0.27f : 0.36f), 154.0f, 260.0f);
    const float roomWidth = hasRooms ? std::clamp(columnSpace * 0.25f, 150.0f, 280.0f) : 0.0f;
    const float formWidth = std::min(400.0f, columnSpace - contactsWidth - roomWidth);
    const float width = contactsWidth + gap + formWidth + (hasRooms ? gap + roomWidth : 0.0f);
    const float idealHeight = ImGui::GetFrameHeightWithSpacing() * 6 +
                              ImGui::GetTextLineHeightWithSpacing() * 5 + 4 * style.WindowPadding.y +
                              style.FramePadding.y + style.ItemSpacing.y;
    constexpr float logoHeight = 62.0f;
    constexpr float titleFontSize = 40.0f;
    constexpr char title[] = "Start a Pearsonal chat.";
    const float headerGap = style.ItemSpacing.y + 6.0f;
    const float logoWidth = logo.texture ? logoHeight * logo.aspect + gap : 0.0f;
    const float invitationHeight = ImGui::GetFrameHeight() + 2 * invitationPadding.y;
    const float roomCardHeight =
        2 * ImGui::GetTextLineHeight() + style.ItemSpacing.y + 2 * invitationPadding.y;
    const bool activeRoom = !view.context.empty();
    ImGui::PushFont(form.titleFont, titleFontSize);
    auto titleSize = ImGui::CalcTextSize(title);
    if (titleSize.x + logoWidth > size.x) {
        ImGui::PopFont();
        ImGui::PushFont(form.titleFont,
                        titleFontSize * std::clamp((size.x - logoWidth) / titleSize.x, 0.5f, 1.0f));
        titleSize = ImGui::CalcTextSize(title);
    }
    const float headerHeight = logo.texture ? std::max(logoHeight, titleSize.y) : titleSize.y;
    const float reserve =
        (invitationHeight + gap) * form.invitationOpacity + (activeRoom ? roomCardHeight + gap : 0.0f);
    const float height = std::clamp(size.y - headerHeight - headerGap - reserve, 1.0f, idealHeight);
    const float top = start.y + std::max(0.0f, (size.y - headerHeight - headerGap - height - reserve) / 2);
    const float brandX = start.x + (size.x - titleSize.x - logoWidth) / 2;
    if (logo.texture) {
        ImGui::SetCursorPos(ImVec2(brandX, top + (headerHeight - logoHeight) / 2));
        ImGui::Image(static_cast<ImTextureID>(logo.texture), ImVec2(logoHeight * logo.aspect, logoHeight));
    }
    ImGui::SetCursorPos(ImVec2(brandX + logoWidth, top + (headerHeight - titleSize.y) / 2));
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    ImGui::SetCursorPos(ImVec2(start.x + (size.x - width) / 2, top + headerHeight + headerGap));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, roomPanePadding);
    if (ImGui::BeginChild("Contacts", ImVec2(contactsWidth, height), ImGuiChildFlags_Borders)) {
        drawContacts(view, form, showLobby);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::SameLine();
    if (ImGui::BeginChild("Lobby form", ImVec2(formWidth, height), 0, ImGuiWindowFlags_NoBackground)) {
        constexpr auto sectionFlags =
            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize;
        if (ImGui::BeginChild("Profile section", ImVec2(0, 0), sectionFlags)) {
            drawLobbyIdentity(chat, view, form, avatar);
        }
        ImGui::EndChild();
        if (ImGui::BeginChild("Room section", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
            drawRoomForm(chat, view, form);
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();
    if (hasRooms) {
        ImGui::SameLine();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, roomPanePadding);
        if (ImGui::BeginChild("Saved rooms", ImVec2(roomWidth, height), ImGuiChildFlags_Borders)) {
            drawSavedRooms(chat, view, form, showLobby);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
    const auto cardWidth = std::min(width, 520.0f);
    const auto cardX = start.x + (size.x - cardWidth) / 2;
    auto cardY = top + headerHeight + headerGap + height + gap;
    if (activeRoom) {
        ImGui::SetCursorPos(ImVec2(cardX, cardY));
        drawActiveRoomCard(chat, view, showLobby, ImVec2(cardWidth, roomCardHeight));
        cardY += roomCardHeight + gap;
    }
    if (form.invitationOpacity > 0) {
        ImGui::SetCursorPos(ImVec2(cardX, cardY));
        drawInvitationCard(form, ImVec2(cardWidth, invitationHeight));
    }
}

/// @brief Opens the current direct chat to another saved contact.
void drawChatInvites(const ChatWindow::View& view, RoomForm& form) {
    if (!ImGui::IsPopupOpen("Invite participants"))
        return;
    sizeSettingsModal("Invite participants", 470, 480, 320, 290);
    bool open = true;
    if (!beginSettingsModal("Invite participants", &open))
        return;
    auto& calls = form.contactCalls;
    menuSection("Contacts");
    ImGui::BeginDisabled((view.direct && !view.connected) || view.joining || calls.currentPeer() ||
                         calls.lookingUp());
    if (ImGui::BeginChild("Invite contact list", ImVec2(0, 130), ImGuiChildFlags_Borders)) {
        if (form.contacts.empty())
            ImGui::TextDisabled("No contacts yet");
        for (const auto& peer : form.contacts) {
            ImGui::PushID(peer.invite.fingerprint.c_str());
            const auto label = contactLabel(peer);
            const bool present =
                std::any_of(view.participants.begin(), view.participants.end(), [&](const auto& participant) {
                    return participant.fingerprint == peer.invite.fingerprint;
                });
            ImGui::BeginDisabled(present);
            if (ImGui::Selectable(label.c_str())) {
                form.invitingRoom = view.roomCode;
                calls.dial(peer, view.direct ? view.localUser : 0,
                           view.direct ? std::string{} : view.roomCode);
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::EndDisabled();

    if (!view.direct)
        ImGui::TextWrapped("Invitees use the same tracker and room password.");
    menuSection("Add by invite code");
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool enter =
        ImGui::InputTextWithHint("##guest-code", "Paste a contact invite code", form.guestCode.data(),
                                 form.guestCode.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::Button("Add contact") || enter) {
        if (auto invite = parseContactInvite(form.guestCode.data())) {
            const bool saved = saveContact(form, std::move(*invite));
            form.guestError = saved ? "Contact saved. Select them above." : "Could not save your contacts.";
            if (saved)
                form.guestCode.fill('\0');
        } else {
            form.guestError = "Enter a valid Pearsonal invite code.";
        }
    }
    if (!form.guestError.empty())
        ImGui::TextWrapped("%s", form.guestError.c_str());
    if (const auto* peer = calls.currentPeer(); peer && !calls.incoming()) {
        ImGui::TextWrapped("%s | %ds remaining", contactLabel(*peer).c_str(), calls.remainingSeconds());
        if (ImGui::Button("Cancel invitation"))
            calls.dismiss();
    } else if (!calls.status().empty()) {
        ImGui::TextWrapped("%s", calls.status().c_str());
    }
    if (ImGui::Button("Done"))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

/// @brief Matches room contact-code replies to requests made from the participants list.
void updateContactOffers(ChatWindow& chat, const ChatWindow::View& view, RoomForm& form) {
    if (form.contactRoom != view.roomCode) {
        form.contactRoom = view.roomCode;
        form.offerToSend.reset();
        form.offerReceived.reset();
        form.shownOffer.clear();
    }
    if (view.context.empty())
        return;
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    if (form.offerToSend && now >= form.offerToSend->deadline) {
        chat.setStatus("Contact request expired.");
        form.offerToSend.reset();
    }
    if (form.offerReceived && now >= form.offerReceived->deadline)
        form.offerReceived.reset();
    for (auto& exchange : chat.takeContactCodes(true)) {
        const auto peer =
            std::find_if(view.participants.begin(), view.participants.end(),
                         [&](const auto& item) { return !item.self && item.origin == exchange.peerOrigin; });
        if (peer != view.participants.end() && !peer->fingerprint.empty() &&
            peer->fingerprint != exchange.invite.fingerprint)
            continue;
        if (exchange.response) {
            const auto& pending = form.offerToSend;
            if (!pending || !pending->sent || pending->exchange.id != exchange.id ||
                pending->exchange.peerOrigin != exchange.peerOrigin)
                continue;
            chat.setStatus(saveContact(form, std::move(exchange.invite), pending->name)
                               ? "Contact saved."
                               : "Could not save your contacts.");
            form.offerToSend.reset();
        } else if (peer != view.participants.end() && !form.offerReceived) {
            form.offerReceived = RoomForm::ContactOffer{std::move(exchange), peer->name, now + 60s};
        }
    }
    const auto& invite = form.contactCalls.publicInvite();
    if (form.offerToSend && form.offerToSend->confirmed && !form.offerToSend->sent && invite) {
        auto& pending = *form.offerToSend;
        pending.exchange.invite = *invite;
        if (chat.shareContactCode(pending.exchange)) {
            pending.sent = true;
            pending.deadline = now + 90s;
            chat.setStatus("Contact request sent to " + pending.name + '.');
        }
    }
    if (form.offerReceived && form.offerReceived->confirmed && invite) {
        auto& pending = *form.offerReceived;
        if (chat.shareContactCode({true, pending.exchange.id, pending.exchange.peerOrigin, *invite})) {
            chat.setStatus(saveContact(form, std::move(pending.exchange.invite), pending.name)
                               ? "Contact saved."
                               : "Could not save your contacts.");
            form.offerReceived.reset();
        }
    }
}

/// @brief Shows consent before sharing the local contact code from a room.
void drawContactOffer(ChatWindow& chat, RoomForm& form) {
    constexpr char title[] = "Add user to contacts";
    auto* offer = form.offerToSend && !form.offerToSend->confirmed       ? &*form.offerToSend
                  : form.offerReceived && !form.offerReceived->confirmed ? &*form.offerReceived
                                                                         : nullptr;
    if (!offer) {
        if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        return;
    }
    const bool incoming = form.offerReceived && offer == &*form.offerReceived;
    if (!ImGui::IsPopupOpen(title)) {
        if (form.shownOffer == offer->exchange.id) {
            (incoming ? form.offerReceived : form.offerToSend).reset();
            return;
        }
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
            return;
        form.shownOffer = offer->exchange.id;
        ImGui::OpenPopup(title);
    }
    if (!beginSettingsModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::TextWrapped(incoming ? "%s wants to exchange contact codes." : "Share your contact code with %s?",
                       offer->name.c_str());
    ImGui::TextDisabled("Your code includes your public address and UDP port.");
    if (ImGui::Button(incoming ? "Decline" : "Cancel")) {
        (incoming ? form.offerReceived : form.offerToSend).reset();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (primaryButton(incoming ? "Accept" : "Send request", ImVec2(0, 0))) {
        offer->confirmed = true;
        form.contactCalls.ensurePublicInvite();
        if (!form.contactCalls.publicInvite())
            chat.setStatus("Looking up your public address...");
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

/// @brief Truncates text on a character boundary and appends an ellipsis.
std::string fitLabel(const std::string& text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width)
        return text;
    constexpr char ellipsis[] = "...";
    const auto available = width - ImGui::CalcTextSize(ellipsis).x;
    if (available <= 0)
        return {};
    const char* end = text.c_str();
    ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), available, 0, text.c_str(), nullptr, &end);
    return std::string(text.c_str(), end) + ellipsis;
}

bool roomRowButton(const char* id, const ImVec2& size, bool active, bool muted = false,
                   bool streaming = false) {
    ImGui::PushStyleColor(ImGuiCol_Button, streaming ? streamingRow
                                           : muted   ? mutedRoomRow
                                           : active  ? activeRoomRow
                                                     : surface);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hoverRoomRow);
    const bool clicked = ImGui::Button(id, size);
    ImGui::PopStyleColor(2);
    return clicked;
}

/// @brief Finds the latest screen-sharing offer from a participant.
const ScreenOffer* streamOffer(const ScreenView& screen, std::string_view origin) {
    const auto offer = std::find_if(screen.offers.begin(), screen.offers.end(),
                                    [origin](const ScreenOffer& item) { return item.origin == origin; });
    return offer == screen.offers.end() ? nullptr : &*offer;
}

GLuint roomAvatarTexture(ChatWindow& chat, ChatFrame& frame, std::string_view origin);

/// @brief Draws a round participant image or its generated fallback.
void drawRoomAvatar(ImDrawList& draw, ImVec2 position, float size, GLuint texture, std::string_view name,
                    ImU32 ring = 0) {
    const ImVec2 center(position.x + size * 0.5f, position.y + size * 0.5f);
    if (texture) {
        draw.AddImageRounded(static_cast<ImTextureID>(texture), position,
                             ImVec2(position.x + size, position.y + size), ImVec2(0, 0), ImVec2(1, 1),
                             IM_COL32_WHITE, size * 0.5f);
    } else {
        draw.AddCircleFilled(center, size * 0.5f, ImGui::GetColorU32(ImGuiCol_FrameBgActive));
        if (!name.empty()) {
            unsigned codepoint = 0;
            const auto first = name.data();
            const auto length = ImTextCharFromUtf8(&codepoint, first, first + name.size());
            auto* baked = ImGui::GetFontBaked();
            const auto* glyph = baked->FindGlyph(static_cast<ImWchar>(codepoint));
            if (glyph && glyph->Visible) {
                const auto scale = ImGui::GetFontSize() / baked->Size;
                const ImVec2 origin(std::round(center.x - (glyph->X0 + glyph->X1) * 0.5f * scale),
                                    std::round(center.y - (glyph->Y0 + glyph->Y1) * 0.5f * scale));
                draw.AddText(origin, ImGui::GetColorU32(ImGuiCol_Text), first, first + length);
            }
        }
    }
    if (ring)
        draw.AddCircle(center, size * 0.5f + 1.0f, ring, 0, 2.0f);
}

/// @brief Renders participant presence and local audio controls.
void drawParticipant(ChatWindow& chat, const ChatWindow::Participant& participant, bool micMuted,
                     ChatFrame* frame, RoomForm& form) {
    auto audio = chat.participantAudio(participant.id);
    const bool microphoneMuted = participant.self ? micMuted : participant.microphoneMuted;
    const bool mutedLocally = !participant.self && audio.muted;
    const bool talkHeld = participant.self ? chat.isPushToTalkPressed() && !chat.isMicrophoneTesting()
                                           : participant.pushToTalkHeld;
    const bool speaking =
        !microphoneMuted && !mutedLocally && (talkHeld || chat.isSpeaking(participant.origin));
    const bool streaming =
        frame && (participant.self ? frame->view.screen.sharing
                                   : streamOffer(frame->view.screen, participant.origin) != nullptr);
    const bool inactive = participant.inactive && !speaking && !streaming;
    constexpr ImVec4 inactiveColor(0.94f, 0.69f, 0.42f, 1.0f);
    const float lineHeight = ImGui::GetTextLineHeight();
    const float avatarSize = lineHeight + 10.0f;
    const float nameRowHeight = std::max(ImGui::GetFrameHeight(), avatarSize + 4.0f);
    std::string details;
    using Link = ChatWindow::ParticipantLink;
    switch (participant.link) {
    case Link::Direct:
    case Link::Relayed:
        details = "Connected";
        break;
    case Link::Connecting:
        details = "Connecting";
        break;
    case Link::Retrying:
        details = "Retrying";
        break;
    default:
        break;
    }
    if (!participant.activity.empty()) {
        if (!details.empty())
            details += u8" \u00b7 ";
        details += participant.activity;
    }
    const float activityHeight = details.empty() ? 0.0f : lineHeight;
    const ImVec2 rowSize(ImGui::GetContentRegionAvail().x, nameRowHeight + activityHeight);
    ImGui::PushID(participant.id);
    if (participant.self) {
        ImGui::Dummy(rowSize);
        if (microphoneMuted || speaking || streaming) {
            ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                      ImGui::GetColorU32(streaming         ? streamingRow
                                                                         : microphoneMuted ? mutedRoomRow
                                                                                           : activeRoomRow),
                                                      ImGui::GetStyle().FrameRounding);
        }
    } else {
        if (roomRowButton("##participant", rowSize, speaking, microphoneMuted, streaming))
            ImGui::OpenPopup("Participant audio");
    }
    const auto begin = ImGui::GetItemRectMin();
    const auto end = ImGui::GetItemRectMax();
    if (frame && streaming && !participant.self && ImGui::IsItemHovered()) {
        if (frame->hoverStream != participant.origin) {
            frame->hoverStream = participant.origin;
            frame->hoverStreamTexture.frame.reset();
            frame->previousHoverSnapshot = frame->view.screen.snapshot;
            chat.requestScreenAction(frame->view.roomCode,
                                     {ScreenCommand::Action::Snapshot, {}, participant.origin});
        }
        frame->hoverStreamAnchor = begin;
        frame->hoverStreamUntil = ImGui::GetTime() + 0.32;
    }
    const auto padding = ImGui::GetStyle().FramePadding;
    const auto name = participant.self ? participant.name + " (you)" : participant.name;
    const float nameY = begin.y + (nameRowHeight - lineHeight) * 0.5f;
    const float markerWidth = avatarSize + ImGui::GetStyle().ItemInnerSpacing.x + 4.0f;
    const bool watching = frame && frame->view.screen.sharing && !participant.self &&
                          std::find(frame->view.screen.viewers.begin(), frame->view.screen.viewers.end(),
                                    participant.origin) != frame->view.screen.viewers.end();
    const char* status = watching                            ? "Watching"
                         : streaming                         ? "Streaming"
                         : inactive                          ? "inactive"
                         : (microphoneMuted || mutedLocally) ? "Muted"
                                                             : "";
    const auto statusLabel =
        fitLabel(status, std::max(0.0f, rowSize.x - 2 * padding.x - markerWidth - 28.0f));
    const float statusWidth = ImGui::CalcTextSize(statusLabel.c_str()).x;
    const auto label = fitLabel(name, rowSize.x - 2 * padding.x - markerWidth - statusWidth -
                                          (statusWidth > 0 ? ImGui::GetStyle().ItemInnerSpacing.x : 0.0f));
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddText(ImVec2(begin.x + padding.x + markerWidth, nameY), ImGui::GetColorU32(ImGuiCol_Text),
                  label.c_str());
    if (activityHeight > 0) {
        const auto activity = fitLabel(details, rowSize.x - 2 * padding.x - markerWidth);
        draw->AddText(ImVec2(begin.x + padding.x + markerWidth, nameY + lineHeight),
                      ImGui::GetColorU32(ImGuiCol_TextDisabled), activity.c_str());
    }
    if (statusWidth > 0) {
        draw->AddText(ImVec2(end.x - padding.x - statusWidth, nameY),
                      ImGui::GetColorU32(watching    ? accent
                                         : streaming ? streamingText
                                         : inactive  ? inactiveColor
                                                     : mutedText),
                      statusLabel.c_str());
    }
    const ImU32 ring = speaking                            ? ImGui::GetColorU32(accent)
                       : inactive                          ? ImGui::GetColorU32(inactiveColor)
                       : (microphoneMuted || mutedLocally) ? ImGui::GetColorU32(mutedText)
                                                           : 0;
    drawRoomAvatar(*draw, ImVec2(begin.x + padding.x + 2.0f, begin.y + (nameRowHeight - avatarSize) * 0.5f),
                   avatarSize, frame ? roomAvatarTexture(chat, *frame, participant.origin) : 0,
                   participant.name, ring);
    if (!participant.self && ImGui::IsPopupOpen("Participant audio")) {
        ImGui::SetNextWindowSize(ImVec2(310, 0), ImGuiCond_Appearing);
        if (ImGui::BeginPopup("Participant audio")) {
            const auto title = fitLabel(participant.name, ImGui::GetContentRegionAvail().x);
            ImGui::TextUnformatted(title.c_str());
            if (title != participant.name)
                ImGui::SetItemTooltip("%s", participant.name.c_str());
            menuSection("Local audio");
            bool changed = compactCheckbox("Mute on this device", audio.muted);
            menuField("Voice volume");
            changed |= gainSlider("##participant-voice", audio.volumeDb);
            menuField("Soundboard volume");
            changed |= gainSlider("##participant-soundboard", audio.soundboardVolumeDb);
            if (changed)
                chat.setParticipantAudio(participant.id, audio);
            if (!participant.origin.empty()) {
                menuSection("Contact");
                const bool saved =
                    !participant.fingerprint.empty() &&
                    std::any_of(form.contacts.begin(), form.contacts.end(), [&](const auto& entry) {
                        return entry.invite.fingerprint == participant.fingerprint;
                    });
                ImGui::BeginDisabled(saved || form.offerToSend.has_value());
                if (ImGui::Button(saved ? "In contacts" : "Add contact", ImVec2(-FLT_MIN, 0))) {
                    const auto id = quic::makeMessageOrigin();
                    if (!id.empty()) {
                        form.offerToSend = RoomForm::ContactOffer{{false, id, participant.origin, {}},
                                                                  participant.name,
                                                                  std::chrono::steady_clock::now() +
                                                                      std::chrono::minutes(1)};
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::EndDisabled();
            }
            if (streaming) {
                menuSection("Screen share");
                if (ImGui::Button("Watch stream", ImVec2(-FLT_MIN, 0))) {
                    chat.requestScreenAction(frame->view.roomCode,
                                             {ScreenCommand::Action::Watch, {}, participant.origin});
                    frame->stream.requestedStream = participant.origin;
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
    }
    ImGui::PopID();
}

/// @brief Releases the image viewer texture and clears its selection.
void clearFocusedImage(ChatFrame& frame) {
    if (frame.focusedImageTexture.id)
        glDeleteTextures(1, &frame.focusedImageTexture.id);
    frame.focusedImageTexture = {};
    frame.focusedImage.reset();
    frame.openImageViewer = false;
}

/// @brief Releases attachment playback and image viewer state.
void clearAttachmentMedia(ChatFrame& frame) {
    frame.attachmentVideo.stop();
    frame.videoRow = 0;
    frame.videoError.clear();
    for (const auto& entry : frame.thumbnails) {
        if (entry.second.id)
            glDeleteTextures(1, &entry.second.id);
    }
    frame.thumbnails.clear();
    for (const auto& entry : frame.roomAvatars)
        if (entry.second.texture.id)
            glDeleteTextures(1, &entry.second.texture.id);
    frame.roomAvatars.clear();
    clearFocusedImage(frame);
}

/// @brief Uploads an attachment preview when its source changes.
void updateAttachmentTexture(AttachmentTexture& texture, const ChatAttachment& attachment,
                             const std::wstring& path, unsigned extent = 640) {
    const auto previewStamp = std::hash<std::string_view>{}(attachment.jpeg);
    if (texture.lastUsed && texture.path == path && texture.previewStamp == previewStamp) {
        texture.lastUsed = ImGui::GetFrameCount();
        return;
    }
    texture.lastUsed = ImGui::GetFrameCount();
    texture.path = path;
    texture.previewStamp = previewStamp;
    std::shared_ptr<const ScreenFrame> image;
    if (!path.empty())
        image = loadAttachmentImage(path, extent);
    if (!image && !attachment.jpeg.empty()) {
        if (auto codec = createScreenCodec())
            image = decodeScreenFrame(*codec.get(), attachment.jpeg, 112, 112);
    }
    if (!image)
        return;
    if (!texture.id)
        glGenTextures(1, &texture.id);
    glBindTexture(GL_TEXTURE_2D, texture.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, image->width, image->height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 image->pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    texture.aspect = static_cast<float>(image->width) / image->height;
}

/// @brief Looks up or uploads a participant thumbnail for rendering.
GLuint roomAvatarTexture(ChatWindow& chat, ChatFrame& frame, std::string_view origin) {
    auto jpeg = chat.avatarForOrigin(origin, true);
    if (!jpeg)
        return 0;
    if (frame.roomAvatars.size() >= 256 &&
        frame.roomAvatars.find(std::string(origin)) == frame.roomAvatars.end()) {
        const auto stale = std::min_element(
            frame.roomAvatars.begin(), frame.roomAvatars.end(), [](const auto& left, const auto& right) {
                return left.second.texture.lastUsed < right.second.texture.lastUsed;
            });
        if (stale->second.texture.id)
            glDeleteTextures(1, &stale->second.texture.id);
        frame.roomAvatars.erase(stale);
    }
    auto& avatar = frame.roomAvatars[std::string(origin)];
    if (avatar.jpeg != jpeg) {
        if (avatar.texture.id)
            glDeleteTextures(1, &avatar.texture.id);
        avatar.texture = {};
        avatar.jpeg = std::move(jpeg);
        ChatAttachment thumbnail;
        thumbnail.jpeg = *avatar.jpeg;
        updateAttachmentTexture(avatar.texture, thumbnail, {});
    }
    avatar.texture.lastUsed = ImGui::GetFrameCount();
    return avatar.texture.id;
}

constexpr char imageViewerTitle[] = "Image preview";

/// @brief Renders the appropriate file, image, or video attachment controls.
void drawAttachment(ChatWindow& chat, ChatFrame& frame, const ChatAttachment& attachment, float bodyWidth) {
    const auto& view = frame.view;
    const auto file = std::find_if(view.files.begin(), view.files.end(), [&](const SharedFileView& entry) {
        return entry.hash == attachment.hash;
    });
    const bool present = file != view.files.end() && file->onDevice;
    const auto kind = attachmentMedia(attachment.name);
    const auto id = ImGui::GetID("Video preview");
    const bool playing =
        kind == AttachmentMedia::Video && frame.videoRow == id && frame.attachmentVideo.active();
    ImGui::TextWrapped("%s", attachment.name.c_str());
    const bool showMedia = kind != AttachmentMedia::File &&
                           (!attachment.jpeg.empty() || present || kind == AttachmentMedia::Video);
    if (showMedia) {
        const float width = std::clamp(bodyWidth, 1.0f, 340.0f);
        const float height = kind == AttachmentMedia::Video ? width * 9.0f / 16.0f : std::min(width, 200.0f);
        const ImVec2 mediaArea(width, height);
        const auto start = ImGui::GetCursorScreenPos();
        const ImVec2 end(start.x + width, start.y + height);
        constexpr float previewRounding = 7.0f;
        bool hasImageButton = false;
        if (ImGui::IsRectVisible(mediaArea)) {
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(start, end, ImGui::GetColorU32(ImVec4(0.06f, 0.07f, 0.07f, 1)),
                                previewRounding);
            if (!playing) {
                auto& texture = frame.thumbnails[attachment.hash];
                updateAttachmentTexture(texture, attachment,
                                        present && kind == AttachmentMedia::Image ? file->localPath
                                                                                  : std::wstring{});
                if (texture.id) {
                    const float mediaWidth = std::min(width, height * texture.aspect);
                    const float mediaHeight = mediaWidth / texture.aspect;
                    const ImVec2 pos(start.x + (width - mediaWidth) / 2,
                                     start.y + (height - mediaHeight) / 2);
                    const ImVec2 imageEnd(pos.x + mediaWidth, pos.y + mediaHeight);
                    draw->AddImage(static_cast<ImTextureID>(texture.id), pos, imageEnd);
                    if (kind == AttachmentMedia::Image) {
                        hasImageButton = true;
                        if (ImGui::InvisibleButton("Open image", mediaArea, ImGuiButtonFlags_EnableNav)) {
                            clearFocusedImage(frame);
                            frame.focusedImage = attachment;
                            frame.openImageViewer = true;
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                            draw->AddRectFilled(start, end, IM_COL32(255, 255, 255, 25), previewRounding);
                            draw->AddRect(start, end, ImGui::GetColorU32(accent), previewRounding);
                        }
                    }
                } else {
                    const char* label =
                        kind == AttachmentMedia::Video ? "Video attachment" : "Image attachment";
                    const auto labelSize = ImGui::CalcTextSize(label);
                    draw->AddText(
                        ImVec2(start.x + (width - labelSize.x) / 2, start.y + (height - labelSize.y) / 2),
                        ImGui::GetColorU32(ImGuiCol_TextDisabled), label);
                }
            }
        }
        if (!hasImageButton)
            ImGui::Dummy(mediaArea);
        if (present && kind == AttachmentMedia::Video && !file->localPath.empty()) {
            if (ImGui::SmallButton(playing ? "Stop video" : "Play video")) {
                frame.videoError.clear();
                if (playing)
                    frame.attachmentVideo.stop();
                else if (frame.attachmentVideo.start(file->localPath))
                    frame.videoRow = id;
                else {
                    frame.videoRow = id;
                    frame.videoError = "This video could not be played.";
                }
            }
            if (frame.attachmentVideo.active() && frame.videoRow == id) {
                const auto* draw = ImGui::GetWindowDrawList();
                const auto update = [](ImVec2 min, ImVec2 max) {
                    return RECT{static_cast<LONG>(min.x), static_cast<LONG>(min.y), static_cast<LONG>(max.x),
                                static_cast<LONG>(max.y)};
                };
                frame.attachmentVideo.place(update(start, end),
                                            update(draw->GetClipRectMin(), draw->GetClipRectMax()));
            }
            if (frame.videoRow == id && !frame.videoError.empty())
                ImGui::TextDisabled("%s", frame.videoError.c_str());
        }
    }
    if (present) {
        if (ImGui::SmallButton("Show in Explorer"))
            chat.requestFileAction(view.roomCode, FileAction::Open, attachment.hash);
    } else if (file != view.files.end() && file->downloading) {
        const float fraction =
            file->size ? static_cast<float>(static_cast<double>(file->received) / file->size) : 0;
        const auto text = std::to_string(static_cast<int>(std::clamp(fraction, 0.0f, 1.0f) * 100)) + "%";
        ImGui::ProgressBar(fraction, ImVec2(std::min(ImGui::GetContentRegionAvail().x, 240.0f), 0),
                           text.c_str());
        if (ImGui::SmallButton("Cancel download"))
            chat.requestFileAction(view.roomCode, FileAction::CancelDownload, attachment.hash);
    } else if (file != view.files.end() && file->available) {
        if (ImGui::SmallButton(file->retryDownload ? "Retry download" : "Download")) {
            chat.requestFileAction(view.roomCode, FileAction::Download, attachment.hash);
        }
    } else {
        ImGui::TextDisabled("File currently unavailable");
    }
}

/// @brief Displays the selected image and closes on a background click.
void drawImageViewer(ChatFrame& frame) {
    if (frame.openImageViewer) {
        ImGui::OpenPopup(imageViewerTitle);
        frame.openImageViewer = false;
    }
    if (!ImGui::IsPopupOpen(imageViewerTitle)) {
        if (frame.focusedImage)
            clearFocusedImage(frame);
        return;
    }
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x - 48.0f, viewport->Size.y - 48.0f), ImGuiCond_Always);
    ImGui::PushFont(nullptr, 26.0f);
    bool open = true;
    const bool visible = ImGui::BeginPopupModal(imageViewerTitle, &open,
                                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                                                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar |
                                                    ImGuiWindowFlags_NoBackground);
    ImGui::PopFont();
    if (visible) {
        bool dismiss = !ImGui::IsWindowAppearing() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        if (const auto& attachment = frame.focusedImage) {
            const auto file = std::find_if(frame.view.files.begin(), frame.view.files.end(),
                                           [&](const SharedFileView& entry) {
                                               return entry.hash == attachment->hash && entry.onDevice;
                                           });
            auto& texture = frame.focusedImageTexture;
            updateAttachmentTexture(texture, *attachment,
                                    file == frame.view.files.end() ? std::wstring{} : file->localPath, 2048);
            if (texture.id) {
                const auto area = ImGui::GetContentRegionAvail();
                const float width = std::min(area.x, area.y * texture.aspect);
                const float height = width / texture.aspect;
                const auto cursor = ImGui::GetCursorScreenPos();
                const ImVec2 start(cursor.x + (area.x - width) / 2, cursor.y + (area.y - height) / 2);
                dismiss =
                    dismiss && !ImGui::IsMouseHoveringRect(start, ImVec2(start.x + width, start.y + height));
                if (!dismiss) {
                    ImGui::SetCursorScreenPos(start);
                    ImGui::Image(static_cast<ImTextureID>(texture.id), ImVec2(width, height));
                }
            } else {
                ImGui::TextDisabled("Image unavailable");
            }
        } else {
            dismiss = true;
        }
        if (dismiss) {
            ImGui::CloseCurrentPopup();
            open = false;
        }
        ImGui::EndPopup();
    }
    if (!open)
        clearFocusedImage(frame);
}

struct ChatLink {
    std::size_t begin;
    std::size_t end;
};

/// @brief Identifies links in a chat message for interactive rendering.
std::vector<ChatLink> findChatLinks(std::string_view text, std::size_t offset) {
    std::vector<ChatLink> links;
    constexpr std::string_view breaks = " \t\r\n\v\f<>\"'`";
    constexpr std::string_view delimiters = " \t\r\n\v\f<>\"'`([{";
    for (auto begin = offset; begin < text.size(); ++begin) {
        if (begin != offset && delimiters.find(text[begin - 1]) == std::string_view::npos)
            continue;
        const auto remaining = text.substr(begin);
        std::size_t schemeLength = 0;
        if (remaining.size() >= 8 && _strnicmp(remaining.data(), "https://", 8) == 0)
            schemeLength = 8;
        else if (remaining.size() >= 7 && _strnicmp(remaining.data(), "http://", 7) == 0)
            schemeLength = 7;
        else
            continue;

        auto url = remaining.substr(0, remaining.find_first_of(breaks));
        const auto candidateSize = url.size();
        int parentheses = 0, brackets = 0, braces = 0;
        for (const char ch : url) {
            parentheses += (ch == '(') - (ch == ')');
            brackets += (ch == '[') - (ch == ']');
            braces += (ch == '{') - (ch == '}');
        }
        while (url.size() > schemeLength) {
            const auto ch = url.back();
            if (ch == ')' && parentheses < 0)
                ++parentheses;
            else if (ch == ']' && brackets < 0)
                ++brackets;
            else if (ch == '}' && braces < 0)
                ++braces;
            else if (std::string_view(".,;:!?").find(ch) == std::string_view::npos)
                break;
            url.remove_suffix(1);
        }
        const auto rest = url.substr(schemeLength);
        const auto authority = rest.substr(0, rest.find_first_of("/?#"));
        if (!authority.empty() && authority.find('@') == std::string_view::npos &&
            url.find('\\') == std::string_view::npos &&
            std::none_of(url.begin(), url.end(), [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; })) {
            links.push_back({begin, begin + url.size()});
        }
        begin += candidateSize - 1;
    }
    return links;
}

/// @brief Opens an allowed chat URL through the operating system.
bool openChatLink(std::string_view url) {
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(),
                                            static_cast<int>(url.size()), nullptr, 0);
    if (!length)
        return false;
    std::wstring target(length, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), static_cast<int>(url.size()),
                             target.data(), length))
        return false;
    return reinterpret_cast<INT_PTR>(
               ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

/// @brief Lays out chat text with clickable links and emoji.
void drawChatText(std::string_view text, float width, ChatWindow* chat, std::vector<MentionRange> mentions,
                  ImFont* bold) {
    const auto links = findChatLinks(text, 0);
    mentions.erase(std::remove_if(mentions.begin(), mentions.end(),
                                  [&](const auto& mention) {
                                      return std::any_of(links.begin(), links.end(), [&](const auto& link) {
                                          return mention.begin < link.end && link.begin < mention.end;
                                      });
                                  }),
                   mentions.end());
    bool containsEmoji = false;
    for (const char *start = text.data(), *end = start + text.size(); start < end;) {
        unsigned codepoint = 0;
        start += std::max(1, ImTextCharFromUtf8(&codepoint, start, end));
        if (isChatEmoji(codepoint)) {
            containsEmoji = true;
            break;
        }
    }
    if (links.empty() && !containsEmoji && mentions.empty()) {
        ImGui::TextUnformatted(text.data(), text.data() + text.size());
        return;
    }

    const auto origin = ImGui::GetCursorScreenPos();
    const float lineHeight = ImGui::GetTextLineHeight();
    auto* draw = ImGui::GetWindowDrawList();
    auto link = links.begin();
    auto mention = mentions.begin();
    const auto textSize = ImGui::GetFontSize();
    const auto measure = [&](std::size_t first, std::size_t last, bool emphasized) {
        auto* font = emphasized && bold ? bold : ImGui::GetFont();
        return font->CalcTextSizeA(textSize, FLT_MAX, 0.0f, text.data() + first, text.data() + last).x;
    };
    float y = origin.y;
    for (std::size_t lineStart = 0; lineStart < text.size(); y += lineHeight) {
        const auto newline = text.find('\n', lineStart);
        const auto segmentEnd = std::min(newline, text.size());
        const auto* begin = text.data() + lineStart;
        const auto* end = text.data() + segmentEnd;
        const auto* wrap = ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), begin, end, width);
        if (wrap == begin && begin < end) {
            unsigned int codepoint = 0;
            wrap += std::max(1, ImTextCharFromUtf8(&codepoint, begin, end));
        }
        auto lineEnd = static_cast<std::size_t>(wrap - text.data());
        if (bold && !mentions.empty()) {
            float length = measure(lineStart, lineEnd, false);
            for (auto style = mention; style != mentions.end() && style->begin < lineEnd; ++style) {
                const auto first = std::max(lineStart, style->begin);
                const auto last = std::min(lineEnd, style->end);
                if (first < last)
                    length += measure(first, last, true) - measure(first, last, false);
            }
            if (length > width && lineEnd > lineStart) {
                const auto whitespace = text.find_last_of(" \t", lineEnd - 1);
                if (whitespace != std::string_view::npos && whitespace > lineStart)
                    lineEnd = whitespace;
            }
        }
        float x = origin.x;
        for (auto pos = lineStart; pos < lineEnd;) {
            while (link != links.end() && link->end <= pos)
                ++link;
            while (mention != mentions.end() && mention->end <= pos)
                ++mention;
            const bool clickable = link != links.end() && link->begin <= pos;
            const bool emphasized = mention != mentions.end() && mention->begin <= pos;
            const auto linkStop = std::min(lineEnd, link == links.end() ? lineEnd
                                                    : clickable         ? link->end
                                                                        : link->begin);
            const auto stop = std::min(linkStop, mention == mentions.end() ? lineEnd
                                                 : emphasized              ? mention->end
                                                                           : mention->begin);
            const float length = measure(pos, stop, emphasized);
            auto color = ImGui::GetColorU32(ImGuiCol_Text);
            if (clickable) {
                ImGui::SetCursorScreenPos(ImVec2(x, y));
                ImGui::PushID(static_cast<int>(pos));
                if (ImGui::InvisibleButton("Open web link", ImVec2(std::max(1.0f, length), lineHeight),
                                           ImGuiButtonFlags_EnableNav)) {
                    if (!openChatLink(text.substr(link->begin, link->end - link->begin)) && chat) {
                        chat->setStatus("Could not open the link in your browser.");
                    }
                }
                ImGui::PopID();
                const bool hovered = ImGui::IsItemHovered();
                if (hovered)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                color = ImGui::GetColorU32(hovered ? streamingText : accent);
                draw->AddLine(ImVec2(x, y + lineHeight), ImVec2(x + length, y + lineHeight), color);
            }
            if (emphasized && bold) {
                draw->AddText(bold, textSize, ImVec2(x, y), color, text.data() + pos, text.data() + stop);
            } else if (emphasized) {
                draw->AddText(ImVec2(x, y), color, text.data() + pos, text.data() + stop);
                draw->AddText(ImVec2(x + 0.55f, y), color, text.data() + pos, text.data() + stop);
            } else if (!containsEmoji || clickable) {
                draw->AddText(ImVec2(x, y), color, text.data() + pos, text.data() + stop);
            } else {
                const char* segment = text.data() + pos;
                const char* end = text.data() + stop;
                const char* plain = segment;
                float segmentX = x;
                while (segment < end) {
                    unsigned codepoint = 0;
                    const auto next = segment + std::max(1, ImTextCharFromUtf8(&codepoint, segment, end));
                    if (isChatEmoji(codepoint)) {
                        if (const auto texture = emojiTexture(std::string_view(segment, next - segment))) {
                            if (plain < segment)
                                draw->AddText(ImVec2(segmentX, y), color, plain, segment);
                            segmentX += ImGui::CalcTextSize(plain, segment).x;
                            const float advance = ImGui::CalcTextSize(segment, next).x;
                            const float size = std::min(advance, lineHeight);
                            const float left = segmentX + (advance - size) * 0.5f;
                            const float top = y + (lineHeight - size) * 0.5f;
                            draw->AddImage(static_cast<ImTextureID>(texture), ImVec2(left, top),
                                           ImVec2(left + size, top + size));
                            segmentX += advance;
                            plain = next;
                        }
                    }
                    segment = next;
                }
                if (plain < end)
                    draw->AddText(ImVec2(segmentX, y), color, plain, end);
            }
            x += length;
            pos = stop;
        }
        lineStart = lineEnd;
        while (lineStart < segmentEnd && (text[lineStart] == ' ' || text[lineStart] == '\t'))
            ++lineStart;
        if (lineStart == newline)
            ++lineStart;
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(0, y - origin.y));
}

struct ChatMessageParts {
    std::string_view sender;
    std::string_view body;
};

ChatMessageParts splitChatMessage(const ChatMessage& message) {
    const std::string_view text(message.text);
    if (text.empty() || text.front() != '<')
        return {{}, text};
    const auto separator = message.sender.empty() ? text.find("> ") : message.sender.size() + 1;
    if (separator <= 1 || separator >= text.size() || text.substr(separator, 2) != "> ")
        return {{}, text};
    return {text.substr(1, separator - 1), text.substr(separator + 2)};
}

/// @brief Builds a short text preview of a chat message or attachment.
std::string chatExcerptLabel(std::string_view excerpt) {
    const auto separator = excerpt.find("> ");
    if (excerpt.empty() || excerpt.front() != '<' || separator == std::string_view::npos || separator <= 1) {
        return std::string(excerpt);
    }
    return std::string(excerpt.substr(1, separator - 1)) + ": " + std::string(excerpt.substr(separator + 2));
}

/// @brief Checks whether adjacent messages can share an author header.
bool continuesChatGroup(const ChatMessage& previous, std::string_view previousSender,
                        const ChatMessage& message, std::string_view sender) {
    if (sender.empty() || sender != previousSender || !previous.recordedAt || !message.recordedAt)
        return false;
    if (!previous.senderOrigin.empty() && !message.senderOrigin.empty() &&
        previous.senderOrigin != message.senderOrigin) {
        return false;
    }
    const auto seconds = std::difftime(*message.recordedAt, *previous.recordedAt);
    return seconds >= 0 && seconds <= 60;
}

/// @brief Renders a message group's avatar, name, and time.
void drawChatHeader(const ChatMessage& message, std::string_view sender, ImFont* font, ChatWindow* chat,
                    ChatFrame* frame, float avatarSize) {
    if (sender.empty())
        return;
    if (avatarSize > 0) {
        drawRoomAvatar(*ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), avatarSize,
                       roomAvatarTexture(*chat, *frame, message.senderOrigin), sender);
        ImGui::Dummy(ImVec2(avatarSize, avatarSize));
        ImGui::SameLine();
        ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, (avatarSize - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::AlignTextToFramePadding();
        ImGui::PopStyleVar();
    }
    char timestamp[40]{};
    std::tm localTime{};
    const bool showTimestamp =
        message.recordedAt && localtime_s(&localTime, &*message.recordedAt) == 0 &&
        std::strftime(timestamp, sizeof(timestamp), u8"%H:%M \u00b7 %d.%m.%Y", &localTime) != 0;
    const auto available = ImGui::GetContentRegionAvail().x;
    const auto gap = ImGui::GetStyle().ItemSpacing.x;
    const auto timeLabel =
        showTimestamp ? fitLabel(timestamp, available - 2 * ImGui::GetFontSize() - gap) : std::string{};
    const auto timeWidth = timeLabel.empty() ? 0.0f : ImGui::CalcTextSize(timeLabel.c_str()).x + gap;
    ImGui::PushFont(font, 0.0f);
    const auto label = fitLabel(std::string(sender), available - timeWidth);
    ImGui::TextColored(accent, "%s", label.c_str());
    ImGui::PopFont();
    if (label != sender && ImGui::IsItemHovered())
        ImGui::SetTooltip("%.*s", static_cast<int>(sender.size()), sender.data());
    if (!timeLabel.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", timeLabel.c_str());
        if (timeLabel != timestamp && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", timestamp);
    }
}

/// @brief Renders a transcript row with reply and attachment controls.
void drawChatMessage(const ChatMessage& message, ChatWindow* chat = nullptr, ChatFrame* frame = nullptr,
                     ImDrawListSplitter* layers = nullptr, bool showHeader = true) {
    const auto start = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool roomMessage = frame && chat && chat->hasRoomForm();
    const auto parts = splitChatMessage(message);
    const float avatarSize = roomMessage && !parts.sender.empty() ? ImGui::GetTextLineHeight() + 6.0f : 0.0f;
    const float avatarSpace = avatarSize > 0 ? avatarSize + ImGui::GetStyle().ItemSpacing.x : 0.0f;
    const auto replyWidth =
        roomMessage ? ImGui::CalcTextSize("Reply").x + 2 * ImGui::GetStyle().FramePadding.x : 0.0f;
    const auto bodyWidth =
        std::max(1.0f, width - avatarSpace -
                           (roomMessage ? replyWidth + ImGui::GetStyle().ItemSpacing.x + 4.0f : 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 2.0f));
    if (showHeader)
        drawChatHeader(message, parts.sender, frame ? frame->authorFont : nullptr, chat, frame, avatarSize);
    if (avatarSpace > 0)
        ImGui::Indent(avatarSpace);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + bodyWidth);
    const auto reply = roomMessage ? parseChatReply(parts.body) : std::nullopt;
    if (reply)
        ImGui::TextColored(accent, "> %s", chatExcerptLabel(reply->quote).c_str());
    const auto body = reply ? reply->text : parts.body;
    const auto attachment = roomMessage && !parts.sender.empty() ? parseChatAttachment(body) : std::nullopt;
    std::vector<MentionRange> mentions;
    std::string_view localName;
    if (frame && !attachment && body.find('@') != std::string_view::npos) {
        std::vector<std::string_view> names;
        for (const auto& participant : frame->view.participants) {
            names.push_back(participant.name);
            if (participant.self)
                localName = participant.name;
        }
        mentions = findMentions(body, names);
    }
    const bool mentionedHere =
        !localName.empty() && std::any_of(mentions.begin(), mentions.end(), [&](const auto& mention) {
            return mentionPrefix(mention.name, localName) && mentionPrefix(localName, mention.name);
        });
    if (attachment)
        drawAttachment(*chat, *frame, *attachment, bodyWidth);
    else
        drawChatText(body, bodyWidth, chat, std::move(mentions), frame ? frame->authorFont : nullptr);
    ImGui::PopTextWrapPos();
    if (message.localOnly)
        ImGui::TextDisabled("Only you");
    if (avatarSpace > 0)
        ImGui::Unindent(avatarSpace);
    const auto footer = ImGui::GetCursorScreenPos();
    ImGui::PopStyleVar();
    const ImVec2 rowMin(start.x, start.y - 1.0f);
    const ImVec2 rowMax(start.x + width, footer.y - 1.0f);
    const bool hovered = layers && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                         ImGui::IsMouseHoveringRect(rowMin, rowMax);
    if (layers && (hovered || mentionedHere)) {
        auto* draw = ImGui::GetWindowDrawList();
        layers->SetCurrentChannel(draw, 0);
        auto highlight = mentionedHere ? accent : hoverRoomRow;
        highlight.w = mentionedHere ? (hovered ? 0.21f : 0.13f) : 0.55f;
        draw->AddRectFilled(rowMin, rowMax, ImGui::GetColorU32(highlight), 7.0f);
        layers->SetCurrentChannel(draw, 1);
    }
    if (roomMessage && hovered) {
        auto& layout = ImGui::GetCurrentWindow()->DC;
        const auto bounds = layout.CursorMaxPos;
        const float buttonY = rowMin.y + (rowMax.y - rowMin.y - ImGui::GetTextLineHeight()) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(rowMax.x - replyWidth - 4.0f, buttonY));
        if (ImGui::SmallButton("Reply")) {
            auto quote = describeChatMessage(message.text);
            if (quote.size() > 240) {
                std::size_t end = 237;
                while ((static_cast<unsigned char>(quote[end]) & 0xC0) == 0x80)
                    --end;
                quote.resize(end);
                quote += "...";
            }
            for (auto& ch : quote)
                if (ch == '\r' || ch == '\n' || ch == '\0')
                    ch = ' ';
            frame->replyDrafts[frame->view.activeChannel] = std::move(quote);
            frame->focusInput = true;
        }
        layout.CursorPos = footer;
        layout.CursorMaxPos = bounds;
    }
}

constexpr float unreadDotRadius = 3.5f;

bool channelRow(const RoomChannel& channel, bool selected, bool main, bool unread = false,
                float width = 0.0f) {
    ImGui::PushID(channel.id.c_str());
    const auto& style = ImGui::GetStyle();
    const ImVec2 rowSize(width > 0 ? width : ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
    const bool clicked = roomRowButton("##channel", rowSize, selected);
    const auto start = ImGui::GetItemRectMin();
    const auto end = ImGui::GetItemRectMax();
    const auto padding = style.FramePadding;
    const float y = start.y + padding.y;
    const float hashX = start.x + padding.x;
    const float nameStart = hashX + ImGui::CalcTextSize("#").x + style.ItemInnerSpacing.x;
    const float rightEdge = end.x - padding.x;
    const float right = unread ? rightEdge - 2 * unreadDotRadius - style.ItemInnerSpacing.x : rightEdge;
    const float mainX = right - ImGui::CalcTextSize("Main").x;
    const float nameEnd = main ? mainX - style.ItemInnerSpacing.x : right;
    const auto name = fitLabel(channel.name, std::max(0.0f, nameEnd - nameStart));
    auto* draw = ImGui::GetWindowDrawList();
    if (selected) {
        draw->AddRectFilled(ImVec2(start.x + 3, start.y + 6), ImVec2(start.x + 5, end.y - 6),
                            ImGui::GetColorU32(accent), 1.0f);
    }
    draw->AddText(ImVec2(hashX, y), ImGui::GetColorU32(ImGuiCol_TextDisabled), "#");
    draw->AddText(ImVec2(nameStart, y), ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
    if (unread) {
        constexpr float dotInset = 6.0f;
        draw->AddCircleFilled(ImVec2(end.x - dotInset - unreadDotRadius, (start.y + end.y) * 0.5f),
                              unreadDotRadius, ImGui::GetColorU32(accent));
    }
    if (main) {
        draw->AddText(ImVec2(mainX, y), ImGui::GetColorU32(accent), "Main");
    }
    if (name != channel.name && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", channel.name.c_str());
    ImGui::PopID();
    return clicked;
}

bool beginRoomTabs(const char* label) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, roomTabPadding);
    ImGui::PushStyleVar(ImGuiStyleVar_TabBarBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_TabSelected, roomBorder);
    const bool visible = ImGui::BeginTabBar(label, ImGuiTabBarFlags_DrawSelectedOverline);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    return visible;
}

bool beginRoomTab(const char* label, ImGuiTabItemFlags flags = ImGuiTabItemFlags_None) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, roomTabPadding);
    ImGui::PushStyleVar(ImGuiStyleVar_TabBarOverlineSize, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_TabBarBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TabDimmed, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TabHovered, hoverRoomRow);
    ImGui::PushStyleColor(ImGuiCol_TabSelected, activeRoomRow);
    ImGui::PushStyleColor(ImGuiCol_TabDimmedSelected, activeRoomRow);
    const bool visible = ImGui::BeginTabItem(label, nullptr, flags);
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(3);
    return visible;
}

/// @brief Lays out the room's channel buttons and unread indicators.
void drawRoomChannels(ChatWindow& chat, ChatFrame& frame, float width) {
    const auto& view = frame.view;
    const auto& style = ImGui::GetStyle();
    const float chipPadding =
        2 * style.FramePadding.x + ImGui::CalcTextSize("#").x + style.ItemInnerSpacing.x;
    const float mainWidth = ImGui::CalcTextSize("Main").x + style.ItemInnerSpacing.x;
    const float minHeight = ImGui::GetFrameHeight();
    const float maxHeight = std::max(minHeight, std::floor(ImGui::GetContentRegionAvail().y * 0.35f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, minHeight), ImVec2(FLT_MAX, maxHeight));
    if (ImGui::BeginChild("Room channels", ImVec2(width, 0), ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoBackground)) {
        const float rowWidth = ImGui::GetContentRegionAvail().x;
        const float rowEnd = ImGui::GetCursorScreenPos().x + rowWidth;
        bool first = true;
        for (const auto& channel : view.channels) {
            const bool unread = view.unreadChannels.count(channel.id) != 0;
            const float unreadWidth = unread ? 2 * unreadDotRadius + style.ItemInnerSpacing.x : 0.0f;
            const bool main = channel.id == view.mainChannel;
            const float labelWidth = ImGui::CalcTextSize(channel.name.c_str()).x;
            const float chipWidth =
                std::min({rowWidth, 300.0f,
                          std::ceil(chipPadding + labelWidth + unreadWidth + (main ? mainWidth : 0.0f))});
            if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x + chipWidth <= rowEnd)
                ImGui::SameLine();
            if (channelRow(channel, channel.id == view.activeChannel, main, unread, chipWidth)) {
                if (chat.selectChannel(channel.id))
                    frame.showChatTab = true;
            }
            first = false;
        }
    }
    ImGui::EndChild();
}

const char* channelConfirmationTitle(ChannelAction action) {
    return action == ChannelAction::Remove ? "Remove channel?" : "Delete local channel history?";
}

/// @brief Confirms a channel removal or local history deletion.
void drawChannelConfirmation(ChatWindow& chat, ChatFrame& frame) {
    auto& dialog = frame.channelSettings;
    if (!ImGui::BeginPopupModal(channelConfirmationTitle(dialog.pendingAction), nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
        return;
    const auto& view = frame.view;
    const auto channel = std::find_if(view.channels.begin(), view.channels.end(),
                                      [&](const auto& item) { return item.id == dialog.pendingChannel; });
    const bool available = dialog.pendingRoom == view.roomCode && channel != view.channels.end();
    const bool remove = dialog.pendingAction == ChannelAction::Remove;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 350.0f);
    if (!available)
        ImGui::TextUnformatted("This channel is no longer available.");
    else if (remove)
        ImGui::TextWrapped("Remove #%s for everyone in this room?", channel->name.c_str());
    else
        ImGui::TextWrapped("Permanently delete the saved chat history of #%s on this device?",
                           channel->name.c_str());
    ImGui::PopTextWrapPos();
    if (ImGui::Button("Cancel"))
        ImGui::CloseCurrentPopup();
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    ImGui::BeginDisabled(!available);
    if (ImGui::Button(remove ? "Remove" : "Delete history")) {
        if (remove) {
            dialog.status =
                chat.removeChannel(dialog.pendingChannel) ? nullptr : "Could not remove the channel.";
        } else {
            dialog.status = chat.deleteChannelChatHistory(dialog.pendingRoom, dialog.pendingChannel)
                                ? "Local channel history deleted."
                                : "Could not delete the local channel history.";
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

/// @brief Renders channel creation, ordering, and management controls.
void drawChannelSettings(ChatWindow& chat, ChatFrame& frame) {
    sizeSettingsModal("Channel settings", 720, 560);
    bool open = true;
    if (!beginSettingsModal("Channel settings", &open, scrollInsideModal))
        return;
    auto& dialog = frame.channelSettings;
    const auto& view = frame.view;
    constexpr char channelPayload[] = "PEARSONAL_CHANNEL";
    const auto footerHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("Channel settings content", ImVec2(0, -footerHeight))) {
        const auto listHeight = std::clamp(
            ImGui::GetContentRegionAvail().y - 5 * ImGui::GetFrameHeightWithSpacing(), 120.0f, 290.0f);
        drawMenuColumns(
            "Channel settings layout", 620,
            [&] {
                menuSection("Channel order");
                ImGui::TextDisabled("Drag a channel to move it.");
                if (ImGui::BeginChild("Manage channels", ImVec2(0, listHeight), ImGuiChildFlags_Borders)) {
                    for (const auto& channel : view.channels) {
                        if (channelRow(channel, channel.id == dialog.selected,
                                       channel.id == view.mainChannel)) {
                            dialog.selected = channel.id;
                            dialog.status = nullptr;
                        }
                        const auto top = ImGui::GetItemRectMin();
                        const auto bottom = ImGui::GetItemRectMax();
                        if (ImGui::BeginDragDropSource()) {
                            ImGui::SetDragDropPayload(channelPayload, channel.id.data(), channel.id.size(),
                                                      ImGuiCond_Once);
                            ImGui::TextUnformatted(channel.name.c_str());
                            ImGui::EndDragDropSource();
                        }
                        if (ImGui::BeginDragDropTarget()) {
                            if (const auto* drop = ImGui::AcceptDragDropPayload(
                                    channelPayload, ImGuiDragDropFlags_AcceptBeforeDelivery |
                                                        ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                                const std::string_view moved(static_cast<const char*>(drop->Data),
                                                             drop->DataSize);
                                if (moved != channel.id) {
                                    const bool after = ImGui::GetIO().MousePos.y >= (top.y + bottom.y) * 0.5f;
                                    const float y = after ? bottom.y : top.y;
                                    ImGui::GetWindowDrawList()->AddLine(ImVec2(top.x, y), ImVec2(bottom.x, y),
                                                                        ImGui::GetColorU32(accent), 2);
                                    if (drop->IsDelivery()) {
                                        dialog.status = chat.moveChannel(moved, channel.id, after)
                                                            ? nullptr
                                                            : "Could not move channel.";
                                        if (!dialog.status)
                                            dialog.selected.assign(moved);
                                    }
                                }
                            }
                            ImGui::EndDragDropTarget();
                        }
                    }
                    const auto* drag = ImGui::GetDragDropPayload();
                    if (drag && drag->IsDataType(channelPayload) &&
                        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                        constexpr float edge = 24.0f;
                        const auto y = ImGui::GetIO().MousePos.y - ImGui::GetWindowPos().y;
                        const auto bottomDistance = ImGui::GetWindowHeight() - y;
                        const float scroll = std::max(0.0f, edge - bottomDistance) - std::max(0.0f, edge - y);
                        if (scroll != 0.0f)
                            ImGui::SetScrollY(ImGui::GetScrollY() +
                                              scroll * ImGui::GetIO().DeltaTime * 14.0f);
                    }
                }
                ImGui::EndChild();
                menuSection("Add a channel");
                const float createWidth =
                    ImGui::CalcTextSize("Create").x + ImGui::GetStyle().FramePadding.x * 2;
                ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - createWidth -
                                                           ImGui::GetStyle().ItemSpacing.x));
                const bool enter =
                    ImGui::InputTextWithHint("##channel-name", "New channel name", dialog.name.data(),
                                             dialog.name.size(), ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine();
                if ((ImGui::Button("Create") || enter) && dialog.name.front()) {
                    if (chat.createChannel(dialog.name.data())) {
                        dialog.name.front() = '\0';
                        dialog.status = nullptr;
                    } else {
                        dialog.status = "Use an unused channel name of up to 30 characters.";
                    }
                }
            },
            [&] {
                menuSection("Selected channel");
                const auto selected =
                    std::find_if(view.channels.begin(), view.channels.end(),
                                 [&](const auto& channel) { return channel.id == dialog.selected; });
                if (selected == view.channels.end())
                    ImGui::TextDisabled("Select a channel to manage it.");
                else {
                    ImGui::TextWrapped("#%s", selected->name.c_str());
                    ImGui::BeginDisabled(dialog.selected == view.mainChannel);
                    if (ImGui::Button("Set as main")) {
                        dialog.status = chat.setMainChannel(dialog.selected)
                                            ? nullptr
                                            : "Could not set the main channel.";
                    }
                    ImGui::EndDisabled();
                    const auto confirm = [&](ChannelAction action) {
                        dialog.pendingRoom = view.roomCode;
                        dialog.pendingChannel = dialog.selected;
                        dialog.pendingAction = action;
                        ImGui::OpenPopup(channelConfirmationTitle(action));
                    };
                    menuSection("On this device");
                    if (ImGui::Button("Delete local history..."))
                        confirm(ChannelAction::DeleteHistory);
                    menuSection("For everyone in the room");
                    ImGui::BeginDisabled(view.channels.size() <= 1);
                    if (ImGui::Button("Remove channel..."))
                        confirm(ChannelAction::Remove);
                    ImGui::EndDisabled();
                }
                drawChannelConfirmation(chat, frame);
                if (dialog.status)
                    ImGui::TextWrapped("%s", dialog.status);
            });
    }
    ImGui::EndChild();
    ImGui::Separator();
    alignMenuActions("Done");
    if (primaryButton("Done", ImVec2(0, 0)))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

/// @brief Opens the native file chooser for attachments or profile media.
std::vector<std::wstring> chooseSharedFiles(bool multiple, const wchar_t* filter = L"All files\0*.*\0") {
    std::wstring path(32768, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = GetActiveWindow();
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.Flags =
        OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
    if (multiple)
        dialog.Flags |= OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameW(&dialog))
        return {};
    const std::wstring first(path.c_str());
    const wchar_t* name = path.c_str() + first.size() + 1;
    if (!multiple || !*name)
        return {first};
    std::vector<std::wstring> files;
    const std::filesystem::path folder(first);
    for (; *name; name += std::char_traits<wchar_t>::length(name) + 1) {
        files.push_back((folder / name).wstring());
    }
    return files;
}

/// @brief Shows a round crop and updates the crop when dragged.
void drawProfileAvatar(AttachmentTexture& texture, const std::string& path, float size, ProfileCrop crop,
                       ProfileCrop* editable) {
    const auto source = std::filesystem::u8path(path).wstring();
    if (texture.path != source) {
        if (texture.id)
            glDeleteTextures(1, &texture.id);
        texture = {};
    }
    updateAttachmentTexture(texture, {}, source, editable ? 512 : 160);
    const auto start = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    if (texture.id) {
        const auto bounds = fitProfileCrop(crop, texture.aspect);
        if (editable) {
            ImGui::InvisibleButton("Pan profile image", ImVec2(size, size));
            if (ImGui::IsItemActive() || ImGui::IsItemHovered())
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
                const auto delta = ImGui::GetIO().MouseDelta;
                crop.x -= delta.x * 2.0f * bounds.halfWidth / size;
                crop.y -= delta.y * 2.0f * bounds.halfHeight / size;
                fitProfileCrop(crop, texture.aspect);
            }
            *editable = crop;
        } else
            ImGui::Dummy(ImVec2(size, size));
        draw->AddImageRounded(
            static_cast<ImTextureID>(texture.id), start, ImVec2(start.x + size, start.y + size),
            ImVec2(crop.x - bounds.halfWidth, crop.y - bounds.halfHeight),
            ImVec2(crop.x + bounds.halfWidth, crop.y + bounds.halfHeight), IM_COL32_WHITE, size / 2);
    } else {
        draw->AddCircleFilled(ImVec2(start.x + size / 2, start.y + size / 2), size / 2,
                              ImGui::GetColorU32(ImGuiCol_FrameBgActive));
        ImGui::Dummy(ImVec2(size, size));
    }
}

/// @brief Renders the local profile picture editor and saves the selected crop.
void drawLobbyProfile(ChatWindow& chat, RoomForm& form, AttachmentTexture& avatar) {
    if (form.openProfile) {
        form.openProfile = false;
        form.profileOpen = true;
        ImGui::OpenPopup("Profile picture");
    }
    if (!form.profileOpen)
        return;
    sizeSettingsModal("Profile picture", 490, 530);
    if (!beginSettingsModal("Profile picture", &form.profileOpen, scrollInsideModal))
        return;
    const auto footerHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("Picture settings", ImVec2(0, -footerHeight))) {
        menuSection("Picture");
        if (ImGui::Button("Choose image")) {
            const auto files = chooseSharedFiles(false, L"Images\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.webp\0");
            if (!files.empty()) {
                if (loadAttachmentImage(files.front(), 128)) {
                    form.profileImage = std::filesystem::path(files.front()).u8string();
                    form.profileCrop = {};
                    form.profileError = nullptr;
                } else
                    form.profileError = "Could not load this image.";
            }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(form.profileImage.empty());
        if (ImGui::Button("Remove image")) {
            form.profileImage.clear();
            form.profileCrop = {};
        }
        ImGui::EndDisabled();
        menuSection("Crop and preview");
        constexpr float previewSize = 156;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::max(0.0f, (ImGui::GetContentRegionAvail().x - previewSize) / 2));
        drawProfileAvatar(avatar, form.profileImage, previewSize, form.profileCrop, &form.profileCrop);
        if (avatar.id) {
            ImGui::TextDisabled("Drag the image to reposition it.");
            menuField("Zoom");
            ImGui::SliderFloat("##profile-zoom", &form.profileCrop.zoom, 1.0f, 4.0f, "%.2f x",
                               ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::Button("Reset crop"))
                form.profileCrop = {};
        }
        if (form.profileError)
            ImGui::TextWrapped("%s", form.profileError);
    }
    ImGui::EndChild();
    ImGui::Separator();
    alignMenuActions("Save");
    if (primaryButton("Save", ImVec2(0, 0))) {
        auto preferences = *chat.settings();
        preferences.profileImage = form.profileImage;
        preferences.profileCrop = form.profileCrop;
        if (chat.applySettings(std::move(preferences))) {
            form.profileOpen = false;
            ImGui::CloseCurrentPopup();
        } else
            form.profileError = "Could not save your profile picture.";
    }
    ImGui::EndPopup();
}

/// @brief Renders room sounds, clip actions, and per-clip gain controls.
void drawSoundboard(ChatWindow& chat, const ChatWindow::View& view, SoundboardDialog& dialog,
                    const ImVec2& buttonMin, const ImVec2& buttonMax) {
    using Action = SoundboardDialog::Action;
    const auto saveGain = [&] {
        if (dialog.gainHash.empty())
            return;
        auto settings = *chat.settings();
        if (dialog.gainDb == 0)
            settings.soundboardGainsDb.erase(dialog.gainHash);
        else
            settings.soundboardGainsDb.insert_or_assign(dialog.gainHash, dialog.gainDb);
        if (!chat.applySettings(std::move(settings)))
            chat.setStatus("Could not save the sound volume.");
        dialog.gainHash.clear();
    };
    if (!ImGui::IsPopupOpen("Room soundboard")) {
        saveGain();
        dialog = {};
        return;
    }
    const auto setName = [&](std::string_view name) {
        dialog.name.fill('\0');
        if (validSoundName(name))
            std::copy(name.begin(), name.end(), dialog.name.begin());
        dialog.focusName = true;
    };
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14, 12));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
    const float bottom = buttonMin.y - ImGui::GetStyle().ItemSpacing.y;
    const auto* viewport = ImGui::GetMainViewport();
    const float maxHeight = std::clamp(bottom - viewport->WorkPos.y - 8.0f, 1.0f, 460.0f);
    const float right = std::min(buttonMax.x, viewport->WorkPos.x + viewport->WorkSize.x - 8.0f);
    ImGui::SetNextWindowPos(ImVec2(right, bottom), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(400, 0), ImVec2(460, maxHeight));
    if (!ImGui::BeginPopup("Room soundboard")) {
        ImGui::PopStyleVar(3);
        return;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Soundboard");
    const auto& style = ImGui::GetStyle();
    const auto addWidth = ImGui::CalcTextSize("+ Add sound").x + 2 * style.FramePadding.x;
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - addWidth);
    if (ImGui::Button("+ Add sound", ImVec2(addWidth, 0))) {
        auto paths = chooseSharedFiles(false, L"Sound clips (*.wav; *.mp3)\0*.wav;*.mp3\0");
        if (!paths.empty()) {
            dialog = {};
            dialog.action = Action::Add;
            dialog.path = std::move(paths.front());
            setName(std::filesystem::path(dialog.path).stem().u8string());
        }
    }
    if (!view.fileStatus.empty())
        ImGui::TextWrapped("%s", view.fileStatus.c_str());
    if (view.muted)
        ImGui::TextDisabled("Unmute to play sounds.");
    else if (!view.connected)
        ImGui::TextDisabled("Sounds play locally when you're alone.");
    if (dialog.action == Action::Add || dialog.action == Action::Rename) {
        menuSection(dialog.action == Action::Add ? "New sound" : "Rename sound");
        if (dialog.focusName) {
            ImGui::SetKeyboardFocusHere();
            dialog.focusName = false;
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        const bool enter = ImGui::InputTextWithHint(
            "##sound-name", "Sound name", dialog.name.data(), dialog.name.size(),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        const std::string name(dialog.name.data());
        const bool valid = validSoundName(name);
        ImGui::BeginDisabled(!valid);
        const bool save =
            primaryButton(dialog.action == Action::Add ? "Add to room" : "Save name", ImVec2(0, 0));
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool cancel = ImGui::Button("Cancel");
        if (valid && (enter || save)) {
            const auto sent =
                dialog.action == Action::Add
                    ? chat.requestFileAction(view.roomCode, FileAction::AddSound, name, dialog.path)
                    : chat.requestFileAction(view.roomCode, FileAction::RenameClip, dialog.hash + ' ' + name);
            if (sent)
                dialog = {};
        } else if (cancel) {
            dialog = {};
        }
    } else if (dialog.action == Action::Delete) {
        menuSection("Remove a sound");
        ImGui::TextWrapped("Remove \"%s\" from the room soundboard?", dialog.caption.c_str());
        const bool remove = ImGui::Button("Delete sound");
        ImGui::SameLine();
        const bool cancel = ImGui::Button("Cancel");
        if (remove)
            chat.requestFileAction(view.roomCode, FileAction::DeleteClip, dialog.hash);
        if (remove || cancel)
            dialog = {};
    }
    menuSection("Room sounds");
    const auto count =
        std::count_if(view.files.begin(), view.files.end(), [](const auto& file) { return file.soundboard; });
    if (!count) {
        ImGui::TextDisabled("No sounds added yet.");
    } else {
        const auto rowHeight = 2 * ImGui::GetFrameHeight() + style.ItemSpacing.y + 8.0f;
        const auto height = std::min((rowHeight + style.ItemSpacing.y) * count, maxHeight * 0.6f);
        const auto preferences = chat.settings();
        if (ImGui::BeginChild("Sound clips", ImVec2(0, height))) {
            const auto buttonWidth = [&](const char* text) {
                return ImGui::CalcTextSize(text).x + 2 * style.FramePadding.x;
            };
            const auto playWidth = buttonWidth("Loading");
            const auto controlsWidth =
                playWidth + buttonWidth("Rename") + buttonWidth("Delete") + 2 * style.ItemSpacing.x;
            for (const auto& file : view.files) {
                if (!file.soundboard)
                    continue;
                ImGui::PushID(file.hash.c_str());
                const auto& name = file.soundName.empty() ? file.name : file.soundName;
                const auto start = ImGui::GetCursorScreenPos();
                const auto x = ImGui::GetCursorPosX();
                const auto y = ImGui::GetCursorPosY();
                const auto width = ImGui::GetContentRegionAvail().x;
                const ImVec2 end(start.x + width, start.y + rowHeight);
                const auto rowColor = ImGui::IsMouseHoveringRect(start, end) ? hoverRoomRow : surface;
                ImGui::GetWindowDrawList()->AddRectFilled(start, end, ImGui::GetColorU32(rowColor), 8.0f);
                ImGui::SetCursorPos(ImVec2(x + 8.0f, y + 4.0f));
                const auto label = fitLabel(name, std::max(0.0f, width - controlsWidth - 24.0f));
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(label.c_str());
                if (label != name)
                    ImGui::SetItemTooltip("%s", name.c_str());
                ImGui::SameLine(x + width - controlsWidth - 8.0f);
                const bool canPlay =
                    !view.muted && (file.onDevice || (view.connected && file.available)) && !file.downloading;
                ImGui::BeginDisabled(!canPlay);
                if (ImGui::Button(file.downloading ? "Loading" : "Play", ImVec2(playWidth, 0))) {
                    chat.requestFileAction(view.roomCode, FileAction::PlayClip, file.hash);
                }
                ImGui::EndDisabled();
                if (!file.available && !file.onDevice)
                    ImGui::SetItemTooltip("No peer with this sound is reachable.");
                ImGui::SameLine();
                const bool rename = ImGui::Button("Rename");
                ImGui::SameLine();
                const bool remove = ImGui::Button("Delete");
                if (rename || remove) {
                    dialog = {};
                    dialog.action = rename ? Action::Rename : Action::Delete;
                    dialog.hash = file.hash;
                    if (rename)
                        setName(name);
                    else
                        dialog.caption = name;
                }
                ImGui::SetCursorPos(ImVec2(x + 8.0f, y + ImGui::GetFrameHeightWithSpacing() + 4.0f));
                const auto volumeLabelWidth = ImGui::CalcTextSize("Volume").x + style.ItemInnerSpacing.x;
                ImGui::SetNextItemWidth(std::max(1.0f, width - volumeLabelWidth - 16.0f));
                int gainDb =
                    dialog.gainHash == file.hash ? dialog.gainDb : preferences->soundboardGainDb(file.hash);
                if (gainSlider("Volume", gainDb)) {
                    dialog.gainHash = file.hash;
                    dialog.gainDb = gainDb;
                }
                if (dialog.gainHash == file.hash && ImGui::IsItemDeactivated())
                    saveGain();
                ImGui::SetCursorPosY(y + rowHeight + style.ItemSpacing.y);
                ImGui::Dummy(ImVec2(0, 0));
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndPopup();
    ImGui::PopStyleVar(3);
}

/// @brief Adds selected local files to the active chat draft.
void stageChatAttachments(ChatFrame& frame, std::string_view channel, std::vector<std::wstring> paths) {
    if (channel.empty() || paths.empty())
        return;
    auto& draft = frame.attachmentDrafts[std::string(channel)];
    for (auto& path : paths) {
        if (std::find(draft.begin(), draft.end(), path) == draft.end())
            draft.push_back(std::move(path));
    }
    frame.showChatTab = true;
    frame.stream.requestedStream.clear();
    frame.focusInput = true;
}

class FileDropTarget final : public IDropTarget {
public:
    explicit FileDropTarget(ChatFrame& frame) : frame(frame) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        *object = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDropTarget)
            return E_NOINTERFACE;
        *object = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++references;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --references;
        if (!remaining)
            delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* object, DWORD keys, POINTL point,
                                        DWORD* effect) override {
        paths.clear();
        room = frame.view.roomCode;
        channel = frame.view.activeChannel;
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        if (object && !frame.view.context.empty() && SUCCEEDED(object->GetData(&format, &medium))) {
            if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal) {
                const auto drop = reinterpret_cast<HDROP>(medium.hGlobal);
                const auto count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < count; ++i) {
                    const auto length = DragQueryFileW(drop, i, nullptr, 0);
                    if (!length)
                        continue;
                    std::wstring path(length + 1, L'\0');
                    if (!DragQueryFileW(drop, i, path.data(), length + 1))
                        continue;
                    path.resize(length);
                    const auto attributes = GetFileAttributesW(path.c_str());
                    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
                        paths.push_back(std::move(path));
                    }
                }
            }
            ReleaseStgMedium(&medium);
        }
        return DragOver(keys, point, effect);
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        frame.fileDragHovered = !paths.empty() && (*effect & DROPEFFECT_COPY) &&
                                !frame.view.context.empty() && frame.view.roomCode == room &&
                                !channel.empty() && frame.view.activeChannel == channel &&
                                !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        *effect = frame.fileDragHovered ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        paths.clear();
        frame.fileDragHovered = false;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject*, DWORD keys, POINTL point, DWORD* effect) override {
        DragOver(keys, point, effect);
        if (frame.fileDragHovered) {
            stageChatAttachments(frame, channel, std::move(paths));
        }
        return DragLeave();
    }

private:
    std::atomic<ULONG> references{1};
    ChatFrame& frame;
    std::string room;
    std::string channel;
    std::vector<std::wstring> paths;
};

void drawFileDropOverlay() {
    const auto* viewport = ImGui::GetMainViewport();
    auto* draw = ImGui::GetForegroundDrawList();
    const auto position = viewport->Pos;
    const auto size = viewport->Size;
    draw->AddRectFilled(position, ImVec2(position.x + size.x, position.y + size.y),
                        ImGui::GetColorU32(ImGuiCol_ModalWindowDimBg));
    const char* text = "Drop files to attach";
    const auto textSize = ImGui::CalcTextSize(text);
    const auto center = viewport->GetCenter();
    const ImVec2 half(textSize.x * 0.5f + 48.0f, textSize.y * 0.5f + 28.0f);
    const ImVec2 minimum(center.x - half.x, center.y - half.y);
    const ImVec2 maximum(center.x + half.x, center.y + half.y);
    draw->AddRectFilled(minimum, maximum, ImGui::GetColorU32(ImGuiCol_PopupBg), 14.0f);
    draw->AddRect(minimum, maximum, ImGui::GetColorU32(accent), 14.0f);
    draw->AddText(ImVec2(center.x - textSize.x * 0.5f, center.y - textSize.y * 0.5f),
                  ImGui::GetColorU32(ImGuiCol_Text), text);
}

/// @brief Registers native drag-and-drop for the main window.
bool registerFileDropTarget(GLFWwindow* window, ChatFrame& frame) {
    if (FAILED(OleInitialize(nullptr)))
        return false;
    const auto handle = glfwGetWin32Window(window);
    auto* target = new FileDropTarget(frame);
    const auto result = RegisterDragDrop(handle, target);
    target->Release();
    if (FAILED(result)) {
        OleUninitialize();
        return false;
    }
    DragAcceptFiles(handle, FALSE);
    return true;
}

std::string fileSizeLabel(std::uint64_t size) {
    if (size < 1024)
        return std::to_string(size) + " B";
    constexpr const char* units[]{"KiB", "MiB", "GiB", "TiB"};
    double amount = static_cast<double>(size) / 1024.0;
    size_t unit = 0;
    while (amount >= 1024.0 && unit + 1 < std::size(units)) {
        amount /= 1024.0;
        ++unit;
    }
    char text[32]{};
    std::snprintf(text, sizeof(text), "%.1f %s", amount, units[unit]);
    return text;
}

/// @brief Renders room files and their download or playback controls.
void drawSharedFilesList(ChatWindow& chat, const ChatWindow::View& view) {
    if (!view.fileStatus.empty())
        ImGui::TextWrapped("%s", view.fileStatus.c_str());
    if (std::none_of(view.files.begin(), view.files.end(),
                     [](const auto& file) { return !file.name.empty(); })) {
        ImGui::TextDisabled("No shared files");
        return;
    }

    for (const auto& file : view.files) {
        if (file.name.empty())
            continue;
        ImGui::PushID(file.hash.c_str());
        const auto& style = ImGui::GetStyle();
        constexpr float inset = 5.0f;
        constexpr float detailGap = 2.0f;
        const float textHeight = ImGui::GetTextLineHeight();
        const float detailsHeight = 2 * textHeight + detailGap;
        const float buttonHeight = std::max(ImGui::GetFrameHeight(), detailsHeight);
        const float rowWidth = ImGui::GetContentRegionAvail().x;
        const float rowHeight = buttonHeight + 2 * inset;
        const auto start = ImGui::GetCursorScreenPos();
        const ImVec2 end(start.x + rowWidth, start.y + rowHeight);
        const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                             ImGui::IsMouseHoveringRect(start, end);
        ImGui::GetWindowDrawList()->AddRectFilled(
            start, end, ImGui::GetColorU32(hovered ? hoverRoomRow : surface), style.FrameRounding);

        const bool open = file.onDevice && hovered;
        const bool hasButton =
            open || (!file.onDevice && !file.downloading && (file.available || file.tracked));
        const char* action = file.onDevice      ? (open ? "Open" : "On device")
                             : file.downloading ? "Downloading"
                             : file.available   ? "Download"
                             : file.tracked     ? "Locate..."
                                                : "Unavailable";
        const float buttonPadding = 2 * style.FramePadding.x;
        const float actionWidth = ImGui::CalcTextSize(action).x + (hasButton ? buttonPadding : 0.0f);
        const float reserved = file.onDevice ? std::max(ImGui::CalcTextSize("On device").x,
                                                        ImGui::CalcTextSize("Open").x + buttonPadding)
                                             : actionWidth;
        const float nameWidth = std::max(0.0f, rowWidth - reserved - style.ItemSpacing.x - 2 * inset);
        const float labelTop = start.y + (rowHeight - detailsHeight) * 0.5f;
        const float labelLeft = start.x + inset;
        ImGui::SetCursorScreenPos(ImVec2(labelLeft, labelTop));
        const auto name = fitLabel(file.name, nameWidth);
        ImGui::TextUnformatted(name.c_str());
        if (name != file.name && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", file.name.c_str());
        ImGui::SetCursorScreenPos(ImVec2(labelLeft, labelTop + textHeight + detailGap));
        if (file.downloading) {
            const float fraction =
                file.size ? static_cast<float>(static_cast<double>(file.received) / file.size) : 0.0f;
            ImGui::ProgressBar(fraction, ImVec2(std::max(1.0f, nameWidth), textHeight), "");
        } else {
            ImGui::TextDisabled("%s", fileSizeLabel(file.size).c_str());
        }

        const float actionTop = hasButton ? start.y + inset : start.y + (rowHeight - textHeight) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(end.x - actionWidth - inset, actionTop));
        if (!hasButton) {
            ImGui::TextDisabled("%s", action);
        } else if (ImGui::Button(action, ImVec2(actionWidth, buttonHeight))) {
            if (open) {
                chat.requestFileAction(view.roomCode, FileAction::Open, file.hash);
            } else if (file.available) {
                chat.requestFileAction(view.roomCode, FileAction::Download, file.hash);
            } else {
                auto paths = chooseSharedFiles(false);
                if (!paths.empty())
                    chat.requestFileAction(view.roomCode, FileAction::Locate, file.hash,
                                           std::move(paths.front()));
            }
        }
        if (!file.onDevice && !file.downloading && file.available &&
            ImGui::BeginPopupContextItem("Local file")) {
            if (ImGui::MenuItem("Locate existing file...")) {
                auto paths = chooseSharedFiles(false);
                if (!paths.empty())
                    chat.requestFileAction(view.roomCode, FileAction::Locate, file.hash,
                                           std::move(paths.front()));
            }
            ImGui::EndPopup();
        }
        ImGui::SetCursorScreenPos(start);
        ImGui::Dummy(ImVec2(rowWidth, rowHeight));
        ImGui::PopID();
    }
}

void drawSharedFiles(ChatWindow& chat, const ChatWindow::View& view) {
    const float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing();
    if (ImGui::BeginChild("Shared files", ImVec2(0, -footer)))
        drawSharedFilesList(chat, view);
    ImGui::EndChild();
    ImGui::TextDisabled("Drop files here");
    if (ImGui::Button("Select file...", ImVec2(-FLT_MIN, 0))) {
        for (auto& path : chooseSharedFiles(true)) {
            chat.requestFileAction(view.roomCode, FileAction::Share, {}, std::move(path));
        }
    }
}

constexpr float paneGripWidth = 20.0f;

/// @brief Updates the sidebar width while its divider is dragged.
float resizeRoomSidebar(ImVec2 position, float height, float width, float paneSpace, float minimum,
                        float maximum, RoomPaneLayout& layout) {
    ImGui::SetCursorScreenPos(position);
    ImGui::InvisibleButton("##resize-sidebar", ImVec2(paneGripWidth, height));
    if (ImGui::IsItemActivated())
        layout.widthAtGrab = width;
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    if (active || hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    float resized = width;
    const bool released = ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    if (released || (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))) {
        const float delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).x;
        resized = std::clamp(layout.widthAtGrab - delta, minimum, maximum);
        if (resized != width)
            layout.sidebarShare = resized / paneSpace;
    }

    const float x = std::floor(position.x + paneGripWidth * 0.5f + width - resized) + 0.5f;
    const auto color = ImGui::GetColorU32(active || hovered ? accent : roomBorder);
    ImGui::GetWindowDrawList()->AddLine(ImVec2(x, position.y), ImVec2(x, position.y + height), color);
    return resized;
}

/// @brief Selects an allowed stream quality value from a combo box.
bool screenQuality(const char* label, int& value, std::initializer_list<int> options, int maximum,
                   const char* suffix, const char* automatic = nullptr) {
    const auto text = [&](int option) {
        return option ? std::to_string(option) + suffix : std::string(automatic ? automatic : "");
    };
    bool changed = false;
    if (ImGui::BeginCombo(label, text(value).c_str())) {
        if (automatic && ImGui::Selectable(automatic, value == 0)) {
            value = 0;
            changed = true;
        }
        for (int option : options) {
            if (option <= maximum && ImGui::Selectable(text(option).c_str(), value == option)) {
                value = option;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

/// @brief Lets the user choose a capture source, video limits, and stream audio.
void drawShareSettings(ChatWindow& chat, ChatFrame& frame) {
    auto& stream = frame.stream;
    sizeSettingsModal("Share screen", 760, 450);
    bool open = true;
    if (!beginSettingsModal("Share screen", &open, scrollInsideModal))
        return;
    if (frame.view.context.empty()) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const auto footerHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("Share settings", ImVec2(0, -footerHeight))) {
        drawMenuColumns(
            "Screen share layout", 620,
            [&] {
                menuSection("Capture");
                int source = stream.shareApplication ? 1 : 0;
                menuField("Source type");
                if (ImGui::Combo("##source-type", &source, "Display\0Application\0")) {
                    stream.shareApplication = source == 1;
                    stream.shareAudio = stream.shareApplication;
                    stream.monitors = stream.shareApplication ? screenApplications() : screenMonitors();
                    stream.monitor = 0;
                }
                if (ImGui::Button("Refresh sources")) {
                    stream.monitors = stream.shareApplication ? screenApplications() : screenMonitors();
                    stream.monitor = 0;
                }
                const bool available = !stream.monitors.empty();
                if (!available)
                    ImGui::TextDisabled("No sources found.");
                ImGui::BeginDisabled(!available);
                menuField(stream.shareApplication ? "Application" : "Display");
                if (ImGui::BeginCombo("##share-source",
                                      available ? stream.monitors[stream.monitor].label.c_str() : "")) {
                    for (int i = 0; i < static_cast<int>(stream.monitors.size()); ++i) {
                        ImGui::PushID(i);
                        if (ImGui::Selectable(stream.monitors[i].label.c_str(), stream.monitor == i))
                            stream.monitor = i;
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                menuSection("Audio");
                compactCheckbox(stream.shareApplication ? "Share application audio" : "Share system audio",
                                stream.shareAudio);
                ImGui::EndDisabled();
            },
            [&] {
                menuSection("Video quality");
                const bool available = !stream.monitors.empty();
                ImGui::BeginDisabled(!available);
                if (available) {
                    const auto& display = stream.monitors[stream.monitor];
                    if (stream.shareHeight > display.height)
                        stream.shareHeight = 0;
                    const int maxFps = std::min(display.refreshRate, quic::maxStreamFps);
                    if (stream.shareFps > maxFps)
                        stream.shareFps = 0;
                    const auto nativeSize = "Native (" + std::to_string(display.width) + " x " +
                                            std::to_string(display.height) + ")";
                    const auto automaticRate = "Auto (" + std::to_string(maxFps) + " FPS)";
                    menuField("Resolution");
                    screenQuality("##share-resolution", stream.shareHeight,
                                  {360, 480, 720, 1080, 1440, 2160, 4320}, display.height, "p",
                                  nativeSize.c_str());
                    menuField("Frame rate");
                    screenQuality("##share-fps", stream.shareFps,
                                  {15, 20, 24, 30, 60}, maxFps, " FPS", automaticRate.c_str());
                }
                menuField("Bitrate limit");
                screenQuality("##share-bitrate", stream.shareBitrateMbps, {2, 4, 8, 12, 16, 24, 32}, 32,
                              " Mbit/s");
                ImGui::SetItemTooltip("Video bitrate per viewer.");
                ImGui::EndDisabled();
            });
    }
    ImGui::EndChild();
    ImGui::Separator();
    alignMenuActions("Start sharing", "Cancel");
    if (ImGui::Button("Cancel"))
        ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    ImGui::BeginDisabled(stream.monitors.empty());
    if (primaryButton("Start sharing", ImVec2(0, 0))) {
        chat.requestScreenAction(frame.view.roomCode, {ScreenCommand::Action::Start,
                                                       stream.monitors[stream.monitor].device,
                                                       {},
                                                       stream.shareHeight,
                                                       stream.shareFps,
                                                       stream.shareBitrateMbps,
                                                       stream.shareAudio});
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

struct StreamControls {
    const char* settings;
    const char* fullscreen;
    const char* picture;
    const char* stop;
    bool wrap = false;
};

bool showingPicture(const PictureInPicture& picture, const ChatWindow::View& view, bool preview) {
    return picture.window && picture.room == view.roomCode && picture.preview == preview &&
           (preview || picture.source == view.screen.watching);
}

/// @brief Destroys the auxiliary stream preview window.
void closePictureInPicture(PictureInPicture& picture) {
    if (picture.window)
        glfwDestroyWindow(picture.window);
    picture = {};
}

/// @brief Opens or closes the floating preview of the current stream.
void togglePictureInPicture(ChatWindow& chat, ChatFrame& frame, bool preview) {
    auto& stream = frame.stream;
    auto& picture = stream.picture;
    if (showingPicture(picture, frame.view, preview)) {
        closePictureInPicture(picture);
        return;
    }

    const auto* video = (preview ? frame.view.screen.preview : frame.view.screen.frame).get();
    const float aspect = video ? static_cast<float>(video->width) / video->height : 16.0f / 9.0f;
    const int width = std::max(160, static_cast<int>(std::min(460.0f, 275.0f * aspect)));
    const int height = std::max(110, static_cast<int>(std::min(275.0f, 460.0f / aspect)));
    auto* mainWindow = glfwGetCurrentContext();
    auto* window = glfwCreateWindow(width, height, "Pearsonal - Picture in picture", nullptr, mainWindow);
    if (!window) {
        chat.setStatus("Could not open picture in picture.");
        return;
    }
    closePictureInPicture(picture);
    picture = {window, frame.view.roomCode, frame.view.screen.watching, preview};
    glfwSetWindowAttrib(window, GLFW_FLOATING, GLFW_TRUE);
    glfwSetWindowAttrib(window, GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    glfwSetWindowSizeLimits(window, 160, 110, GLFW_DONT_CARE, GLFW_DONT_CARE);
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromWindow(glfwGetWin32Window(mainWindow), MONITOR_DEFAULTTONEAREST),
                        &monitor)) {
        const auto& work = monitor.rcWork;
        glfwSetWindowPos(window, std::max(work.left, work.right - width - 24),
                         std::max(work.top, work.bottom - height - 60));
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(0);
    glfwMakeContextCurrent(mainWindow);
    glfwShowWindow(window);
    if (stream.fullscreen)
        stream.toggleFullscreen = true;
}

StreamControls streamControls(float width, bool fullscreen = false, bool picture = false) {
    const auto buttonsWidth = [](const StreamControls& controls) {
        return ImGui::CalcTextSize(controls.settings).x + ImGui::CalcTextSize(controls.fullscreen).x +
               ImGui::CalcTextSize(controls.picture).x + ImGui::CalcTextSize(controls.stop).x + 8 * 8.0f +
               3 * ImGui::GetStyle().ItemSpacing.x;
    };
    const StreamControls full{"Stream settings", fullscreen ? "Exit fullscreen" : "Fullscreen",
                              picture ? "Close picture in picture" : "Picture in picture", "Stop watching"};
    if (buttonsWidth(full) <= width)
        return full;
    StreamControls compact{"Options", fullscreen ? "Exit full" : "Full", picture ? "Close PiP" : "PiP",
                           "Stop watching"};
    compact.wrap = buttonsWidth(compact) > width;
    if (compact.wrap)
        compact.stop = "Stop";
    return compact;
}

void drawFullscreenExit(StreamPanel& stream, const char* label) {
    const float width = ImGui::CalcTextSize(label).x + 2.0f * ImGui::GetStyle().FramePadding.x;
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
    if (ImGui::Button(label))
        stream.toggleFullscreen = true;
}

/// @brief Renders controls for a received stream and its playback settings.
void drawStreamControls(ChatWindow& chat, ChatFrame& frame, const StreamControls& controls) {
    const auto& view = frame.view;
    const auto& screen = view.screen;
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, 8.0f);
    if (ImGui::Button(controls.settings))
        ImGui::OpenPopup("Playback");
    if (!frame.stream.fullscreen) {
        ImGui::SameLine();
        if (ImGui::Button(controls.fullscreen)) {
            frame.stream.fullscreenPreview = false;
            frame.stream.toggleFullscreen = true;
        }
        if (controls.wrap)
            ImGui::SetItemTooltip("Fullscreen");
    }
    if (!controls.wrap || frame.stream.fullscreen)
        ImGui::SameLine();
    if (ImGui::Button(controls.picture))
        togglePictureInPicture(chat, frame, false);
    ImGui::SetItemTooltip("%s", showingPicture(frame.stream.picture, view, false) ? "Close picture in picture"
                                                                                  : "Picture in picture");
    ImGui::SameLine();
    if (ImGui::Button(controls.stop)) {
        frame.stream.requestedStream.clear();
        chat.requestScreenAction(view.roomCode, {ScreenCommand::Action::StopWatching});
    }
    if (controls.wrap)
        ImGui::SetItemTooltip("Stop watching");
    if (frame.stream.fullscreen)
        drawFullscreenExit(frame.stream, controls.fullscreen);
    ImGui::PopStyleVar();
    if (ImGui::IsPopupOpen("Playback"))
        ImGui::SetNextWindowSize(ImVec2(310, 0), ImGuiCond_Appearing);
    if (ImGui::BeginPopup("Playback")) {
        menuSection("Audio");
        int volume = screen.receiveVolumeDb;
        menuField("Stream volume");
        if (gainSlider("##stream-volume", volume)) {
            ScreenCommand command{ScreenCommand::Action::ReceiveVolume};
            command.volumeDb = volume;
            chat.requestScreenAction(view.roomCode, std::move(command));
        }
        if (const auto* offer = streamOffer(screen, screen.watching)) {
            menuSection("Video quality");
            if (screen.frame)
                ImGui::TextDisabled("Received %d x %d (%s)", screen.frame->width, screen.frame->height,
                                    screen.watchingH264 ? "H.264" : "JPEG");
            ImGui::TextDisabled("Source %d x %d at %d FPS", offer->width, offer->height, offer->fps);
            int height = screen.receiveHeight <= offer->height ? screen.receiveHeight : 0;
            const int maxFps = std::min(offer->fps, quic::maxStreamFps);
            int fps = screen.receiveFps <= maxFps ? screen.receiveFps : 0;
            menuField("Resolution");
            const bool heightChanged =
                screenQuality("##receive-resolution", height, {360, 480, 720, 1080, 1440, 2160, 4320},
                              offer->height, "p", "Source");
            menuField("Frame rate");
            const bool fpsChanged =
                screenQuality("##receive-fps", fps, {15, 20, 24, 30, 60}, maxFps, " FPS", "Auto");
            if (heightChanged || fpsChanged) {
                chat.requestScreenAction(view.roomCode,
                                         {ScreenCommand::Action::ReceiveSettings, {}, {}, height, fps});
            }
        }
        ImGui::EndPopup();
    }
}

/// @brief Renders fullscreen and floating-preview controls for the local stream.
void drawPreviewControls(ChatWindow& chat, ChatFrame& frame, float width) {
    auto& stream = frame.stream;
    const bool picture = showingPicture(stream.picture, frame.view, true);
    const char* fullscreenLabel = stream.fullscreen ? "Exit fullscreen" : "Fullscreen";
    const char* pictureLabel = picture ? "Close picture in picture" : "Picture in picture";
    if (ImGui::CalcTextSize(fullscreenLabel).x + ImGui::CalcTextSize(pictureLabel).x +
            4 * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ItemSpacing.x >
        width) {
        fullscreenLabel = stream.fullscreen ? "Exit full" : "Full";
        pictureLabel = picture ? "Close PiP" : "PiP";
    }
    if (!stream.fullscreen) {
        if (ImGui::Button(fullscreenLabel)) {
            stream.fullscreenPreview = true;
            stream.toggleFullscreen = true;
        }
        ImGui::SameLine();
    }
    if (ImGui::Button(pictureLabel))
        togglePictureInPicture(chat, frame, true);
    ImGui::SetItemTooltip("%s", picture ? "Close picture in picture" : "Picture in picture");
    if (stream.fullscreen)
        drawFullscreenExit(stream, fullscreenLabel);
}

/// @brief Uploads a video frame when its backing buffer changes.
void uploadStreamTexture(StreamTexture& texture, const std::shared_ptr<const ScreenFrame>& video) {
    if (video != texture.frame) {
        if (!texture.id)
            glGenTextures(1, &texture.id);
        glBindTexture(GL_TEXTURE_2D, texture.id);
        using GenerateMipmap = void(APIENTRY*)(GLenum);
        const auto generateMipmap = reinterpret_cast<GenerateMipmap>(glfwGetProcAddress("glGenerateMipmap"));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        generateMipmap ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        constexpr GLint clampToEdge = 0x812F;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clampToEdge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clampToEdge);
        if (texture.frame && texture.frame->width == video->width && texture.frame->height == video->height) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, video->width, video->height, GL_RGBA, GL_UNSIGNED_BYTE,
                            video->pixels.data());
        } else {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, video->width, video->height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                         video->pixels.data());
        }
        if (generateMipmap)
            generateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);
        texture.frame = video;
    }
}

void drawStreamImage(ImDrawList& drawing, const StreamTexture& texture, ImVec2 cursor, ImVec2 area);

void drawHoverStream(ChatWindow& chat, ChatFrame& frame) {
    if (frame.hoverStream.empty())
        return;
    const auto* offer = streamOffer(frame.view.screen, frame.hoverStream);
    if (!offer || ImGui::GetTime() >= frame.hoverStreamUntil) {
        frame.hoverStream.clear();
        return;
    }
    const float width = std::min(250.0f, frame.hoverStreamAnchor.x - 16.0f);
    if (width < 110.0f)
        return;
    const float height = width * 0.56f + ImGui::GetFrameHeightWithSpacing() + 17.0f;
    const float x = frame.hoverStreamAnchor.x - width - 8.0f;
    const float y =
        std::clamp(frame.hoverStreamAnchor.y, 0.0f, std::max(0.0f, ImGui::GetIO().DisplaySize.y - height));
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, surface);
    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##stream-hover-preview", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (ImGui::IsWindowHovered())
            frame.hoverStreamUntil = ImGui::GetTime() + 0.32;
        const auto& screen = frame.view.screen;
        const auto area = ImVec2(ImGui::GetContentRegionAvail().x, width * 0.56f);
        const auto start = ImGui::GetCursorScreenPos();
        ImGui::Dummy(area);
        if (screen.snapshot && screen.snapshot != frame.previousHoverSnapshot &&
            screen.snapshotSource == frame.hoverStream) {
            uploadStreamTexture(frame.hoverStreamTexture, screen.snapshot);
            drawStreamImage(*ImGui::GetWindowDrawList(), frame.hoverStreamTexture, start, area);
        } else {
            const char* label = "Stream preview";
            const auto text = ImGui::CalcTextSize(label);
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(start.x + (area.x - text.x) * 0.5f, start.y + (area.y - text.y) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_TextDisabled), label);
        }
        if (primaryButton("Watch", ImVec2(-FLT_MIN, 0))) {
            chat.requestScreenAction(frame.view.roomCode,
                                     {ScreenCommand::Action::Watch, {}, frame.hoverStream});
            frame.stream.requestedStream = frame.hoverStream;
            frame.hoverStream.clear();
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

/// @brief Fits a video texture into the available region while preserving aspect ratio.
void drawStreamImage(ImDrawList& drawing, const StreamTexture& texture, ImVec2 cursor, ImVec2 area) {
    if (area.x <= 1 || area.y <= 1)
        return;
    const auto& video = texture.frame;
    const float scale = std::min(area.x / video->width, area.y / video->height);
    const ImVec2 size(std::floor(video->width * scale), std::floor(video->height * scale));
    const ImVec2 start(std::floor(cursor.x + (area.x - size.x) / 2),
                       std::floor(cursor.y + (area.y - size.y) / 2));
    drawing.AddImage(static_cast<ImTextureID>(texture.id), start, ImVec2(start.x + size.x, start.y + size.y));
}

void drawStream(ChatFrame& frame, bool preview) {
    const auto& video = preview ? frame.view.screen.preview : frame.view.screen.frame;
    if (!video) {
        ImGui::TextDisabled("Waiting for video...");
        return;
    }
    auto& texture = preview ? frame.stream.previewTexture : frame.stream.receivedTexture;
    uploadStreamTexture(texture, video);
    drawStreamImage(*ImGui::GetWindowDrawList(), texture, ImGui::GetCursorScreenPos(),
                    ImGui::GetContentRegionAvail());
}

/// @brief Fills the monitor with video and reveals the playback controls near the bottom edge.
void drawFullscreenStream(ChatWindow& chat, ChatFrame& frame) {
    auto& stream = frame.stream;
    const auto& io = ImGui::GetIO();
    const auto size = io.DisplaySize;
    auto* drawing = ImGui::GetWindowDrawList();
    drawing->PushClipRectFullScreen();
    drawing->AddRectFilled({0, 0}, size, IM_COL32(0, 0, 0, 255));
    const auto& video = stream.fullscreenPreview ? frame.view.screen.preview : frame.view.screen.frame;
    if (video) {
        auto& texture = stream.fullscreenPreview ? stream.previewTexture : stream.receivedTexture;
        uploadStreamTexture(texture, video);
        drawStreamImage(*drawing, texture, {0, 0}, size);
    }

    const auto mouse = io.MousePos;
    const auto now = ImGui::GetTime();
    const bool mouseInside = ImGui::IsMousePosValid(&mouse) && mouse.x >= 0.0f && mouse.x < size.x &&
                             mouse.y >= 0.0f && mouse.y < size.y;
    if (mouseInside && (mouse.x != stream.fullscreenMouse.x || mouse.y != stream.fullscreenMouse.y))
        stream.fullscreenHintUntil = now + 1.8;
    stream.fullscreenMouse = mouse;

    const float margin = 16.0f;
    const float barHeight = ImGui::GetFrameHeight() + 2.0f * margin;
    const bool showControls = (mouseInside && mouse.y >= size.y - barHeight - 2.0f * margin) ||
                              ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (!showControls && mouseInside && now < stream.fullscreenHintUntil) {
        const ImVec2 center(size.x * 0.5f, size.y - 27.0f);
        drawing->AddCircleFilled(center, 16.0f, IM_COL32(24, 27, 31, 220));
        drawing->AddCircle(center, 16.0f, IM_COL32(235, 239, 242, 170));
        const ImU32 arrow = IM_COL32(245, 247, 249, 255);
        drawing->AddLine({center.x - 6, center.y - 2}, {center.x, center.y + 4}, arrow, 2.0f);
        drawing->AddLine({center.x, center.y + 4}, {center.x + 6, center.y - 2}, arrow, 2.0f);
    }
    drawing->PopClipRect();
    if (!showControls)
        return;

    ImGui::SetCursorScreenPos({margin, size.y - barHeight - margin});
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {margin, margin});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.10f, 0.83f));
    if (ImGui::BeginChild("Fullscreen controls", {std::max(1.0f, size.x - 2.0f * margin), barHeight},
                          ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar)) {
        const auto width = ImGui::GetContentRegionAvail().x;
        if (stream.fullscreenPreview)
            drawPreviewControls(chat, frame, width);
        else
            drawStreamControls(chat, frame,
                               streamControls(width, true, showingPicture(stream.picture, frame.view, false)));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

/// @brief Draws the selected stream into its auxiliary OpenGL window.
void renderPictureInPicture(GLFWwindow* mainWindow, ChatWindow& chat, StreamPanel& stream) {
    auto& picture = stream.picture;
    if (!picture.window)
        return;
    const auto video = chat.pictureInPictureFrame(picture.room, picture.source, picture.preview);
    if (!video || glfwWindowShouldClose(picture.window) ||
        glfwGetKey(picture.window, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        closePictureInPicture(picture);
        return;
    }
    int width = 0, height = 0;
    glfwGetFramebufferSize(picture.window, &width, &height);
    if (width <= 0 || height <= 0)
        return;
    auto& texture = picture.preview ? stream.previewTexture : stream.receivedTexture;
    if (*video)
        uploadStreamTexture(texture, *video);

    glfwMakeContextCurrent(picture.window);
    glViewport(0, 0, width, height);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (*video) {
        ImDrawList drawing(ImGui::GetDrawListSharedData());
        drawing._ResetForNewFrame();
        const auto size = ImVec2(static_cast<float>(width), static_cast<float>(height));
        drawing.PushClipRect(ImVec2(), size);
        drawStreamImage(drawing, texture, ImVec2(), size);
        drawing.PopClipRect();
        ImDrawData data;
        data.Valid = true;
        data.DisplaySize = size;
        data.FramebufferScale = ImVec2(1, 1);
        data.AddDrawList(&drawing);
        ImGui_ImplOpenGL3_RenderDrawData(&data);
    }
    glfwSwapBuffers(picture.window);
    glfwMakeContextCurrent(mainWindow);
}

/// @brief Runs local history searches and opens the matching transcript.
void drawChatSearch(ChatWindow& chat, ChatFrame& frame) {
    auto& search = frame.search;
    const auto& view = frame.view;
    if (search.pending.valid() &&
        search.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto results = search.pending.get();
        if (!*search.cancel) {
            search.results = std::move(results);
            search.completed = true;
        }
    }
    if (!search.open)
        return;
    sizeSettingsModal("Search chat", 640, 490);
    if (!beginSettingsModal("Search chat", &search.open, scrollInsideModal)) {
        if (!search.open)
            *search.cancel = true;
        return;
    }
    if (view.context.empty()) {
        search.open = false;
        *search.cancel = true;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const float buttonWidth = ImGui::CalcTextSize("Search").x + 2 * ImGui::GetStyle().FramePadding.x;
    ImGui::SetNextItemWidth(
        std::max(1.0f, ImGui::GetContentRegionAvail().x - buttonWidth - ImGui::GetStyle().ItemSpacing.x));
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool enter =
        ImGui::InputTextWithHint("##chat-search", "Search messages and file names", search.query.data(),
                                 search.query.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const bool running = search.pending.valid();
    ImGui::BeginDisabled(running || !search.query.front());
    const bool clicked = primaryButton("Search", ImVec2(0, 0));
    ImGui::EndDisabled();
    if ((clicked || enter) && !running && search.query.front()) {
        *search.cancel = false;
        search.completed = false;
        search.results.clear();
        search.pending = std::async(
            std::launch::async,
            [room = view.roomCode, channels = view.channels, query = std::string(search.query.data()),
             cancel = search.cancel] { return searchRoomMessages(room, channels, query, *cancel); });
    }
    menuSection("Local history");
    if (running)
        ImGui::TextDisabled("Searching local history...");
    if (search.completed && search.results.empty())
        ImGui::TextDisabled("No matches in local history.");
    if (ImGui::BeginChild("Search results")) {
        for (const auto& result : search.results) {
            const auto channel =
                std::find_if(view.channels.begin(), view.channels.end(),
                             [&](const RoomChannel& entry) { return entry.id == result.channel; });
            if (channel == view.channels.end())
                continue;
            ImGui::PushID(&result);
            const bool hit = ImGui::Selectable("##result", false, 0, ImVec2(0, ImGui::GetFrameHeight()));
            const auto bounds = ImGui::GetItemRectMin();
            const auto padding = ImGui::GetStyle().FramePadding;
            const auto label = fitLabel("#" + channel->name + "    " + chatExcerptLabel(result.excerpt),
                                        ImGui::GetItemRectSize().x - 2 * padding.x);
            ImGui::GetWindowDrawList()->AddText(ImVec2(bounds.x + padding.x, bounds.y + padding.y),
                                                ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
            if (hit) {
                auto page = loadRoomMessages(view.roomCode, result.index + 101, result.channel);
                if (page &&
                    std::any_of(page->messages.begin(), page->messages.end(),
                                [&](const ChatMessage& message) {
                                    return message.historyIndex == result.index &&
                                           describeChatMessage(message.text) == result.excerpt;
                                }) &&
                    chat.selectChannel(result.channel)) {
                    search.channel = result.channel;
                    search.context = std::move(page);
                    search.scrollTo = search.highlight = result.index;
                    frame.showChatTab = true;
                    frame.stream.requestedStream.clear();
                    search.open = false;
                    ImGui::CloseCurrentPopup();
                } else {
                    chat.setStatus("The search result is no longer available.");
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}

/// @brief Renders the channel transcript and maintains its scroll position.
void drawTranscript(ChatWindow& chat, ChatFrame& frame, bool changed, bool scrollToBottom) {
    const auto& view = frame.view;
    auto& search = frame.search;
    const bool inHistory = search.context && search.channel == view.activeChannel;
    const auto& messages = inHistory ? search.context->messages : view.messages;
    const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
    if (!inHistory && view.olderMessageIndex && ImGui::SmallButton("Load older messages"))
        chat.loadOlderMessages();
    if (messages.empty())
        ImGui::TextDisabled("No messages yet");
    const bool scrollToUnread = !inHistory && scrollToBottom && view.firstUnread.has_value();
    auto* draw = ImGui::GetWindowDrawList();
    frame.messageLayers.Split(draw, 2);
    frame.messageLayers.SetCurrentChannel(draw, 1);
    std::string_view previousSender;
    for (size_t i = 0; i < messages.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (!inHistory && view.firstUnread == i) {
            ImGui::PushStyleColor(ImGuiCol_Text, accent);
            ImGui::SeparatorText("New messages");
            ImGui::PopStyleColor();
            if (scrollToUnread)
                ImGui::SetScrollHereY(0.15f);
        }
        if (inHistory && search.highlight && messages[i].historyIndex == search.highlight) {
            ImGui::PushStyleColor(ImGuiCol_Text, accent);
            ImGui::SeparatorText("Search result");
            ImGui::PopStyleColor();
            if (search.scrollTo) {
                ImGui::SetScrollHereY(0.30f);
                search.scrollTo.reset();
            }
        }
        const auto sender = splitChatMessage(messages[i]).sender;
        const bool showHeader =
            i == 0 || !continuesChatGroup(messages[i - 1], previousSender, messages[i], sender);
        if (i && showHeader && !sender.empty())
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 8.0f);
        drawChatMessage(messages[i], &chat, &frame, &frame.messageLayers, showHeader);
        previousSender = sender;
        ImGui::PopID();
    }
    frame.messageLayers.Merge(draw);
    if (!inHistory && !scrollToUnread && (scrollToBottom || (changed && atBottom)) && !messages.empty()) {
        ImGui::SetScrollHereY(1.0f);
    }
}

/// @brief Displays attachments waiting to be sent in the current draft.
void drawPendingAttachments(std::vector<std::wstring>& paths, float height) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 4));
    const bool visible = ImGui::BeginChild("Pending attachments", ImVec2(0, height), ImGuiChildFlags_Borders);
    ImGui::PopStyleVar();
    if (visible) {
        for (auto it = paths.begin(); it != paths.end();) {
            const auto name = std::filesystem::path(*it).filename().u8string();
            const auto& style = ImGui::GetStyle();
            const float available = ImGui::GetContentRegionAvail().x;
            const float removeWidth = ImGui::CalcTextSize("x").x + 2 * style.FramePadding.x;
            const auto label = fitLabel(name, available - removeWidth - style.ItemSpacing.x);
            const auto right = ImGui::GetCursorPosX() + available - removeWidth;
            ImGui::PushID(static_cast<int>(it - paths.begin()));
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label.c_str());
            if (label != name)
                ImGui::SetItemTooltip("%s", name.c_str());
            ImGui::SameLine(right);
            const bool remove = ImGui::Button("x##remove-attachment");
            ImGui::SetItemTooltip("Remove attachment");
            ImGui::PopID();
            if (remove)
                it = paths.erase(it);
            else
                ++it;
        }
    }
    ImGui::EndChild();
}

/// @brief Sends the current message and its prepared attachments.
void submitChatDraft(ChatWindow& chat, ChatFrame& frame) {
    const auto& view = frame.view;
    bool submitted = false;
    if (frame.draft.front()) {
        const auto reply = frame.replyDrafts.find(view.activeChannel);
        const auto message = reply == frame.replyDrafts.end()
                                 ? std::string(frame.draft.data())
                                 : makeChatReply(reply->second, frame.draft.data());
        if (message.size() > quic::maxChatMessageBytes) {
            chat.setStatus("This reply is too long. Shorten it and try again.");
            return;
        }
        if (!chat.send(message, view.activeChannel)) {
            chat.setStatus("Message could not be sent. Please try again.");
            return;
        }
        frame.draft.front() = '\0';
        if (reply != frame.replyDrafts.end())
            frame.replyDrafts.erase(reply);
        submitted = true;
    }
    if (const auto pending = frame.attachmentDrafts.find(view.activeChannel);
        pending != frame.attachmentDrafts.end()) {
        auto& paths = pending->second;
        const auto count = paths.size();
        paths.erase(std::remove_if(paths.begin(), paths.end(),
                                   [&](const auto& path) {
                                       return chat.requestFileAction(view.roomCode, FileAction::Attach,
                                                                     view.activeChannel, path);
                                   }),
                    paths.end());
        submitted |= paths.size() != count;
        if (paths.empty())
            frame.attachmentDrafts.erase(pending);
        else
            chat.setStatus("Attachments could not be sent. Please try again.");
    }
    if (submitted && frame.search.context) {
        frame.search.context.reset();
        frame.stream.scrollChatToBottom = true;
    }
}

/// @brief Copies a room or invite code to the Windows clipboard.
bool copyAsciiText(HWND owner, std::string_view code) {
    const auto text = GlobalAlloc(GMEM_MOVEABLE, (code.size() + 1) * sizeof(wchar_t));
    if (!text)
        return false;
    auto* buffer = static_cast<wchar_t*>(GlobalLock(text));
    if (!buffer) {
        GlobalFree(text);
        return false;
    }
    std::copy(code.begin(), code.end(), buffer);
    buffer[code.size()] = L'\0';
    GlobalUnlock(text);

    bool copied = false;
    if (OpenClipboard(owner)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, text);
        CloseClipboard();
    }
    if (!copied)
        GlobalFree(text);
    return copied;
}

void drawHeaderText(std::string_view text, float x, float centerY) {
    if (text.empty())
        return;
    auto* font = ImGui::GetFontBaked();
    float top = FLT_MAX;
    float bottom = -FLT_MAX;
    for (const char *start = text.data(), *end = start + text.size(); start < end;) {
        unsigned codepoint = 0;
        start += std::max(1, ImTextCharFromUtf8(&codepoint, start, end));
        if (const auto* glyph = font->FindGlyph(static_cast<ImWchar>(codepoint)); glyph && glyph->Visible) {
            top = std::min(top, glyph->Y0);
            bottom = std::max(bottom, glyph->Y1);
        }
    }
    if (top > bottom)
        return;
    const float inkCenter = (top + bottom) * 0.5f * ImGui::GetFontSize() / font->Size;
    ImGui::GetWindowDrawList()->AddText(ImVec2(x, std::round(centerY - inkCenter)),
                                        ImGui::GetColorU32(ImGuiCol_Text), text.data(),
                                        text.data() + text.size());
}

/// @brief Displays direct-neighbor metrics through the network status control.
void drawConnectionQuality(const ChatWindow::View& view, float rowEnd) {
    const auto now = std::chrono::steady_clock::now();
    const char* label = "Network";
    auto color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    for (const auto& entry : view.linkQuality) {
        const auto& sample = entry.second;
        if (now - sample.sampledAt > std::chrono::seconds(6))
            continue;
        if (sample.congested() || sample.voiceStalled) {
            label = "Network: unstable";
            color = ImVec4(0.94f, 0.69f, 0.42f, 1.0f);
            break;
        }
        label = "Network: good";
        color = accent;
    }

    const auto& style = ImGui::GetStyle();
    const auto required = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2 + style.ItemSpacing.x;
    if (ImGui::GetItemRectMax().x + required <= rowEnd)
        ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    if (ImGui::SmallButton((std::string(label) + "###link-quality").c_str()))
        ImGui::OpenPopup("Link quality");
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("Show connection statistics");
    if (!ImGui::BeginPopup("Link quality"))
        return;
    menuSection("Direct neighbors");
    if (view.linkQuality.empty())
        ImGui::TextDisabled("Waiting for connection measurements.");
    else if (ImGui::BeginTable("Link statistics", 4,
                               ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Peer");
        ImGui::TableSetupColumn("Ping");
        ImGui::TableSetupColumn("Packet loss");
        ImGui::TableSetupColumn("Voice dropped");
        ImGui::TableHeadersRow();
        for (const auto& [id, sample] : view.linkQuality) {
            const auto peer =
                std::find_if(view.participants.begin(), view.participants.end(),
                             [id](const auto& member) { return !member.self && member.id == id; });
            ImGui::TableNextColumn();
            const auto name = peer == view.participants.end() ? "User-" + std::to_string(id) : peer->name;
            ImGui::TextUnformatted(fitLabel(name, 150.0f).c_str());
            ImGui::SetItemTooltip("%s", name.c_str());
            const bool recent = now - sample.sampledAt <= std::chrono::seconds(6);
            ImGui::TableNextColumn();
            if (recent)
                ImGui::Text("%u ms", sample.rttMs);
            else
                ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            if (recent && sample.lossPercent)
                ImGui::Text("%u%%", *sample.lossPercent);
            else
                ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(sample.droppedVoice));
        }
        ImGui::EndTable();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 350.0f);
        ImGui::TextDisabled("Voice dropped counts packets discarded locally before sending.");
        ImGui::PopTextWrapPos();
    }
    if (view.screen.adaptingQuality)
        ImGui::TextUnformatted("Screen share quality reduced to protect voice.");
    ImGui::EndPopup();
}

/// @brief Lays out the room header, transcript, participant list, and media controls.
int completeMention(ImGuiInputTextCallbackData* edit) {
    auto& frame = *static_cast<ChatFrame*>(edit->UserData);
    auto& mentions = frame.mentions;
    const std::string_view text(edit->Buf, edit->BufTextLen);
    const auto apply = [&](std::size_t start, std::size_t length, const std::string& name) {
        const auto insertion = name + ' ';
        if (text.size() - length + insertion.size() >= static_cast<std::size_t>(edit->BufSize))
            return false;
        edit->DeleteChars(static_cast<int>(start), static_cast<int>(length));
        edit->InsertChars(static_cast<int>(start), insertion.c_str());
        edit->CursorPos = static_cast<int>(start + insertion.size());
        edit->SelectionStart = edit->SelectionEnd = edit->CursorPos;
        mentions.clear();
        return true;
    };
    if (!mentions.pending.empty() && mentions.start) {
        const auto start = *mentions.start + 1;
        if (start <= text.size() && text[start - 1] == '@' &&
            text.substr(start, mentions.prefix.size()) == mentions.prefix &&
            apply(start, mentions.prefix.size(), mentions.pending))
            return 0;
        mentions.pending.clear();
    }

    const auto cursor = static_cast<std::size_t>(edit->CursorPos);
    const auto start = mentionStart(text, cursor);
    if (!start) {
        mentions.clear();
        return 0;
    }
    const auto prefix = text.substr(*start + 1, cursor - *start - 1);
    if (mentions.start != start || mentions.prefix != prefix) {
        mentions.selected = 0;
        mentions.scrollToSelection = true;
    }
    mentions.start = start;
    mentions.prefix = prefix;
    mentions.candidates.clear();
    for (const auto& peer : frame.view.participants) {
        if (!peer.self && !peer.origin.empty() && mentionPrefix(peer.name, prefix) &&
            std::find(mentions.candidates.begin(), mentions.candidates.end(), peer.name) ==
                mentions.candidates.end())
            mentions.candidates.push_back(peer.name);
    }
    if (mentions.candidates.empty()) {
        mentions.selected = 0;
        return 0;
    }
    const auto count = mentions.candidates.size();
    mentions.selected = std::min(mentions.selected, count - 1);
    if (edit->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
        mentions.selected =
            (mentions.selected + (edit->EventKey == ImGuiKey_UpArrow ? count - 1 : 1)) % count;
        mentions.scrollToSelection = true;
    } else if (edit->EventFlag == ImGuiInputTextFlags_CallbackCompletion) {
        apply(*start + 1, prefix.size(), mentions.candidates[mentions.selected]);
    }
    return 0;
}

void drawMentionSuggestions(ChatFrame& frame, ImVec2 min, ImVec2 max, bool inputActive) {
    auto& mentions = frame.mentions;
    constexpr char windowName[] = "##mention-suggestions";
    if (mentions.candidates.empty())
        return;
    const auto* previous = ImGui::FindWindowByName(windowName);
    const bool mouseOver = previous && ImGui::IsMouseHoveringRect(previous->Pos,
                                                                  ImVec2(previous->Pos.x + previous->Size.x,
                                                                         previous->Pos.y + previous->Size.y),
                                                                  false);
    if ((!inputActive && !mouseOver) || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        mentions.clear();
        return;
    }
    const auto& style = ImGui::GetStyle();
    const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
    const float rows = static_cast<float>(std::min<std::size_t>(mentions.candidates.size(), 5));
    const float height = (rows + 1) * rowHeight + 2.0f * style.WindowPadding.y;
    ImGui::SetNextWindowPos(ImVec2(min.x, std::max(0.0f, min.y - height - 5.0f)));
    ImGui::SetNextWindowSize(ImVec2(std::min(320.0f, std::max(190.0f, max.x - min.x)), height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, style.ChildRounding);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, surface);
    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                           ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar;
    if (ImGui::Begin(windowName, nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (ImGui::BeginChild("Names", ImVec2(0, -rowHeight), 0, ImGuiWindowFlags_NoBackground)) {
            for (std::size_t i = 0; i < mentions.candidates.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const auto& name = mentions.candidates[i];
                const auto label = fitLabel(name, ImGui::GetContentRegionAvail().x) + "###mention";
                if (ImGui::Selectable(label.c_str(), i == mentions.selected)) {
                    mentions.pending = name;
                    frame.focusInput = true;
                }
                if (i == mentions.selected && mentions.scrollToSelection)
                    ImGui::SetScrollHereY();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::TextDisabled("Tab to select");
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    mentions.scrollToSelection = false;
}

void drawChat(GLFWwindow* window, ChatWindow& chat, ChatFrame& frame, RoomForm& form, bool changed,
              bool channelChanged) {
    const auto& view = frame.view;
    const auto& style = ImGui::GetStyle();
    const auto width = ImGui::GetContentRegionAvail().x;
    const auto headerX = ImGui::GetCursorPosX();
    const bool roomMode = chat.hasRoomForm();
    const float settingsGap = std::clamp(width * 0.05f, 20.0f, 56.0f);
    const auto buttonWidth = [&](const char* text) {
        return ImGui::CalcTextSize(text).x + 2 * style.FramePadding.x;
    };
    const float controlsWidth =
        buttonWidth("Settings") +
        (roomMode ? buttonWidth("Search") + buttonWidth("Leave room") + style.ItemSpacing.x + settingsGap
                  : 0.0f) +
        (roomMode && (!view.direct || view.directInvitations) ? buttonWidth("Invite") + style.ItemSpacing.x
                                                              : 0.0f);

    constexpr char copiedLabel[] = "Copied";
    constexpr char failedLabel[] = "Copy failed";
    const auto feedbackSize = ImGui::CalcTextSize(failedLabel);
    const auto code = quic::trackerRoomCode(view.roomCode);
    const bool canCopy = roomMode && !view.direct && !code.empty();

    constexpr char homeLabel[] = u8"\u2039 Home";
    const float homeWidth = roomMode ? buttonWidth(homeLabel) + style.ItemSpacing.x : 0.0f;
    ImGui::PushFont(nullptr, 23.0f);
    const ImVec2 headerButtonSize(0.0f, ImGui::GetFrameHeight());
    ImGui::PopFont();
    if (roomMode) {
        if (ImGui::InvisibleButton(homeLabel, ImVec2(buttonWidth(homeLabel), headerButtonSize.y),
                                   ImGuiButtonFlags_EnableNav))
            frame.showLobby = true;
        const auto homeMin = ImGui::GetItemRectMin();
        const auto homeMax = ImGui::GetItemRectMax();
        const auto center = (homeMin.y + homeMax.y) * 0.5f - 2.0f;
        const auto textSize = ImGui::CalcTextSize(homeLabel);
        const auto halfHeight = std::min(textSize.y * 0.5f + 7.0f, headerButtonSize.y * 0.5f - 2.0f);
        const auto color = ImGui::IsItemActive()    ? ImGuiCol_ButtonActive
                           : ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered
                                                    : ImGuiCol_Button;
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(homeMin.x, center - halfHeight),
                                                  ImVec2(homeMax.x, center + halfHeight),
                                                  ImGui::GetColorU32(color), style.FrameRounding);
        drawHeaderText(homeLabel, homeMin.x + (homeMax.x - homeMin.x - textSize.x) * 0.5f, center);
        if (form.contactCalls.incoming()) {
            const auto corner = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(corner.x - 4.0f, center - halfHeight + 3.0f),
                                                        3.0f, ImGui::GetColorU32(accent), 12);
        }
        ImGui::SetItemTooltip("Return to the start screen. Stay connected to this room.");
        ImGui::SameLine();
    }
    ImGui::PushFont(nullptr, 23.0f);
    const auto headerStart = ImGui::GetCursorScreenPos();
    const float headerCenterY = headerStart.y + headerButtonSize.y * 0.5f - 2.0f;
    const float headingWidth = width - homeWidth - controlsWidth - style.ItemSpacing.x;
    const float copyPadding = style.ItemInnerSpacing.x;
    const float minimumText = ImGui::CalcTextSize("Room").x + ImGui::CalcTextSize(code.c_str()).x;
    if (canCopy && minimumText + 3 * copyPadding > headingWidth) {
        ImGui::PopFont();
        ImGui::PushFont(nullptr,
                        23.0f * std::clamp((headingWidth - 3 * copyPadding) / minimumText, 0.5f, 1.0f));
    }
    const float codeWidth = canCopy ? ImGui::CalcTextSize(code.c_str()).x + 2 * copyPadding : 0.0f;
    const float codeSpace = canCopy ? codeWidth + copyPadding : 0.0f;
    const bool feedbackBeside =
        canCopy && ImGui::CalcTextSize("Room").x + codeSpace + feedbackSize.x + copyPadding <= headingWidth;
    const float titleWidth =
        headingWidth - codeSpace - (feedbackBeside ? feedbackSize.x + copyPadding : 0.0f);

    ImVec2 copyFeedback{};
    if (canCopy) {
        const auto room =
            std::find_if(view.history.rooms.begin(), view.history.rooms.end(), [&](const SavedRoom& item) {
                return item.code == view.roomCode && !item.name.empty();
            });
        const auto name =
            room == view.history.rooms.end() ? std::string("Room") : "Room " + room->name + " |";
        auto label = fitLabel(name, titleWidth);
        if (label.empty())
            label = "Room";
        drawHeaderText(label, headerStart.x, headerCenterY);
        ImGui::Dummy(ImVec2(ImGui::CalcTextSize(label.c_str()).x, headerButtonSize.y));
        if (label != name)
            ImGui::SetItemTooltip("%s", name.c_str());
        ImGui::SameLine(0, copyPadding);
        if (ImGui::InvisibleButton("Copy room code", ImVec2(codeWidth, headerButtonSize.y),
                                   ImGuiButtonFlags_EnableNav)) {
            frame.roomCodeCopySucceeded = copyAsciiText(glfwGetWin32Window(window), code);
            frame.roomCodeFeedbackUntil = ImGui::GetTime() + 1.8;
        }
        const auto codeMin = ImGui::GetItemRectMin();
        const auto codeMax = ImGui::GetItemRectMax();
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const auto background = ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered;
            ImGui::GetWindowDrawList()->AddRectFilled(codeMin, codeMax, ImGui::GetColorU32(background),
                                                      style.FrameRounding);
        }
        drawHeaderText(code, codeMin.x + copyPadding, headerCenterY);
        copyFeedback = feedbackBeside
                           ? ImVec2(codeMax.x + copyPadding, headerCenterY - feedbackSize.y * 0.5f)
                           : ImVec2(codeMin.x + copyPadding,
                                    std::max(ImGui::GetWindowPos().y, headerStart.y - feedbackSize.y));
    } else {
        const auto label = fitLabel(view.context.empty() ? "Pearsonal" : view.context, titleWidth);
        drawHeaderText(label, headerStart.x, headerCenterY);
        ImGui::Dummy(ImVec2(ImGui::CalcTextSize(label.c_str()).x, headerButtonSize.y));
    }
    ImGui::PopFont();
    if (canCopy && ImGui::GetTime() < frame.roomCodeFeedbackUntil) {
        const auto alpha =
            static_cast<float>(std::min(1.0, (frame.roomCodeFeedbackUntil - ImGui::GetTime()) / 0.75));
        auto color = frame.roomCodeCopySucceeded ? accent : mutedText;
        color.w *= alpha;
        ImGui::GetWindowDrawList()->AddText(copyFeedback, ImGui::GetColorU32(color),
                                            frame.roomCodeCopySucceeded ? copiedLabel : failedLabel);
    }
    ImGui::SameLine(headerX + width - controlsWidth);
    if (roomMode) {
        if (!view.direct || view.directInvitations) {
            ImGui::BeginDisabled(view.joining || (view.direct && !view.connected));
            if (ImGui::Button("Invite", headerButtonSize)) {
                form.guestError.clear();
                ImGui::OpenPopup("Invite participants");
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (ImGui::Button("Search", headerButtonSize)) {
            frame.search.open = true;
            ImGui::OpenPopup("Search chat");
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.31f, 0.18f, 0.20f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.40f, 0.23f, 0.25f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.35f, 0.18f, 0.20f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.89f, 0.89f, 1));
        if (ImGui::Button("Leave room", headerButtonSize))
            chat.leaveRoom();
        ImGui::PopStyleColor(4);
        ImGui::SameLine(0, settingsGap);
    }
    if (ImGui::Button("Settings", headerButtonSize))
        openSettings(chat, frame.settings);
    using Connection = ChatWindow::RoomConnection;
    std::string connection = view.connected ? "Connected" : "Waiting for a direct connection";
    if (view.direct) {
        switch (view.roomConnection) {
        case Connection::Connected:
            connection = "Direct QUIC connection established";
            break;
        case Connection::Securing:
            connection = "UDP connected | Establishing QUIC";
            break;
        case Connection::Reconnecting:
            connection = "Connection lost | Reconnecting";
            break;
        case Connection::LocalOnly:
            connection = "Direct connection closed";
            break;
        default:
            connection = "Request accepted | Checking UDP connection";
            break;
        }
    } else if (roomMode) {
        using Link = ChatWindow::ParticipantLink;
        const auto connected = view.connected
                                   ? std::count_if(view.participants.begin(), view.participants.end(),
                                                   [](const auto& member) {
                                                       return !member.self && (member.link == Link::Direct ||
                                                                               member.link == Link::Relayed);
                                                   })
                                   : 0;
        if (connected)
            connection = "Connected to " + std::to_string(connected) + (connected == 1 ? " user" : " users");
        else if (view.roomConnection == Connection::Connecting)
            connection = "Room joined | Connecting to peers";
        else if (view.roomConnection == Connection::Searching)
            connection = "Room joined | Searching for peers";
        else
            connection = "Room joined | No other users connected";
    }
    const auto connectionColor = view.connected ? accent : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    if (roomMode) {
        const auto cursor = ImGui::GetCursorScreenPos();
        const float line = ImGui::GetTextLineHeight();
        const bool pending = view.roomConnection == Connection::Connecting ||
                             view.roomConnection == Connection::Securing ||
                             view.roomConnection == Connection::Reconnecting;
        const auto indicator = pending ? ImVec4(0.94f, 0.69f, 0.42f, 1.0f) : connectionColor;
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(cursor.x + 4, cursor.y + line * 0.5f), 3.0f,
                                                    ImGui::GetColorU32(indicator));
        ImGui::Dummy(ImVec2(8, line));
        ImGui::SameLine(0, style.ItemInnerSpacing.x);
    }
    if (view.connected && view.roomConnectedSince) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now() - *view.roomConnectedSince)
                                 .count();
        char timer[32];
        std::snprintf(timer, sizeof(timer), "%02lld:%02lld:%02lld", static_cast<long long>(elapsed / 3600),
                      static_cast<long long>(elapsed / 60 % 60), static_cast<long long>(elapsed % 60));
        connection += "  |  ";
        connection += timer;
    }
    const auto connectionRowEnd = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    ImGui::TextColored(connectionColor, "%s", connection.c_str());
    if (roomMode && view.connected)
        drawConnectionQuality(view, connectionRowEnd);
    if (view.historyReadFailed)
        ImGui::TextDisabled("Some saved messages could not be loaded.");
    if (view.historyWriteFailed)
        ImGui::TextDisabled("Some messages could not be saved locally.");

    if (roomMode) {
        const float channelsWidth = width - buttonWidth("Channel settings") - style.ItemSpacing.x;
        drawRoomChannels(chat, frame, channelsWidth);
        ImGui::SameLine();
        if (ImGui::Button("Channel settings")) {
            frame.channelSettings = {};
            frame.channelSettings.selected = view.activeChannel;
            ImGui::OpenPopup("Channel settings");
        }
        if (view.screen.watching.empty() && !view.screen.status.empty()) {
            statusLine(view.screen.status, width);
        }
        ImGui::PushStyleColor(ImGuiCol_Separator, roomBorder);
        ImGui::Separator();
        ImGui::PopStyleColor();
    }

    const float controlRowHeight = ImGui::GetFrameHeightWithSpacing();
    float historyHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - controlRowHeight -
                                             ImGui::GetTextLineHeightWithSpacing());
    const float sidebarHeight = std::max(1.0f, historyHeight - controlRowHeight);
    const bool watching = !view.screen.watching.empty();
    const bool hasStream = watching || view.screen.sharing;
    StreamControls controls{};
    float sidebarWidth = 0.0f;
    const float paneGap = roomMode ? paneGripWidth : 0.0f;
    if (roomMode) {
        const float paneSpace = width - paneGap;
        const float tabWidth = ImGui::CalcTextSize("Participants").x + ImGui::CalcTextSize("Files").x +
                               4 * roomTabPadding.x + 2 * style.ItemInnerSpacing.x;
        const float maxSidebar = paneSpace * 0.45f;
        const float minSidebar = std::min(maxSidebar, std::max(172.0f, tabWidth));
        auto& panes = frame.roomPanes;
        const float preferred =
            panes.sidebarShare ? *panes.sidebarShare * paneSpace : std::min(268.0f, paneSpace * 0.26f);
        sidebarWidth = std::clamp(preferred, minSidebar, maxSidebar);
        const bool picture = showingPicture(frame.stream.picture, view, false);
        const auto start = ImGui::GetCursorScreenPos();
        sidebarWidth = resizeRoomSidebar(ImVec2(start.x + paneSpace - sidebarWidth, start.y), sidebarHeight,
                                         sidebarWidth, paneSpace, minSidebar, maxSidebar, panes);
        ImGui::SetCursorScreenPos(start);
        if (watching) {
            controls = streamControls(paneSpace - sidebarWidth, false, picture);
            if (controls.wrap)
                historyHeight = sidebarHeight;
        }
    }
    const float historyWidth = width - sidebarWidth - paneGap;
    bool chatTab = !roomMode || !hasStream;
    bool streamTab = false;
    frame.stream.scrollChatToBottom |= channelChanged;
    const auto drawRoomMessages = [&] {
        frame.showChatTab = false;
        if (frame.search.context && frame.search.channel == view.activeChannel &&
            ImGui::SmallButton("Back to recent messages")) {
            frame.search.context.reset();
            frame.stream.scrollChatToBottom = true;
        }
        const auto pending = frame.attachmentDrafts.find(view.activeChannel);
        const bool hasAttachments = pending != frame.attachmentDrafts.end() && !pending->second.empty();
        const auto draftHeight =
            hasAttachments
                ? std::min<std::size_t>(pending->second.size(), 2) * ImGui::GetFrameHeightWithSpacing() + 2.0f
                : 0.0f;
        const auto reply = frame.replyDrafts.find(view.activeChannel);
        const float draftSpace =
            (hasAttachments ? draftHeight + style.ItemSpacing.y : 0.0f) +
            (reply != frame.replyDrafts.end() ? ImGui::GetFrameHeightWithSpacing() : 0.0f);
        if (ImGui::BeginChild("Messages", ImVec2(0, -draftSpace), 0, ImGuiWindowFlags_NoBackground)) {
            drawTranscript(chat, frame, changed, frame.stream.scrollChatToBottom || !frame.showingLiveChat);
            frame.stream.scrollChatToBottom = false;
        }
        ImGui::EndChild();
        if (reply != frame.replyDrafts.end()) {
            const bool cancelReply = ImGui::SmallButton("x##cancel-reply");
            ImGui::SetItemTooltip("Cancel reply");
            if (cancelReply) {
                frame.replyDrafts.erase(reply);
            } else {
                ImGui::SameLine();
                const auto label = fitLabel("Replying to " + chatExcerptLabel(reply->second),
                                            ImGui::GetContentRegionAvail().x);
                ImGui::TextColored(accent, "%s", label.c_str());
            }
        }
        if (hasAttachments)
            drawPendingAttachments(pending->second, draftHeight);
    };
    const auto conversationSize = ImVec2(historyWidth, historyHeight);
    bool conversationVisible;
    if (roomMode) {
        conversationVisible = ImGui::BeginChild("Chat history", conversationSize, 0,
                                                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    } else {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, roomPanePadding);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 17.0f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, roomConversation);
        ImGui::PushStyleColor(ImGuiCol_Border, roomBorder);
        conversationVisible = ImGui::BeginChild("Chat history", conversationSize, ImGuiChildFlags_Borders);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }
    if (conversationVisible) {
        if (!roomMode) {
            drawTranscript(chat, frame, changed, channelChanged);
        } else if (!hasStream) {
            drawRoomMessages();
        } else if (beginRoomTabs("Conversation")) {
            if (!watching)
                ImGui::SetTabItemClosed("Stream");
            if (!view.screen.sharing)
                ImGui::SetTabItemClosed("Your stream");
            const auto chatFlags = frame.showChatTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            if (beginRoomTab("Chat", chatFlags)) {
                chatTab = true;
                drawRoomMessages();
                ImGui::EndTabItem();
            }
            if (watching) {
                const auto select = frame.stream.requestedStream == view.screen.watching
                                        ? ImGuiTabItemFlags_SetSelected
                                        : ImGuiTabItemFlags_None;
                if (beginRoomTab("Stream", select)) {
                    if (select)
                        frame.stream.requestedStream.clear();
                    streamTab = true;
                    drawStream(frame, false);
                    ImGui::EndTabItem();
                }
            }
            if (view.screen.sharing &&
                beginRoomTab("Your stream", frame.stream.selectPreview ? ImGuiTabItemFlags_SetSelected : 0)) {
                frame.stream.selectPreview = false;
                frame.stream.previewVisible = true;
                drawStream(frame, true);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::EndChild();
    frame.showingLiveChat =
        chatTab && !frame.search.context && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    chat.setVisibleChatChannel(frame.showingLiveChat ? std::string_view(view.activeChannel)
                                                     : std::string_view{});
    ImVec2 sidebarControls;
    if (roomMode) {
        ImGui::SameLine(0.0f, paneGap);
        if (ImGui::BeginChild("Room details", ImVec2(sidebarWidth, sidebarHeight), 0,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar)) {
            if (beginRoomTabs("Room sidebar")) {
                if (beginRoomTab("Participants")) {
                    if (ImGui::BeginChild("People", ImVec2(0, 0), 0, ImGuiWindowFlags_NoBackground)) {
                        for (const auto& participant : view.participants) {
                            drawParticipant(chat, participant, view.muted, &frame, form);
                        }
                    }
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                const auto tabFlags =
                    frame.showFilesTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                if (beginRoomTab("Files", tabFlags)) {
                    frame.showFilesTab = false;
                    drawSharedFiles(chat, view);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        ImGui::EndChild();
        sidebarControls = ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + style.ItemSpacing.y);
    }

    const float footerY = ImGui::GetCursorPosY();
    if (chatTab) {
        ImGui::SetCursorPos(ImVec2(headerX, footerY));
        const bool canWrite = view.connected || (roomMode && !view.direct && !view.activeChannel.empty());
        ImGui::BeginDisabled(!canWrite);
        // A channel can change behind a modal. Let the modal keep keyboard focus until it closes.
        if (frame.focusInput && canWrite && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
            ImGui::SetKeyboardFocusHere();
            frame.focusInput = false;
        }
        const float buttonWidth = ImGui::CalcTextSize("Send").x + 3 * style.FramePadding.x;
        ImGui::PushID(view.activeChannel.c_str());
        const float attachmentWidth =
            chat.hasRoomForm() ? ImGui::GetFrameHeight() + style.ItemSpacing.x : 0.0f;
        ImGui::SetNextItemWidth(
            std::max(1.0f, historyWidth - buttonWidth - style.ItemSpacing.x - attachmentWidth));
        auto inputFlags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways;
        if (!frame.mentions.candidates.empty())
            inputFlags |= ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackHistory;
        auto& io = ImGui::GetIO();
        const bool keepActive = io.ConfigInputTextEnterKeepActive;
        // Empty Enter should leave the composer active without changing other input fields.
        io.ConfigInputTextEnterKeepActive = !frame.draft.front();
        const bool enter = ImGui::InputTextWithHint("##message", "Type a message", frame.draft.data(),
                                                    frame.draft.size(), inputFlags, completeMention, &frame);
        io.ConfigInputTextEnterKeepActive = keepActive;
        const auto inputMin = ImGui::GetItemRectMin();
        const auto inputMax = ImGui::GetItemRectMax();
        const bool inputActive = ImGui::IsItemActive();
        ImGui::PopID();
        ImGui::SameLine();
        if (chat.hasRoomForm()) {
            if (ImGui::Button("+##chat-attachment", ImVec2(ImGui::GetFrameHeight(), 0))) {
                stageChatAttachments(frame, view.activeChannel, chooseSharedFiles(true));
            }
            ImGui::SetItemTooltip("Add attachment");
            ImGui::SameLine();
        }
        const auto pending = frame.attachmentDrafts.find(view.activeChannel);
        const bool hasDraft =
            frame.draft.front() || (pending != frame.attachmentDrafts.end() && !pending->second.empty());
        ImGui::BeginDisabled(!hasDraft);
        const bool clicked = primaryButton("Send", ImVec2(buttonWidth, 0));
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        if (canWrite && hasDraft && (enter || clicked)) {
            // Text may have been entered in the same frame as Enter.
            if (enter && inputActive)
                ImGui::ClearActiveID();
            submitChatDraft(chat, frame);
            frame.focusInput = true;
            frame.mentions.clear();
        }
        frame.showMentionSuggestions = canWrite;
        frame.mentionInputMin = inputMin;
        frame.mentionInputMax = inputMax;
        frame.mentionInputActive = inputActive;
    } else if (streamTab || frame.stream.previewVisible) {
        ImGui::SetCursorPos(ImVec2(headerX, footerY));
        if (frame.stream.previewVisible)
            drawPreviewControls(chat, frame, historyWidth);
        else
            drawStreamControls(chat, frame, controls);
    }
    float statusY = ImGui::GetCursorPosY();
    if (roomMode) {
        ImGui::SetCursorScreenPos(sidebarControls);
        if (ImGui::Button(view.screen.sharing ? "Stop sharing" : "Share screen", ImVec2(sidebarWidth, 0))) {
            if (view.screen.sharing) {
                chat.requestScreenAction(view.roomCode, {ScreenCommand::Action::Stop});
            } else {
                frame.stream.monitors =
                    frame.stream.shareApplication ? screenApplications() : screenMonitors();
                frame.stream.monitor = 0;
                ImGui::OpenPopup("Share screen");
            }
        }
        const auto half = std::max(1.0f, (sidebarWidth - style.ItemSpacing.x) * 0.5f);
        ImGui::SetCursorPosX(headerX + width - sidebarWidth);
        if (ImGui::Button(view.muted ? "Unmute" : "Mute", ImVec2(half, 0))) {
            chat.requestMicrophoneMuted(!view.muted);
        }
        ImGui::SameLine();
        const bool fitSoundboard = ImGui::CalcTextSize("Soundboard").x + 2 * style.FramePadding.x <= half;
        if (ImGui::Button(fitSoundboard ? "Soundboard###room-soundboard" : "###room-soundboard",
                          ImVec2(half, 0))) {
            ImGui::OpenPopup("Room soundboard");
        }
        const auto soundboardMin = ImGui::GetItemRectMin();
        const auto soundboardMax = ImGui::GetItemRectMax();
        if (!fitSoundboard) {
            const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
            const ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
            const auto color = ImGui::GetColorU32(ImGuiCol_Text);
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddLine(ImVec2(center.x + 2, center.y + 3), ImVec2(center.x + 2, center.y - 7), color,
                          1.6f);
            draw->AddLine(ImVec2(center.x + 2, center.y - 7), ImVec2(center.x + 7, center.y - 4), color,
                          1.6f);
            draw->AddCircleFilled(ImVec2(center.x - 1, center.y + 4), 3.2f, color);
        }
        ImGui::SetItemTooltip("Soundboard");
        statusY = std::max(statusY, ImGui::GetCursorPosY());
        drawSoundboard(chat, view, frame.soundboard, soundboardMin, soundboardMax);
    }

    ImGui::SetCursorPos(ImVec2(headerX, statusY));
    statusLine(view.status, historyWidth);
    const auto settings = chat.settings();
    if (chat.hasRoomForm() && settings->pushToTalk && view.connected && !view.muted) {
        ImGui::SetCursorPos(ImVec2(headerX + width - sidebarWidth, statusY));
        const bool held = chat.isPushToTalkPressed();
        statusLine(held ? "Push to talk active" : "Hold " + keyName(settings->pushToTalkKey) + " to talk",
                   sidebarWidth, held ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    }
    if (chat.hasRoomForm() && ImGui::IsPopupOpen("Channel settings"))
        drawChannelSettings(chat, frame);
}

/// @brief Covers the current monitor without entering an exclusive fullscreen display mode.
void toggleStreamFullscreen(GLFWwindow* window, StreamPanel& stream, const ChatWindow::View& view) {
    if (stream.fullscreen) {
        glfwSetWindowAttrib(window, GLFW_FLOATING, stream.windowWasFloating);
        glfwSetWindowAttrib(window, GLFW_DECORATED, stream.windowWasDecorated);
        glfwSetWindowSize(window, stream.windowWidth, stream.windowHeight);
        glfwSetWindowPos(window, stream.windowX, stream.windowY);
        if (stream.windowWasMaximized)
            glfwMaximizeWindow(window);
        stream.fullscreen = false;
        stream.fullscreenRoom.clear();
        stream.fullscreenSource.clear();
        return;
    }
    if (stream.fullscreenPreview ? !view.screen.sharing : view.screen.watching.empty())
        return;
    const auto native = glfwGetWin32Window(window);
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(native, MONITOR_DEFAULTTONEAREST), &monitor))
        return;

    stream.windowWasMaximized = glfwGetWindowAttrib(window, GLFW_MAXIMIZED) == GLFW_TRUE;
    stream.windowWasDecorated = glfwGetWindowAttrib(window, GLFW_DECORATED) == GLFW_TRUE;
    stream.windowWasFloating = glfwGetWindowAttrib(window, GLFW_FLOATING) == GLFW_TRUE;
    if (stream.windowWasMaximized)
        glfwRestoreWindow(window);
    glfwGetWindowPos(window, &stream.windowX, &stream.windowY);
    glfwGetWindowSize(window, &stream.windowWidth, &stream.windowHeight);
    glfwSetWindowAttrib(window, GLFW_DECORATED, GLFW_FALSE);
    glfwSetWindowAttrib(window, GLFW_FLOATING, GLFW_TRUE);
    const auto& bounds = monitor.rcMonitor;
    SetWindowPos(native, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
                 bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE);
    stream.fullscreen = true;
    stream.fullscreenRoom = view.roomCode;
    stream.fullscreenSource = view.screen.watching;
    stream.fullscreenMouse = ImGui::GetIO().MousePos;
    stream.fullscreenHintUntil = 0.0;
}

bool fullscreenStreamActive(const StreamPanel& stream, const ChatWindow::View& view) {
    return stream.fullscreenRoom == view.roomCode &&
           (stream.fullscreenPreview ? view.screen.sharing
                                     : !stream.fullscreenSource.empty() &&
                                           stream.fullscreenSource == view.screen.watching);
}

/// @brief Closes the topmost popup when Escape is pressed.
bool dismissPopupOnEscape(int previousDepth) {
    if (!previousDepth || !ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        return false;
    const auto depth = ImGui::GetCurrentContext()->OpenPopupStack.Size;
    // NewFrame can already dismiss a menu or combo. One Escape should close only one layer.
    if (depth >= previousDepth)
        ImGui::ClosePopupToLevel(depth - 1, true);
    return true;
}

void drawUpdatePrompt(ChatWindow& chat, ChatFrame& frame) {
    constexpr char title[] = "Update available";
    if (frame.view.updateVersion.empty()) {
        frame.updatePromptShown = false;
        return;
    }
    if (!frame.updatePromptShown) {
        frame.updatePromptShown = true;
        ImGui::OpenPopup(title);
    } else if (!ImGui::IsPopupOpen(title)) {
        chat.answerUpdate(false);
        return;
    }

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!beginSettingsModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::Text("Install Pearsonal %s now?", frame.view.updateVersion.c_str());
    ImGui::TextDisabled("Pearsonal will restart after updating.");
    ImGui::Spacing();
    const bool later = ImGui::Button("Later");
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    const bool install = primaryButton("Update now", ImVec2(0, 0));
    if (later || install) {
        chat.answerUpdate(install);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

/// @brief Plays a short, softly decaying notification tone without blocking the UI.
void playNotificationSound(NotificationTone tone, int volume, bool preview) {
    if (volume <= 0)
        return;
    constexpr const wchar_t* names[] = {L"PEARSONAL_MENTION_SOUND", L"PEARSONAL_INVITATION_SOUND",
                                        L"PEARSONAL_JOIN_SOUND"};
    // Keep every scaled sample buffer alive while Windows can still be playing it asynchronously.
    static std::map<std::pair<NotificationTone, int>, std::vector<unsigned char>> sounds;
    const auto [cached, inserted] = sounds.try_emplace({tone, volume});
    auto& wave = cached->second;
    if (inserted) {
        const auto module = GetModuleHandleW(nullptr);
        const auto resource = FindResourceW(module, names[static_cast<std::size_t>(tone)],
                                            reinterpret_cast<LPCWSTR>(RT_RCDATA));
        const auto data = resource ? LoadResource(module, resource) : nullptr;
        const auto size = resource ? SizeofResource(module, resource) : 0;
        const auto* bytes = data ? static_cast<const unsigned char*>(LockResource(data)) : nullptr;
        // The bundled files use canonical RIFF/WAVE PCM headers and little-endian 16-bit samples.
        if (bytes && size > 44 && size % 2 == 0 && std::memcmp(bytes, "RIFF", 4) == 0 &&
            std::memcmp(bytes + 36, "data", 4) == 0) {
            wave.assign(bytes, bytes + size);
            for (std::size_t offset = 44; offset < wave.size(); offset += sizeof(std::int16_t)) {
                std::int16_t sample = 0;
                std::memcpy(&sample, wave.data() + offset, sizeof(sample));
                sample = static_cast<std::int16_t>(sample * volume / 500);
                std::memcpy(wave.data() + offset, &sample, sizeof(sample));
            }
        }
    }
    if (!wave.empty())
        PlaySoundW(reinterpret_cast<LPCWSTR>(wave.data()), nullptr,
                   SND_MEMORY | SND_ASYNC | SND_NODEFAULT | (preview ? 0 : SND_NOSTOP));
}

/// @brief Detects entry to a room and participants newly connected to that room.
bool joinedRoomOrPeer(ChatFrame& frame, const ChatWindow::View& view) {
    const bool present = !view.context.empty() && (!view.direct || view.connected);
    const auto room = present ? view.roomCode : std::string{};
    std::unordered_set<std::string> peers;
    using Link = ChatWindow::ParticipantLink;
    bool joined = !room.empty() && room != frame.joinedSoundRoom;
    if (present) {
        for (const auto& peer : view.participants) {
            if (peer.self || peer.origin.empty() || (peer.link != Link::Direct && peer.link != Link::Relayed))
                continue;
            const bool newPeer = !frame.joinedSoundPeers.count(peer.origin);
            peers.insert(peer.origin);
            joined |= newPeer;
        }
    }
    frame.joinedSoundRoom = room;
    frame.joinedSoundPeers = std::move(peers);
    return joined;
}

/// @brief Signals new mentions and invitations with sound and, in the background, the taskbar.
void notifyTaskbar(GLFWwindow* window, ChatFrame& frame, RoomForm& form, const ChatWindow::View& view,
                   const AppSettings& settings) {
    const bool mention = view.mentionNotifications != frame.lastMentionNotification;
    frame.lastMentionNotification = view.mentionNotifications;
    const bool callInvitation =
        form.contactCalls.incoming() && form.notifiedInvitationId != form.contactCalls.callId();
    if (callInvitation)
        form.notifiedInvitationId = form.contactCalls.callId();
    const bool contactInvitation = form.offerReceived && !form.offerReceived->confirmed &&
                                   form.notifiedContactOfferId != form.offerReceived->exchange.id;
    if (contactInvitation)
        form.notifiedContactOfferId = form.offerReceived->exchange.id;
    const bool invitation = callInvitation || contactInvitation;
    const bool joined = joinedRoomOrPeer(frame, view);
    if (invitation && settings.invitationSound.enabled && settings.invitationSound.volume > 0)
        playNotificationSound(NotificationTone::Invitation, settings.invitationSound.volume);
    else if (mention && settings.mentionSound.enabled && settings.mentionSound.volume > 0)
        playNotificationSound(NotificationTone::Mention, settings.mentionSound.volume);
    else if (joined && settings.joinSound.enabled)
        playNotificationSound(NotificationTone::RoomJoin, settings.joinSound.volume);
    if (mention || invitation) {
        const auto hwnd = glfwGetWin32Window(window);
        if (hwnd && GetForegroundWindow() != hwnd) {
            FLASHWINFO info{sizeof(FLASHWINFO), hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
            FlashWindowEx(&info);
        }
    }
}

/// @brief Refreshes shared room state and renders one frame of the desktop UI.
void drawWindow(GLFWwindow* window, ChatWindow& chat, ChatFrame& frame, RoomForm& form) {
    int framebufferWidth = 0;
    int framebufferHeight = 0;
    glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
    frame.stream.previewVisible = false;
    frame.showMentionSuggestions = false;
    if (framebufferWidth == 0 || framebufferHeight == 0) {
        ChatWindow::View background;
        chat.refresh(background);
        if (frame.stream.fullscreen && !fullscreenStreamActive(frame.stream, background))
            toggleStreamFullscreen(window, frame.stream, background);
        if (chat.hasRoomForm()) {
            updateContactCalls(window, chat, background, form);
            updateContactOffers(chat, background, form);
        }
        notifyTaskbar(window, frame, form, background, *chat.settings());
        return;
    }

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    const auto preferences = chat.settings();
    const auto& appearance = frame.settings.open ? frame.settings.draft : *preferences;
    applyPalette(appearance);
    if (frame.frameColor != appearance.backgroundColor) {
        applyWindowFrame(window, appearance.backgroundColor);
        frame.frameColor = appearance.backgroundColor;
    }
    ImGui::GetStyle().FontScaleMain = preferences->textSize / 17.0f;
    const auto popupDepth = ImGui::GetCurrentContext()->OpenPopupStack.Size;
    ImGui::NewFrame();
    const bool dismissedPopup = dismissPopupOnEscape(popupDepth);

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    constexpr auto flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

    const bool wasConnected = frame.view.connected;
    const bool hadRoom = !frame.view.context.empty();
    const bool wasSharing = frame.view.screen.sharing;
    const auto previousChannel = frame.view.activeChannel;
    const bool changed = chat.refresh(frame.view);
    const bool hasRoom = !frame.view.context.empty();
    if (hasRoom != hadRoom)
        frame.showLobby = false;
    const bool lobby = chat.hasRoomForm() && (!hasRoom || frame.showLobby);
    if (lobby != frame.lastLobby) {
        frame.lastLobby = lobby;
        frame.pageOpacity = 0.35f;
    }
    frame.pageOpacity = std::min(1.0f, frame.pageOpacity + ImGui::GetIO().DeltaTime * 5.0f);
    if (chat.hasRoomForm()) {
        updateContactCalls(window, chat, frame.view, form);
        updateContactOffers(chat, frame.view, form);
    }
    notifyTaskbar(window, frame, form, frame.view, *preferences);
    if (chat.hasRoomForm() && !lobby && !hadRoom)
        saveContactSightings(form, true);

    ImGui::Begin("Pearsonal", nullptr,
                 flags | (chat.hasRoomForm() ? ImGuiWindowFlags_NoBackground : ImGuiWindowFlags_None));
    if (!frame.view.screen.sharing)
        frame.stream.selectPreview = false;
    else if (!wasSharing)
        frame.stream.selectPreview = true;

    if (frame.stream.fullscreen && (lobby || !fullscreenStreamActive(frame.stream, frame.view))) {
        toggleStreamFullscreen(window, frame.stream, frame.view);
        frame.stream.toggleFullscreen = false;
    }
    const auto mediaRoom = frame.view.context.empty() ? std::string{} : frame.view.roomCode;
    if (frame.roomWithMedia != mediaRoom) {
        frame.roomCodeFeedbackUntil = 0.0;
        frame.soundboard = {};
        clearAttachmentMedia(frame);
        frame.attachmentDrafts.clear();
        frame.replyDrafts.clear();
        *frame.search.cancel = true;
        frame.search.results.clear();
        frame.search.query.front() = '\0';
        frame.search.completed = false;
        frame.search.context.reset();
        frame.showingLiveChat = false;
        frame.showChatTab = false;
        frame.roomWithMedia = mediaRoom;
    }
    if (!frame.view.screen.frame)
        frame.stream.receivedTexture.frame.reset();
    if (!frame.view.screen.preview)
        frame.stream.previewTexture.frame.reset();
    const bool channelChanged = previousChannel != frame.view.activeChannel;
    if (frame.search.context && frame.search.channel != frame.view.activeChannel)
        frame.search.context.reset();
    if (channelChanged && !frame.view.activeChannel.empty()) {
        frame.mentions.clear();
        if (!previousChannel.empty())
            frame.channelDrafts[previousChannel] = frame.draft.data();
        const auto draft = frame.channelDrafts.find(frame.view.activeChannel);
        frame.draft.front() = '\0';
        if (draft != frame.channelDrafts.end()) {
            std::copy(draft->second.begin(), draft->second.end(), frame.draft.begin());
            frame.draft[draft->second.size()] = '\0';
        }
    }
    if ((frame.view.connected && !wasConnected) || channelChanged)
        frame.focusInput = true;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * frame.pageOpacity);
    if (lobby) {
        chat.setVisibleChatChannel({});
        frame.showingLiveChat = false;
        frame.fileDragHovered = false;
        if (hadRoom && !hasRoom) {
            frame.showFilesTab = false;
            frame.stream.requestedStream.clear();
            frame.draft.front() = '\0';
            frame.channelDrafts.clear();
            form.reloadPassword = true;
        }
        const auto start = ImGui::GetCursorPos();
        const auto buttonWidth = ImGui::CalcTextSize("Settings").x + 2 * ImGui::GetStyle().FramePadding.x;
        ImGui::SetCursorPosX(start.x + ImGui::GetContentRegionAvail().x - buttonWidth);
        if (ImGui::Button("Settings"))
            openSettings(chat, frame.settings);
        drawLobby(chat, frame.view, form, frame.lobbyLogo, frame.profileTexture, frame.showLobby);
        drawLobbyRemoval(chat, form);
        drawLobbyProfile(chat, form, frame.profileDraftTexture);
    } else if (frame.stream.fullscreen) {
        chat.setVisibleChatChannel({});
        frame.showingLiveChat = false;
        if (!dismissedPopup && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            frame.stream.toggleFullscreen = true;
        frame.stream.previewVisible = frame.stream.fullscreenPreview;
        drawFullscreenStream(chat, frame);
    } else {
        drawChat(window, chat, frame, form, changed, channelChanged);
    }
    ImGui::PopStyleVar();
    if (chat.hasRoomForm() && hasRoom && (!frame.view.direct || frame.view.directInvitations))
        drawChatInvites(frame.view, form);
    if (chat.hasRoomForm())
        drawContactOffer(chat, form);
    if (chat.hasRoomForm() && ImGui::IsPopupOpen("Share screen"))
        drawShareSettings(chat, frame);
    drawSettingsDialog(chat, frame.settings, frame.view.history);
    drawImageViewer(frame);
    drawChatSearch(chat, frame);
    if (frame.view.updateVersion.empty())
        drawMediaFeatureNotice(frame.mediaNoticePending);
    drawUpdatePrompt(chat, frame);
    constexpr char version[] = "v" PEARSONAL_VERSION;
    ImGui::GetForegroundDrawList()->AddText(ImGui::GetFont(), 11.0f,
                                            ImVec2(8.0f, ImGui::GetIO().DisplaySize.y - 15.0f),
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), version);
    if (frame.fileDragHovered && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
        drawFileDropOverlay();
    frame.attachmentVideo.present(!frame.fileDragHovered &&
                                  !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup));
    ImGui::End();
    if (frame.showMentionSuggestions)
        drawMentionSuggestions(frame, frame.mentionInputMin, frame.mentionInputMax, frame.mentionInputActive);
    if (!lobby && !frame.stream.fullscreen && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
        drawHoverStream(chat, frame);
    else
        frame.hoverStream.clear();
    ImGui::Render();

    glViewport(0, 0, framebufferWidth, framebufferHeight);
    const auto clear = paletteColor(appearance.backgroundColor);
    glClearColor(clear.x, clear.y, clear.z, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window);
    if (frame.thumbnails.size() > 48) {
        for (auto it = frame.thumbnails.begin();
             it != frame.thumbnails.end() && frame.thumbnails.size() > 48;) {
            if (it->second.lastUsed < ImGui::GetFrameCount()) {
                if (it->second.id)
                    glDeleteTextures(1, &it->second.id);
                it = frame.thumbnails.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (frame.stream.toggleFullscreen) {
        toggleStreamFullscreen(window, frame.stream, frame.view);
        frame.stream.toggleFullscreen = false;
    }
}

/// @brief Initializes GLFW and ImGui and runs the desktop event loop.
bool runWindow(ChatWindow& chat, const std::atomic<bool>& consoleFinished) {
    if (!glfwInit()) {
        std::cerr << "Could not initialize the graphical window.\n";
        return false;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, chat.hasRoomForm() ? GLFW_TRUE : GLFW_FALSE);
    constexpr int minWidth = 600;
    constexpr int minHeight = 490;
    constexpr int frameAllowance = 64;
    int width = 1320;
    int height = 840;
    if (GLFWmonitor* monitor = glfwGetPrimaryMonitor()) {
        int x = 0, y = 0, workWidth = 0, workHeight = 0;
        glfwGetMonitorWorkarea(monitor, &x, &y, &workWidth, &workHeight);
        if (workWidth > 0 && workHeight > 0) {
            width = std::min(width, std::max(minWidth, workWidth - frameAllowance));
            height = std::min(height, std::max(minHeight, workHeight - frameAllowance));
            glfwWindowHint(GLFW_POSITION_X, x + (workWidth - width) / 2);
            glfwWindowHint(GLFW_POSITION_Y, y + (workHeight - height) / 2);
        }
    }
    GLFWwindow* window = glfwCreateWindow(width, height, "Pearsonal", nullptr, nullptr);
    bool opened = false;
    if (window) {
        applyWindowFrame(window, chat.settings()->backgroundColor);
        glfwMakeContextCurrent(window);
        glfwSwapInterval(1);
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        ImGui::GetIO().IniFilename = nullptr;
        auto* lobbyTitleFont = applyTheme();

        const bool platformReady = ImGui_ImplGlfw_InitForOpenGL(window, true);
        if (platformReady && ImGui_ImplOpenGL3_Init("#version 330")) {
            ChatFrame frame;
            frame.authorFont = lobbyTitleFont;
            RoomForm form;
            form.titleFont = lobbyTitleFont;
            if (chat.hasRoomForm())
                form.contacts = loadContacts();
            const bool mediaApartment =
                chat.hasRoomForm() && SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
            if (mediaApartment) {
                frame.lobbyLogo = loadLobbyLogo();
                frame.attachmentVideo.setParent(glfwGetWin32Window(window));
            }
            const bool dropRegistered = chat.hasRoomForm() && registerFileDropTarget(window, frame);
            glfwSetWindowSizeLimits(window, minWidth, minHeight, GLFW_DONT_CARE, GLFW_DONT_CARE);
            glfwShowWindow(window);
            opened = true;
            while (!consoleFinished && !glfwWindowShouldClose(window)) {
                const auto settings = chat.settings();
                const bool bindingInput =
                    frame.settings.open &&
                    (frame.settings.detectingKey || pushToTalkMouseBinding(settings->pushToTalkKey));
                pollKeyDetection(frame.settings, glfwGetWindowAttrib(window, GLFW_FOCUSED));
                chat.setPushToTalkPressed(settings->pushToTalk && !bindingInput &&
                                          keyHeld(settings->pushToTalkKey));
                drawWindow(window, chat, frame, form);
                renderPictureInPicture(window, chat, frame.stream);
                chat.setScreenPreviewVisible(frame.stream.previewVisible ||
                                             (frame.stream.picture.window && frame.stream.picture.preview));
                const bool videoPlaying = frame.view.screen.frame || frame.view.screen.preview;
                if (videoPlaying && !glfwGetWindowAttrib(window, GLFW_ICONIFIED))
                    glfwPollEvents();
                else
                    glfwWaitEventsTimeout(1.0 / 60);
            }
            saveContactSightings(form, true);
            if (dropRegistered) {
                RevokeDragDrop(glfwGetWin32Window(window));
                OleUninitialize();
            }
            chat.setPushToTalkPressed(false);
            chat.setScreenPreviewVisible(false);
            *frame.search.cancel = true;
            stopMicrophoneTest(chat, frame.settings);
            clearAttachmentMedia(frame);
            if (mediaApartment)
                CoUninitialize();
            if (frame.lobbyLogo.texture)
                glDeleteTextures(1, &frame.lobbyLogo.texture);
            if (frame.profileTexture.id)
                glDeleteTextures(1, &frame.profileTexture.id);
            if (frame.profileDraftTexture.id)
                glDeleteTextures(1, &frame.profileDraftTexture.id);
            closePictureInPicture(frame.stream.picture);
            if (frame.stream.receivedTexture.id)
                glDeleteTextures(1, &frame.stream.receivedTexture.id);
            if (frame.stream.previewTexture.id)
                glDeleteTextures(1, &frame.stream.previewTexture.id);
            if (frame.hoverStreamTexture.id)
                glDeleteTextures(1, &frame.hoverStreamTexture.id);
            clearEmojiTextures();
            ImGui_ImplOpenGL3_Shutdown();
        } else {
            std::cerr << "Could not initialize the OpenGL interface.\n";
        }
        if (platformReady)
            ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        glfwDestroyWindow(window);
    } else {
        std::cerr << "Could not open an OpenGL 3.3 window.\n";
    }
    glfwTerminate();
    return opened;
}

} // namespace

int runWithWindow(ChatWindow& chat, const std::function<int()>& runConsole) {
    std::atomic<bool> consoleFinished{false};
    int result = 0;
    // GLFW owns the main thread. The console can keep blocking on input.
    std::thread console([&] {
        result = runConsole();
        consoleFinished = true;
    });
    const bool opened = runWindow(chat, consoleFinished);
    if (chat.hasRoomForm()) {
        chat.close();
        if (!opened) {
            MessageBoxW(nullptr, L"Pearsonal could not open its OpenGL 3.3 window.", L"Pearsonal",
                        MB_OK | MB_ICONERROR);
        }
    }
    console.join();
    return result;
}

} // namespace pearsonal
