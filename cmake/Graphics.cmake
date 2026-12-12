set(glfw_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/extern/glfw-3.4")
set(imgui_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/extern/imgui")

set(GLFW_LIBRARY_TYPE STATIC)
set(GLFW_BUILD_EXAMPLES OFF)
set(GLFW_BUILD_TESTS OFF)
set(GLFW_BUILD_DOCS OFF)
set(GLFW_INSTALL OFF)
set(USE_MSVC_RUNTIME_LIBRARY_DLL OFF)
add_subdirectory("${glfw_source_dir}" "${CMAKE_CURRENT_BINARY_DIR}/glfw" EXCLUDE_FROM_ALL)

find_package(OpenGL REQUIRED)

add_library(pearsonal_imgui STATIC
    "${imgui_source_dir}/imgui.cpp"
    "${imgui_source_dir}/imgui_draw.cpp"
    "${imgui_source_dir}/imgui_tables.cpp"
    "${imgui_source_dir}/imgui_widgets.cpp"
    "${imgui_source_dir}/backends/imgui_impl_glfw.cpp"
    "${imgui_source_dir}/backends/imgui_impl_opengl3.cpp"
)
target_include_directories(pearsonal_imgui SYSTEM PUBLIC
    "${imgui_source_dir}" "${imgui_source_dir}/backends")
target_compile_features(pearsonal_imgui PRIVATE cxx_std_17)
target_compile_definitions(pearsonal_imgui PUBLIC IMGUI_USE_WCHAR32)
target_link_libraries(pearsonal_imgui PUBLIC glfw OpenGL::GL)
set_property(TARGET pearsonal_imgui PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
