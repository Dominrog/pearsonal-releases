include(FetchContent)
FetchContent_Declare(pearsonal_rnnoise_source
    URL https://codeload.github.com/xiph/rnnoise/tar.gz/refs/tags/v0.1
    URL_HASH SHA256=488f6d6eb5f021f18e14fd194150b264bd1798b24f3ac8d54a778ab95aebff61
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(pearsonal_rnnoise_source)
set(rnnoise_source "${pearsonal_rnnoise_source_SOURCE_DIR}/src")
set(rnnoise_pitch "${rnnoise_source}/pitch.c")
set(rnnoise_lpc "${rnnoise_source}/celt_lpc.c")

if(MSVC)
    # MSVC does not support C99 variable-length arrays. These sizes are bounded by RNNoise's fixed frame size.
    set(rnnoise_msvc_dir "${CMAKE_CURRENT_BINARY_DIR}/rnnoise-msvc")
    file(MAKE_DIRECTORY "${rnnoise_msvc_dir}")
    foreach(rnnoise_file IN ITEMS pitch celt_lpc)
        file(READ "${rnnoise_source}/${rnnoise_file}.c" rnnoise_code)
        string(REGEX REPLACE
            "(opus_val(16|32)) (x_lp4|y_lp4|xcorr|yy_lookup|rnum|rden|y|xx)\\[(len>>2|lag>>2|max_pitch>>1|maxperiod\\+1|ord|N\\+ord|n)\\];"
            "\\1 *\\3 = _alloca(sizeof(\\1) * (\\4));" rnnoise_code "${rnnoise_code}")
        file(CONFIGURE OUTPUT "${rnnoise_msvc_dir}/${rnnoise_file}.c" CONTENT "#include <malloc.h>\n${rnnoise_code}" @ONLY)
    endforeach()
    set(rnnoise_pitch "${rnnoise_msvc_dir}/pitch.c")
    set(rnnoise_lpc "${rnnoise_msvc_dir}/celt_lpc.c")
endif()

add_library(pearsonal_rnnoise STATIC "${rnnoise_source}/denoise.c" "${rnnoise_source}/rnn.c"
    "${rnnoise_source}/rnn_data.c" "${rnnoise_source}/kiss_fft.c" "${rnnoise_pitch}" "${rnnoise_lpc}")
target_include_directories(pearsonal_rnnoise PUBLIC "${pearsonal_rnnoise_source_SOURCE_DIR}/include" PRIVATE "${rnnoise_source}")
set_property(TARGET pearsonal_rnnoise PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# RNNoise v0.1 contains internal DSP routines also exported by the static Opus library.
foreach(symbol IN ITEMS _celt_lpc _celt_autocorr celt_fir celt_iir celt_pitch_xcorr pitch_downsample pitch_search
        remove_doubling opus_fft_alloc_arch_c opus_fft_alloc_twiddles opus_fft_alloc opus_fft_free_arch_c
        opus_fft_free opus_fft_impl opus_fft_c opus_ifft_c)
    target_compile_definitions(pearsonal_rnnoise PRIVATE "${symbol}=rnnoise_private_${symbol}")
endforeach()
target_compile_definitions(pearsonal_rnnoise PRIVATE _USE_MATH_DEFINES)
