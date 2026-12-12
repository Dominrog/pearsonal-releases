#pragma once

#include <mfapi.h>
#include <mfplay.h>
#include <mfreadwrite.h>

namespace pearsonal {

struct MediaFoundation {
    decltype(&MFStartup) startup;
    decltype(&MFShutdown) shutdown;
    decltype(&MFCreateAttributes) createAttributes;
    decltype(&MFCreateMediaType) createMediaType;
    decltype(&MFGetStrideForBitmapInfoHeader) getStride;
    decltype(&MFCreateMemoryBuffer) createBuffer;
    decltype(&MFCreateSample) createSample;
    decltype(&MFCreateSourceReaderFromURL) createReader;
    decltype(&MFPCreateMediaPlayer) createPlayer;
    decltype(&MFTEnumEx) enumTransforms;
    decltype(&MFCreateDXGIDeviceManager) createDeviceManager;
    decltype(&MFCreateDXGISurfaceBuffer) createSurfaceBuffer;
};

/// @brief Returns the dynamically loaded Media Foundation functions when available.
const MediaFoundation* mediaFoundation();

} // namespace pearsonal
