#include <windows.h>

#include "media/media_foundation.hpp"

namespace pearsonal {
namespace {

struct SystemModule {
    const HMODULE handle;

    explicit SystemModule(const wchar_t* name)
        : handle(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}

    ~SystemModule() {
        if (handle)
            FreeLibrary(handle);
    }

    /// @brief Resolves an optional Media Foundation entry point from the loaded module.
    template <typename Function> Function find(const char* name) const {
        return handle ? reinterpret_cast<Function>(GetProcAddress(handle, name)) : nullptr;
    }
};

} // namespace

const MediaFoundation* mediaFoundation() {
    static const SystemModule platform(L"mfplat.dll");
    static const SystemModule reader(L"mfreadwrite.dll");
    static const SystemModule player(L"mfplay.dll");
    static const MediaFoundation media{
        platform.find<decltype(&MFStartup)>("MFStartup"),
        platform.find<decltype(&MFShutdown)>("MFShutdown"),
        platform.find<decltype(&MFCreateAttributes)>("MFCreateAttributes"),
        platform.find<decltype(&MFCreateMediaType)>("MFCreateMediaType"),
        platform.find<decltype(&MFGetStrideForBitmapInfoHeader)>("MFGetStrideForBitmapInfoHeader"),
        platform.find<decltype(&MFCreateMemoryBuffer)>("MFCreateMemoryBuffer"),
        platform.find<decltype(&MFCreateSample)>("MFCreateSample"),
        reader.find<decltype(&MFCreateSourceReaderFromURL)>("MFCreateSourceReaderFromURL"),
        player.find<decltype(&MFPCreateMediaPlayer)>("MFPCreateMediaPlayer"),
        platform.find<decltype(&MFTEnumEx)>("MFTEnumEx"),
        platform.find<decltype(&MFCreateDXGIDeviceManager)>("MFCreateDXGIDeviceManager"),
        platform.find<decltype(&MFCreateDXGISurfaceBuffer)>("MFCreateDXGISurfaceBuffer")};
    return media.startup && media.shutdown && media.createAttributes && media.createMediaType &&
                   media.getStride && media.createBuffer && media.createSample && media.createReader &&
                   media.createPlayer
               ? &media
               : nullptr;
}

} // namespace pearsonal
