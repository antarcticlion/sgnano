cmake_minimum_required(VERSION 3.13)
project(sgnanoime C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(SGIME_BUILD_TESTS "build host tests" ON)
option(SGIME_WITH_SGNANO "include the sgnano S: (rbfs) adapter" OFF)
set(SGIME_HOST_BUILD_DEFAULT ON)
if(CMAKE_CROSSCOMPILING)
    set(SGIME_HOST_BUILD_DEFAULT OFF)
endif()
option(SGIME_HOST_BUILD "build the host-side stdio/POSIX I/O layer" ${SGIME_HOST_BUILD_DEFAULT})
option(SGIME_EMBED_DICT "link the dictionary object into the library" OFF)
set(SGIME_SGNANO_SRC "" CACHE PATH "path to the sgnano repository (for SGIME_WITH_SGNANO)")

set(SGIME_SOURCES
    src/kana.c
    src/romaji.c
    src/memory.c
    src/dict.c
    src/learn.c
    src/learnlog.c
    src/user.c
    src/lattice.c
    src/lang.c
    src/en.c
    src/ko.c
    src/zh.c
    src/zh_cn.c
    src/cangjie.c
    src/sgime.c
    src/dic_blob.c
    src/io_host.c
    src/io_sgnano.c
    src/dict_sgnano.c
)

add_library(sgnanoime STATIC ${SGIME_SOURCES})
target_include_directories(sgnanoime PUBLIC include PRIVATE src)

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(sgnanoime PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

if(SGIME_HOST_BUILD)
    target_compile_definitions(sgnanoime PRIVATE SGIME_HOST=1 SGIME_HAVE_MALLOC=1)
else()
    target_compile_definitions(sgnanoime PRIVATE SGIME_HOST=0 SGIME_HAVE_MALLOC=0)
endif()

if(SGIME_WITH_SGNANO)
    target_compile_definitions(sgnanoime PRIVATE SGIME_WITH_SGNANO=1)
    if(SGIME_SGNANO_SRC)
        target_include_directories(sgnanoime PRIVATE
            ${SGIME_SGNANO_SRC}/src
            ${SGIME_SGNANO_SRC}/src/ruby
            ${SGIME_SGNANO_SRC}/src/input
            ${SGIME_SGNANO_SRC}/src/fs)
    endif()
endif()

if(SGIME_EMBED_DICT)
    target_compile_definitions(sgnanoime PRIVATE SGIME_EMBED_DICT=1)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic")
        # objcopy で辞書を .o にして、_binary_..._start/end を付ける。
        add_custom_command(
            OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/sgnanoime_dic.o
            COMMAND ${CMAKE_OBJCOPY} -I binary -O elf32-littlearm
                    -B arm sgnanoime.dic
                    ${CMAKE_CURRENT_BINARY_DIR}/sgnanoime_dic.o
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/data
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic
            COMMENT "embedding sgnanoime.dic")
        target_sources(sgnanoime PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/sgnanoime_dic.o)
    endif()
endif()

if(SGIME_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
    add_executable(test_ime tests/test_ime.c)
    target_link_libraries(test_ime PRIVATE sgnanoime)
    add_test(NAME test_ime COMMAND test_ime ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic)
    set_tests_properties(test_ime PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_sd tests/test_sd.c)
    target_link_libraries(test_sd PRIVATE sgnanoime)
    add_test(NAME test_sd COMMAND test_sd)
    set_tests_properties(test_sd PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_fuzz tests/test_fuzz.c)
    target_link_libraries(test_fuzz PRIVATE sgnanoime)
    add_test(NAME test_fuzz COMMAND test_fuzz ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic)
    set_tests_properties(test_fuzz PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_api tests/test_api.c)
    target_link_libraries(test_api PRIVATE sgnanoime)
    add_test(NAME test_api COMMAND test_api ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic)
    set_tests_properties(test_api PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_user tests/test_user.c)
    target_link_libraries(test_user PRIVATE sgnanoime)
    add_test(NAME test_user COMMAND test_user ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic)
    set_tests_properties(test_user PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_learn tests/test_learn.c)
    target_link_libraries(test_learn PRIVATE sgnanoime)
    target_include_directories(test_learn PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME test_learn COMMAND test_learn ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic
             ${CMAKE_CURRENT_BINARY_DIR}/test_learn.dat)

    add_executable(test_log tests/test_log.c)
    target_link_libraries(test_log PRIVATE sgnanoime)
    target_include_directories(test_log PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME test_log COMMAND test_log data/sgnanoime.dic)
    set_tests_properties(test_log PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    # 合否は付けない。学習の効き方を数字で見る
    add_executable(bench_learn tests/bench_learn.c)
    target_link_libraries(bench_learn PRIVATE sgnanoime)
    target_include_directories(bench_learn PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

    # learn.dat を読める語に戻して書き出す道具
    add_executable(export_learned tools/export_learned.c)
    target_link_libraries(export_learned PRIVATE sgnanoime)
    target_include_directories(export_learned PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME export_learned COMMAND ${CMAKE_COMMAND}
             -DTOOL=$<TARGET_FILE:export_learned>
             -DDICT=${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic
             -DLEARN=${CMAKE_CURRENT_BINARY_DIR}/test_learn.dat
             -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/export_learned.cmake)
    set_tests_properties(export_learned PROPERTIES DEPENDS test_learn)

    add_executable(test_en tests/test_en.c)
    target_link_libraries(test_en PRIVATE sgnanoime)
    add_test(NAME test_en COMMAND test_en)
    set_tests_properties(test_en PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_predict tests/test_predict.c)
    target_link_libraries(test_predict PRIVATE sgnanoime)
    add_test(NAME test_predict COMMAND test_predict ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic)
    set_tests_properties(test_predict PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_storage tests/test_storage.c)
    target_link_libraries(test_storage PRIVATE sgnanoime)
    target_include_directories(test_storage PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME test_storage COMMAND test_storage ${CMAKE_CURRENT_SOURCE_DIR}/data/sgnanoime.dic)
    set_tests_properties(test_storage PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_ko tests/test_ko.c)
    target_link_libraries(test_ko PRIVATE sgnanoime)
    add_test(NAME test_ko COMMAND test_ko)
    set_tests_properties(test_ko PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_zh tests/test_zh.c)
    target_link_libraries(test_zh PRIVATE sgnanoime)
    add_test(NAME test_zh COMMAND test_zh)
    set_tests_properties(test_zh PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_zh_cn tests/test_zh_cn.c)
    target_link_libraries(test_zh_cn PRIVATE sgnanoime)
    add_test(NAME test_zh_cn COMMAND test_zh_cn)
    set_tests_properties(test_zh_cn PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_cangjie tests/test_cangjie.c)
    target_link_libraries(test_cangjie PRIVATE sgnanoime)
    add_test(NAME test_cangjie COMMAND test_cangjie)
    set_tests_properties(test_cangjie PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(textedit demo/textedit.c)
    target_link_libraries(textedit PRIVATE sgnanoime)
endif()
