if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR
        "The local MsQuic 2.6.4 source requires MSVC for this Windows build. "
        "Open the x64 Native Tools Command Prompt for VS 2022 and run: "
        "cmake --preset windows"
    )
endif()

set(msquic_source_dir "${CMAKE_CURRENT_LIST_DIR}/../extern/msquic-2.6.4")
if(NOT EXISTS "${msquic_source_dir}/CMakeLists.txt")
    message(FATAL_ERROR "Extract the MsQuic 2.6.4 sources into extern/msquic-2.6.4.")
endif()

set(QUIC_TLS_LIB schannel)
set(QUIC_BUILD_SHARED OFF)
set(QUIC_EMBED_GIT_HASH OFF)
set(QUIC_SOURCE_LINK OFF)
add_subdirectory("${msquic_source_dir}" "${CMAKE_CURRENT_BINARY_DIR}/msquic" EXCLUDE_FROM_ALL)

# MSVC reports C28020 for the 62-bit range annotation in MsQuic 2.6.4.
target_compile_options(core PRIVATE /wd28020)
