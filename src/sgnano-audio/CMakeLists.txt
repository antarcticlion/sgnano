cmake_minimum_required(VERSION 3.16)

project(sgnano_audio VERSION 0.6.0 LANGUAGES C CXX)

option(SGN_AUDIO_BUILD_TESTS "Build host tests" ON)
option(SGN_AUDIO_BUILD_BENCH "Build host benchmarks" ON)
set(SGN_AUDIO_FM_BACKEND "ym2203" CACHE STRING "FM backend: ym2203 or stub")
set(SGN_AUDIO_CODEC_BACKEND "minimp3_stb" CACHE STRING "Codec backend: minimp3_stb or stub")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(SGN_AUDIO_FM_BACKEND STREQUAL "ym2203")
    set(SGN_AUDIO_FM_SOURCES
        src/fm/sgn_fm_ym2203.cpp
        third_party/ymfm/src/ymfm_opn.cpp
        third_party/ymfm/src/ymfm_ssg.cpp
    )
elseif(SGN_AUDIO_FM_BACKEND STREQUAL "stub")
    set(SGN_AUDIO_FM_SOURCES src/fm/sgn_fm_stub.c)
else()
    message(FATAL_ERROR "SGN_AUDIO_FM_BACKEND must be ym2203 or stub")
endif()

if(NOT MSVC)
    set_source_files_properties(
        third_party/ymfm/src/ymfm_opn.cpp
        third_party/ymfm/src/ymfm_ssg.cpp
        PROPERTIES COMPILE_OPTIONS "-w"
    )
endif()

if(SGN_AUDIO_CODEC_BACKEND STREQUAL "minimp3_stb")
    set(SGN_AUDIO_CODEC_SOURCES
        src/codec/sgn_codec.c
        src/codec/minimp3_impl.c
        third_party/stb/stb_vorbis.c
    )
elseif(SGN_AUDIO_CODEC_BACKEND STREQUAL "stub")
    set(SGN_AUDIO_CODEC_SOURCES src/codec/sgn_codec_stub.c)
else()
    message(FATAL_ERROR "SGN_AUDIO_CODEC_BACKEND must be minimp3_stb or stub")
endif()

if(NOT MSVC)
    set_source_files_properties(
        src/codec/minimp3_impl.c
        third_party/stb/stb_vorbis.c
        PROPERTIES COMPILE_OPTIONS "-w"
    )
endif()

add_library(sgnfm STATIC
    src/common/sgn_common.c
    ${SGN_AUDIO_FM_SOURCES}
)

add_library(sgncodec STATIC
    src/common/sgn_common.c
    ${SGN_AUDIO_CODEC_SOURCES}
)

target_include_directories(sgnfm PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(sgnfm SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ymfm/src
)
target_include_directories(sgncodec PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(sgncodec SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minimp3
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb
)

target_compile_features(sgnfm PUBLIC c_std_11)
target_compile_features(sgncodec PUBLIC c_std_11)

foreach(_target sgnfm sgncodec)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /W4)
    else()
        target_compile_options(${_target} PRIVATE
            -Wall -Wextra -Wpedantic
            -ffunction-sections -fdata-sections
        )
        target_compile_options(${_target} PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-threadsafe-statics>
        )
    endif()
endforeach()

if(NOT MSVC)
    target_link_libraries(sgncodec PUBLIC m)
endif()

if(SGN_AUDIO_BUILD_TESTS)
    enable_testing()

    add_executable(test_fm tests/test_fm.c)
    target_link_libraries(test_fm PRIVATE sgnfm)
    add_test(NAME fm COMMAND test_fm)

    add_executable(test_codec tests/test_codec.c)
    target_link_libraries(test_codec PRIVATE sgncodec)
    target_compile_definitions(test_codec PRIVATE
        SGN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    )
    add_test(NAME codec COMMAND test_codec)

    add_executable(test_cpp tests/test_cpp.cpp)
    target_link_libraries(test_cpp PRIVATE sgnfm)
    add_test(NAME cpp_headers COMMAND test_cpp)

    if(NOT MSVC)
        foreach(_test test_fm test_codec test_cpp)
            target_compile_options(${_test} PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
            target_link_options(${_test} PRIVATE -Wl,--gc-sections)
        endforeach()
    endif()
endif()

if(SGN_AUDIO_BUILD_BENCH)
    add_executable(bench_fm bench/bench_fm.cpp)
    target_link_libraries(bench_fm PRIVATE sgnfm)

    add_executable(bench_codec bench/bench_codec.c)
    target_link_libraries(bench_codec PRIVATE sgncodec)
    target_compile_definitions(bench_codec PRIVATE
        SGN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    )

    if(NOT MSVC)
        foreach(_bench bench_fm bench_codec)
            target_compile_options(${_bench} PRIVATE -Wall -Wextra -Wpedantic)
            target_link_options(${_bench} PRIVATE -Wl,--gc-sections)
        endforeach()
    endif()
endif()
