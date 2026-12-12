set(OPUS_STATIC_RUNTIME ON)
include(FetchContent)
FetchContent_Declare(pearsonal_opus
    URL https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz
    URL_HASH SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/extern/opus-1.5.2/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_PEARSONAL_OPUS "${CMAKE_CURRENT_SOURCE_DIR}/extern/opus-1.5.2")
endif()
FetchContent_MakeAvailable(pearsonal_opus)
