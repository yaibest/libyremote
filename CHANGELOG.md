# libyremote changes

0.x: a minor version may change the interface; every such change is listed here. The newest version here is the one in
`src/yremote/version.h` (`tools/check-deps.sh` compares them).

## 0.1.1 (2026-12-29)

- `yr_platform_fetch` (and `yr_book_platform_use`) by an address: a platform older than 0.1.6 answers with ycode's config
  whatever model is asked for; it is refused now (`YR_PFE_NO_MODEL`, as when the platform says 404). It was taken before,
  and the computer enrolled as ycode's for good. A config already kept works on as it did.
- Tested with ybase 0.10.2 (`deps.lock`).

## 0.1.0 (2026-12-29)

The first version with a number. The interface is what YRemote 0.1.1 and ycode already use (`CLAUDE.md` lists the headers).

- `yremote/version.h`: `YREMOTE_LIB_VERSION_MAJOR` / `MINOR` / `PATCH`, `YREMOTE_LIB_VERSION`.
- Built alone: `tests/run.sh` in a checkout of this repository only fetches what it needs (`deps.lock`,
  `tools/fetch-deps.sh`), builds and tests. `tests/run.sh -video_codec …` leaves unit tests out.
- CMake stops when the program's ybase is older than 0.9.0 or its YKit older than 0.32.0: the oldest this version is
  tested with.
- CI: macOS, Linux, Windows (Visual Studio, and MinGW-w64 built only).
- Linux: the library with its unit tests builds and passes (`os/desk_none.c`; the terminals' PTYs linked: `yos_desktop`
  is needed on every desktop system now, as `cmake/deps.cmake` gives it).
- `os/person_win.c` builds with a MinGW-w64 before 12 (Ubuntu 24.04's).
