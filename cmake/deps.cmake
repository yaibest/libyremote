# The libraries libyremote needs and does not bring itself, from a third_party folder laid out as YRemote's and ycode's
# (submodules cui, ykit, libnpf, ybase; vendored libuv, yyjson, monocypher). A program that already has these targets
# (ycode) skips this: libyremote needs only the targets uv_a, yyjson, ybase, yos_files, yos_desktop (macOS, Windows),
# monocypher, npf_common, and cui and ykit for yremote_ui.
#   yremote_sanitizers()          ASan / UBSan (YREMOTE_ASAN), the fuzz build's (YREMOTE_FUZZ): before any target
#   yremote_add_deps(<dir> <ui>)  the libraries from <dir>; <ui> ON adds CUI and YKit too

macro(yremote_sanitizers)
    if(MSVC)
        add_compile_options(/utf-8)   # (the sources are UTF-8: the Chinese strings)
    endif()
    if(YREMOTE_FUZZ AND NOT MSVC)
        # everything instrumented for coverage (not only the targets' own files), with ASan and UBSan
        include(CheckCSourceCompiles)
        set(CMAKE_REQUIRED_FLAGS -fsanitize=fuzzer)
        check_c_source_compiles("#include <stddef.h>
#include <stdint.h>
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) { (void)d; (void)n; return 0; }" YR_FUZZER_FLAGS)
        unset(CMAKE_REQUIRED_FLAGS)
        if(YR_FUZZER_FLAGS)
            add_compile_options(-fsanitize=fuzzer-no-link)
        endif()
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
        add_link_options(-fsanitize=address,undefined)
    endif()
    if(YREMOTE_ASAN AND NOT MSVC)
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    endif()
endmacro()

macro(yremote_add_deps TP WITH_UI)
    foreach(f libnpf/CMakeLists.txt libuv/CMakeLists.txt ybase/CMakeLists.txt yyjson/src/yyjson.c monocypher/monocypher.c)
        if(NOT EXISTS "${TP}/${f}")
            message(FATAL_ERROR "${TP}/${f} is missing (git submodule update --init in the program)")
        endif()
    endforeach()
    add_library(yr_yyjson STATIC ${TP}/yyjson/src/yyjson.c)
    target_include_directories(yr_yyjson PUBLIC ${TP}/yyjson/src)
    add_library(yyjson ALIAS yr_yyjson)   # (ybase wants a target yyjson)

    set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(LIBUV_BUILD_BENCH OFF CACHE BOOL "" FORCE)
    add_subdirectory(${TP}/libuv libuv EXCLUDE_FROM_ALL)
    # ybase: base's strings, UTF-8 cutting, SHA-256, the allocators; os's writing to the disk (yos_files) and waking
    # the UI thread (yos_desktop). YB_APP is the program's
    add_subdirectory(${TP}/ybase ybase EXCLUDE_FROM_ALL)

    add_library(monocypher STATIC ${TP}/monocypher/monocypher.c ${TP}/monocypher/monocypher-ed25519.c)
    target_include_directories(monocypher PUBLIC ${TP}/monocypher)
    set(NPF_BUILD_LIB OFF CACHE BOOL "" FORCE)
    set(NPF_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(NPF_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    add_subdirectory(${TP}/libnpf libnpf EXCLUDE_FROM_ALL)
    foreach(lib monocypher yr_yyjson)
        if(MSVC)
            target_compile_options(${lib} PRIVATE /w)
        else()
            target_compile_options(${lib} PRIVATE -w)
        endif()
    endforeach()

    if(${WITH_UI})
        set(CUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(CUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        if(APPLE)
            set(CUI_METAL ON CACHE BOOL "" FORCE)
        elseif(WIN32)
            set(CUI_D3D12 ON CACHE BOOL "" FORCE)   # (its texture_wrap shows the decoder's D3D11 pictures without a copy)
        endif()
        add_subdirectory(${TP}/cui cui EXCLUDE_FROM_ALL)
        add_subdirectory(${TP}/ykit ykit EXCLUDE_FROM_ALL)
    endif()
endmacro()
