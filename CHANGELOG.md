# libyremote changes

0.x: a minor version may change the interface; every such change is listed here. The newest version here is the one in
`src/yremote/version.h` (`tools/check-deps.sh` compares them).

## 0.3.2 (2027-01-02)

The picture as the other screen shows it: its colours, every pixel in its place, sooner. What a program does stays as it was;
one that called `cui_app_set_low_latency` itself for the picture leaves that to the desk now.

- Colours. macOS: captured as sRGB, no more in the display's own (its ICC profile's), and the stream says what its numbers
  mean (BT.709, 16-235, sRGB). Windows: both sides of the video processor are told the same; unsaid, NVIDIA's left white at
  235, everything grey. What the driver makes of four known colours is logged once (`mf: colours, ...`).
- The picture lies on whole pixels of the screen, and one made for its area is not stretched (`viewer/place.h`, tested to the
  pixel by `yremote_view_unit`). A viewer says the size of its area when it changed at all, and the host follows (4 % and 8 %
  were let be: soft text).
- macOS's encoder has two pictures inside at most, the newest waits outside: where it cannot keep up (3298 x 1854 in motion)
  captured to decoded went from 98 to 42 ms at the same 50 fps. `yr_venc_encode` says 1 when one took another's place.
- From a relay to a direct path: the pictures as large as asked, until that path has shown what it carries (`yr_fit_anew`).
- The log keeps what the way to the other side hangs on (`npf: ... nat: udp=1 map=EIM ...`, each punching round's plan, the
  direct path, the card the sockets go out on): a few lines a connection.
- The process's UDP hook keeps the system's route only while direct-only nodes are all that is open. It counted this library's
  platform nodes alone: a program with one of its own (ycode) had that one's sockets, opened again after the last picture was
  closed, go into a VPN's tunnel.
- `ui/desk`: frames go out as soon as drawn while a live picture is on the page (was the program's to do; ycode did not).
  The details have a row for decoded to screen, and say whether the picture is 1:1.

## 0.3.1 (2026-12-31)

- 0.3.0 and 0.2.2 in one: they were made side by side, and 0.3.0 as first made has none of 0.2.1's and 0.2.2's fixes. No
  other change.

## 0.3.0 (2026-12-31)

The files and the ports without the picture, over any connection a program has (ycode's own remote: SSH, direct, through the
platform; servers with no screen).

- `viewer/tools.h` (`yr_tools`): what a viewer has inside for files, folders and ports, on three channels the program
  carries. Its other end is `service/user_host.h` `yr_user_host_run`: the user's process without the clipboard and, when
  asked (`any_time`), with nobody at the screen, for root too. `yr_user_host_main` is as it was.
- The pages take what carries them: `yr_files_tools`, `yr_ports_tools`, `yr_files_running` (were `yr_files_viewer`,
  `yr_ports_viewer`, with a `yr_viewer *`); `yr_viewer_tools` gives a viewer's. New for a program that shows them itself:
  `yr_ports_only_it`, `yr_ports_have`, `yr_ports_put_one`, `yr_ports_free_port`.
- `yr_desk_host` version 4, `tools`: the program's own way to a session's computer's files and ports for the two tabs.
- CMake: `yr_tools`, `yr_tools_host` (no Opus, no screen, no service) and `yremote_tools_ui` (the two pages), also on Linux.
- A port here is taken when a server listens on `[::1]` alone (what asks for `localhost` goes there first). Linux knows
  its own ports (`yr_port_is_ours`): one is not forwarded to.
- "YRemote's own port" is said without the name: the words are for every program.

## 0.2.2 (2026-12-31)

- The host: what a viewer says on a channel in the first moment, before the host has written down whose the channel is, is
  kept and handed on first, in order (`host/early.h`). It was dropped: a phone's list of a folder waited for good now and
  then, typed text could be lost. Only for viewers let in, 256 KiB a channel; more than that, or the channel gone meanwhile, and it is closed, for a
  tool to be asked for again.
- The host: no picture is made for a viewer before its stream is there. The first one, the key frame, could go nowhere.
- A channel the viewer opens itself is closed at once (only the host opens them).
- `yremote_host_unit`: the host engine with a node, a user's process and an encoder of the test's.
- `YREMOTE_TEST_OPEN_SLOW=<ms>` (tests): that long between a channel's opening and knowing whose it is.

## 0.2.1 (2026-12-31)

- Structs are compared member by member, no more with `memcmp` of the whole: the bytes between the members are not
  specified, so the same was sometimes "changed". `yr_viewer_ask` could send the view again for nothing (with the control
  center open once a frame), the mark on the screen be drawn again. A unit test failed now and then on Windows by it.
- `yr_rec_same` (`proto/record.h`).

## 0.2.0 (2026-12-31)

One-time grants for phones, and with the files and the ports (`docs/grants.md`). Nothing a program does now changes unless
it asks for it.

- A grant may carry `YR_PERM_FS` and `YR_PERM_FWD` when the ask names them (`YR_PERM_GRANTABLE`; `yr_granted_run` opens
  these two and no other tool, the ports of that computer only). Terminals, the black screen and restarting never. Bits a
  version does not know are left out of a message's `perms`; the whole number was before, which gave a look-only grant.
- Why a grant is refused: `YR_GRANT_USED` beside `_EXPIRED`, `_WRONG_KEY`, `_NONE`; told to the viewer in the refusal's
  `"grant"` (`"why":"grant"` as before); `yr_viewer_refused` / `yr_phone_looks.refused` (`YR_NO_*`). **`yr_grants_take` says
  `YR_GRANT_USED` where it said `_NONE` for a token used before.**
- By number, a one-time code that is used up or run out is `YR_VS_REFUSED` now, `why` `"grant"`; the viewer stayed
  `YR_VS_CONNECTING` for good before. Only for a viewer opened with a grant. The code lives `YR_GRANT_DOOR_S` (60 s) longer
  than the grant, so that the host is asked and says which it was.
- `yr_viewer_cfg.regrant`, `yr_viewer_wants_grant`, `yr_viewer_regrant`: another grant for a viewer that lost its connection
  or wants more, its tasks and ports kept. `yr_viewer_cfg.need`: less than that is refused here (`YR_NO_PERMS`).
  `yr_viewer_cfg.grant_ttl_s`.
- `yr_phone_cfg.way`: in by a one-time grant (the "give" message as it came), by number or straight; `yr_phone_regrant`,
  `yr_phone_cfg.want`, `.need`, `.regrant`.
- `yr_granted_opts.inject`, `.ttl_s`: a test's.
- `yr_node_peer`, `yr_node_peer_again`.
- The look only, by YKit's rules for what floats and for forms: the dialogs take a size of YKit's; the ports' fields, form
  and list are its parts; the hidden files' row in the files' menu has its icon; the resolutions' first row is
  "Default (…)" in English, the whole of it is shown. **YKit 0.33.0 is the oldest that will do.** Tested with 0.34.0.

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
