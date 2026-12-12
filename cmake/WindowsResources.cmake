set(pearsonal_resources "${CMAKE_CURRENT_BINARY_DIR}/pearsonal_resources.rc")
set(pearsonal_icon "${CMAKE_CURRENT_SOURCE_DIR}/assets/pearsonal_logo.ico")
set(pearsonal_logo "${CMAKE_CURRENT_SOURCE_DIR}/assets/pearsonal_logo.png")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/assets/pearsonal.rc.in" "${pearsonal_resources}" @ONLY)

set_property(SOURCE "${pearsonal_resources}" APPEND PROPERTY OBJECT_DEPENDS
    "${pearsonal_icon}"
    "${pearsonal_logo}"
    "${CMAKE_CURRENT_SOURCE_DIR}/audio/switch_006.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/audio/switch_003.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/audio/drop_003.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${msquic_source_dir}/LICENSE"
    "${msquic_source_dir}/THIRD-PARTY-NOTICES"
    "${msquic_source_dir}/submodules/xdp-for-windows/LICENSE"
    "${pearsonal_opus_SOURCE_DIR}/COPYING"
    "${pearsonal_rnnoise_source_SOURCE_DIR}/COPYING"
    "${glfw_source_dir}/LICENSE.md"
    "${imgui_source_dir}/LICENSE.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/licenses/dear-imgui-bundled.txt"
)
