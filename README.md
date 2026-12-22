# libyremote

The engine of [YRemote](https://github.com/yaibest), a native remote desktop in C99, as a library: the host (capture,
hardware encoding, input injection), the viewer (decoding, input, clipboard, files, sound), the system service, and a
[CUI](https://github.com/yaibest/CUI) view for the picture. Transport, hole punching and relays are
[libnpf](https://github.com/yaibest/libnpf)'s; everything a session carries is end-to-end encrypted.

YRemote and ycode use it as a git submodule. Apache-2.0.

## Using it

```cmake
include(third_party/libyremote/cmake/deps.cmake)   # or your own targets of the same names
yremote_sanitizers()
yremote_add_deps(${CMAKE_SOURCE_DIR}/third_party ON)
add_subdirectory(third_party/libyremote)
target_link_libraries(app PRIVATE yremote_core yremote_ui)
```

The program brings the libraries it shares with libyremote (targets `uv_a`, `yyjson`, `ybase`, `yos_files`,
`yos_desktop`, `monocypher`, `npf_common`, and `cui`, `ykit` for `yremote_ui`); libyremote brings Opus and zstd
(`YREMOTE_ZSTD_TARGET` names the program's zstd instead). The program also

- defines ybase's `YB_APP` (`base/app.h`), and
- calls `yr_ident_set()` (`yremote/base/ident.h`) first thing: the service's name, folders, pipes and launchd labels
  come from it.

Data folders, program names and versions go in through each part's `*_cfg` / options; the library assumes none.

| Header | What |
|---|---|
| `yremote/viewer/viewer.h` | connect to a host, the picture, input, clipboard, files, sound |
| `yremote/host/host.h` | the host engine |
| `yremote/service/service.h` | the system service and its session process |
| `yremote/ui/remote_view.h` | the CUI part showing a viewer's picture |
| `yremote/proto/caps.h`, `yremote/proto/input.h` | what those need |

The other headers are the library's own and may change.

## Building and testing on its own

As a submodule in a program's `third_party/`, it finds the shared libraries beside it (`YREMOTE_DEPS_DIR` otherwise):

```
tests/run.sh               layering check, unit tests (ASan/UBSan), fuzz seeds
tools/fuzz.sh 60 fuzz_msg  fuzz one target for 60 s (needs a clang with libFuzzer)
```
