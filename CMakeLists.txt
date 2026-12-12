cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED CMAKE_MSVC_DEBUG_INFORMATION_FORMAT)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
endif()

project(Pearsonal LANGUAGES C CXX)

set(PEARSONAL_VERSION "0.3.0" CACHE STRING "Pearsonal release version")
set(PEARSONAL_RELEASE_REPOSITORY "" CACHE STRING "Optional GitHub release repository in owner/name form")
if(PEARSONAL_RELEASE_REPOSITORY AND NOT PEARSONAL_RELEASE_REPOSITORY MATCHES "^[A-Za-z0-9-]+/[A-Za-z0-9_.-]+$")
    message(FATAL_ERROR "PEARSONAL_RELEASE_REPOSITORY must be a GitHub owner/name.")
endif()
if(NOT PEARSONAL_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+(-[A-Za-z0-9]+([.-][A-Za-z0-9]+)*)?$")
    message(FATAL_ERROR "PEARSONAL_VERSION must be a version such as 0.1.1-alpha or 1.0.0.")
endif()

if(MSVC)
    # Strip the workstation path from __FILE__ strings, including in dependencies.
    string(REPLACE "/" "\\" pearsonal_source_prefix "${CMAKE_CURRENT_SOURCE_DIR}")
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${pearsonal_source_prefix}>")
endif()

include(cmake/MsQuic.cmake)
enable_language(RC)

include(cmake/Opus.cmake)
include(cmake/Graphics.cmake)
include(cmake/Rnnoise.cmake)

include(cmake/WindowsResources.cmake)

set(pearsonal_sources
    src/app/main.cpp
    src/app/settings.cpp
    src/app/update.cpp
    src/chat/chat_attachment.cpp
    src/chat/file_sharing.cpp
    src/chat/file_store.cpp
    src/chat/mentions.cpp
    src/chat/room_channels.cpp
    src/contacts/contact_calls.cpp
    src/contacts/contact_invite.cpp
    src/media/chat_video.cpp
    src/media/media_foundation.cpp
    src/media/screen_audio.cpp
    src/media/screen_capture.cpp
    src/media/screen_h264.cpp
    src/media/screen_share.cpp
    src/quic/chat.cpp
    src/quic/chat_console.cpp
    src/quic/lan.cpp
    src/quic/lan_firewall.cpp
    src/quic/mesh_room.cpp
    src/quic/punch.cpp
    src/quic/ring_messages.cpp
    src/quic/room_chat.cpp
    src/quic/room_http.cpp
    src/quic/room_identity.cpp
    src/quic/stun.cpp
    src/ui/chat_window.cpp
    src/ui/emoji.cpp
    src/ui/profile_image.cpp
    src/ui/window.cpp
    src/voice/voice_chat.cpp
    src/voice/voice_ring.cpp
)

# Headers are listed for IDEs. Source files are explicit so only intended translation units are compiled.
file(GLOB_RECURSE pearsonal_headers CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)
add_executable(Pearsonal WIN32 ${pearsonal_sources} ${pearsonal_headers} "${pearsonal_resources}")
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/src" PREFIX "Source Files" FILES ${pearsonal_sources})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/include" PREFIX "Header Files" FILES ${pearsonal_headers})

target_compile_features(Pearsonal PRIVATE cxx_std_17)
target_compile_definitions(Pearsonal PRIVATE PEARSONAL_VERSION="${PEARSONAL_VERSION}")
if(PEARSONAL_RELEASE_REPOSITORY)
    target_compile_definitions(Pearsonal PRIVATE PEARSONAL_RELEASE_PATH=L"/${PEARSONAL_RELEASE_REPOSITORY}")
endif()
set_property(TARGET Pearsonal PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_property(TARGET Pearsonal PROPERTY PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
target_link_options(Pearsonal PRIVATE /INCREMENTAL:NO /PDBALTPATH:Pearsonal.pdb)
target_include_directories(Pearsonal PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(Pearsonal SYSTEM PRIVATE "${msquic_source_dir}/src/inc")
target_link_libraries(Pearsonal PRIVATE
    msquic_static msquic::base_link
    pearsonal_imgui
    opus pearsonal_rnnoise crypt32 ncrypt bcrypt ws2_32 ntdll iphlpapi ole32 oleaut32 shell32 winhttp winmm windowsapp dwmapi comdlg32 windowscodecs gdi32
    mfuuid d2d1 dwrite d3d11 dxgi mmdevapi avrt
)

find_package(Doxygen QUIET)
if(Doxygen_FOUND)
    add_custom_target(docs
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/docs/generated"
        COMMAND Doxygen::doxygen "${CMAKE_CURRENT_SOURCE_DIR}/Doxyfile"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
endif()
