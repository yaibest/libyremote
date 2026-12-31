# One-time grants

A program that already trusts a device (it paired with it, it logged in to it) can let that device see and work this
computer without a password and without asking anyone: its host process makes a **grant** for it, the program hands the
grant over its own channel, and the device's viewer goes in with it, once.

```
 the device's app  --(1) "I want to see the screen", over the program's own channel-->  the program
 the program       --(2) {"msg":"ask"}-->  its host process (yr_granted_run)
 the host process  --(3) {"msg":"give"}-->  the program  --(4) the same bytes-->  the app
 the app           --(5) yr_phone_open(way = the give), or yr_viewer_open(grant)-->  the host process
```

`service/granted.h` is the host process, `proto/grant.h` the messages, `viewer/phone.h` (a phone) and `viewer/viewer.h`
(a computer) the way in.

## What a grant lets

`perms` in the ask, `YR_PERM_*` (`proto/caps.h`). The viewer gets what is in the grant **and** in what it asked for, never
more; looking (`YR_PERM_VIEW`) is always in it.

| | in a grant |
|---|---|
| look, work, clipboard, files sent and received, sound, the logon screen (`YR_PERM_ALL`, 63) | when the ask names them |
| browse the disks and move files (`YR_PERM_FS`, 64); forward ports (`YR_PERM_FWD`, 256) | when the ask names them (since 0.2.0; dropped before) |
| terminals, the black screen, restarting (`YR_PERM_TERM`, `_PRIVACY`, `_POWER`) | never: dropped, whatever the ask says |

Both can be used without the picture (`cfg.no_pic`, `yr_phone_cfg.tools_only`): the host then needs no right to record its
screen and gives no control or sound. The grant still has `YR_PERM_VIEW`: a program that must not let a device see the
screen must not give it a grant.

**What the two tools add for the host's owner.** `YR_PERM_FS` reads, writes, renames and trashes everything the person's
account can; the host does it in the person's own process (`yr_ident.user_host`), so not more than that. `YR_PERM_FWD`
reaches every port that listens on that computer's `127.0.0.1`: a database, a development server, another program's
unprotected interface. Not the network around it, not the internet, not the ports of the host's own remote control. Give
them only when the person asked for the files or a port, not by habit; a view-only scope must ask for `YR_PERM_VIEW` alone.
The mark on the screen names both while they are used, the person can take them back there (`yr_host_revoke`), and what was
forwarded and copied is in the record (`records.jsonl`). A host from before 0.2.0 asked for more than 63 gives a
look-only grant: `need` below says so to the viewer.

## Once, and for a minute

The token is 32 random bytes, good once and for `YR_GRANT_TTL_S` (60 s), kept in the host process's memory only. It is
spent when a viewer gives it, whatever comes of it: a second viewer with the same bytes gets nothing. With `key` in the
ask it is that device's only (its libnpf key; a direct session has none, so only for the way by number). By number the give
also has `code`: a share code used once, or, when the host's node belongs to no account, a pairing password that is thrown
away when nobody is there. Both are taken for `YR_GRANT_DOOR_S` (60 s) longer than the grant is good: a grant that ran out
still gets as far as the host, which says so and lets nothing in; a code run out as well could only be "not taken".

A connection lost, a phone back from the background, a picture asked for later all ask the host again, and that needs
another grant. With `regrant` the viewer stays (its tasks and ports go on) and says `wants_grant`; the program gets another
give over its own channel and calls `yr_phone_regrant` (`yr_viewer_regrant`). Without it the viewer is refused then.

## Which no it is

`YR_VS_REFUSED` and `yr_phone_looks.refused` (`yr_viewer_refused`):

| | when | what helps |
|---|---|---|
| `YR_NO_EXPIRED` | the minute was over: the host says so; or its code is not taken any more and the give's `ttl`, counted from the open, is over | another grant |
| `YR_NO_USED` | the token or the code was used before | another grant |
| `YR_NO_GRANT` | the host does not know it: never made, the host process started again since, or a host before 0.2.0, which does not say why | another grant |
| `YR_NO_KEY` | made for another device's key | a grant for this one |
| `YR_NO_PERMS` | it lets less than `cfg.need` | a grant that has it |
| `YR_NO_SCREEN` | the computer does not let the host record its screen | its person: System Settings; the tools work without |
| `YR_NO_FULL` | too many are there | later |
| `YR_NO_OTHER` | `why` has the host's word | |

By number, a give first opened more than two minutes after it was made is said to be `YR_NO_USED`: its code is gone, and the
viewer does not know how old the give was. Ask for a grant when it is about to be used, and open it when it comes.

A host that cannot be reached is not a no: the state stays `YR_VS_CONNECTING`, and libnpf goes on trying. How long that is
shown is the program's.

Inside a connection a tool that was not granted answers for itself: `YR_FS_REFUSED` to a file request, `YR_TOOL_DENIED` in
`yr_fwd_looks.refused`, `YR_TC_DENIED` for a terminal.

On the wire the refusal is `{"why":"grant","grant":"expired|used|other|unknown"}`: a viewer from before 0.2.0 reads the
first part as it did. Telling them apart gives nothing away: whoever asks holds the 32 bytes.
