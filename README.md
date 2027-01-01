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
| `yremote/service/granted.h` | a host that only one-time grants let in, for a program that trusts its devices already ([docs/grants.md](docs/grants.md)) |
| `yremote/viewer/phone.h` | the viewer for a phone's app: fingers, keyboard, the newest picture; by a one-time grant too |
| `yremote/ui/remote_view.h` | the CUI part showing a viewer's picture |
| `yremote/proto/caps.h`, `yremote/proto/input.h` | what those need |
| `yremote/version.h` | the library's version, `YREMOTE_LIB_VERSION_MAJOR` / `MINOR` / `PATCH` (`CHANGELOG.md`) |

The other headers are the library's own and may change.

## Building and testing on its own

```
tests/run.sh               the dependencies, a build, the layering check, unit tests (ASan/UBSan), fuzz seeds
tests/run.sh -video_codec -video_rate -video_floor -video_colour -video_crowd     the same without a hardware encoder
tools/fuzz.sh 60 fuzz_msg  fuzz one target for 60 s (needs a clang with libFuzzer)
```

In a checkout of this repository only, the shared libraries are fetched into `build/deps` at the commits of `deps.lock`
(`tools/fetch-deps.sh`); as a submodule in a program's `third_party/` the ones beside it are used (`YREMOTE_DEPS_DIR`
names another folder). It needs git, CMake 3.20 and a C compiler; on Ubuntu also `clang libx11-dev libxcursor-dev
libxrandr-dev libxi-dev libgl-dev`. Linux has the protocol, the sessions and the viewer's core, and no screen capture,
codec or input yet: the tests that encode are not built there.

On Windows (Visual Studio 2022; the script in Git Bash):

```
bash tools/fetch-deps.sh
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
build\Release\yremote_unit.exe
```
