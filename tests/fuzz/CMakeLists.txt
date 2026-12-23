# Fuzz targets for every parser of outside input (CLAUDE.md). With a clang that has libFuzzer (Homebrew LLVM) each is a
# libFuzzer binary; without one (Apple clang) each runs the files it is given once (replay.c). tools/fuzz.sh runs them.
include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_FLAGS -fsanitize=fuzzer)
check_c_source_compiles("#include <stddef.h>
#include <stdint.h>
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) { (void)d; (void)n; return 0; }" YR_HAVE_LIBFUZZER)
unset(CMAKE_REQUIRED_FLAGS)
set(san -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
foreach(t msg frame input caps cursor npipe files fs audio recent lists keymap grant upipe record term fwd mp4)
    if(YR_HAVE_LIBFUZZER)
        add_executable(fuzz_${t} fuzz_${t}.c ../app.c)
        target_compile_options(fuzz_${t} PRIVATE ${san} -fsanitize=fuzzer-no-link)
        target_link_options(fuzz_${t} PRIVATE -fsanitize=fuzzer,address,undefined)
    else()
        add_executable(fuzz_${t} fuzz_${t}.c replay.c ../app.c)
        target_compile_options(fuzz_${t} PRIVATE ${san})
        target_link_options(fuzz_${t} PRIVATE -fsanitize=address,undefined)
    endif()
    set_target_properties(fuzz_${t} PROPERTIES C_STANDARD 99)
    target_include_directories(fuzz_${t} PRIVATE ${L}/src)
    target_link_libraries(fuzz_${t} PRIVATE yr_proto)
endforeach()
