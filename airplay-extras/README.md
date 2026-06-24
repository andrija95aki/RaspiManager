# AirPlay extras

Custom add-ons for this Pi's AirPlay receiver (on top of `uxplay` =
`airplay.service` and `shairport-sync` = `shairport-sync.service`).

## Components (installed to /usr/local/bin, services in /etc/systemd/system)

| File | Role |
|------|------|
| `cec-volume` (C) + `cec-volume.service` | Registers the Pi on HDMI-CEC (`/dev/cec0`) as a Playback device. **Volume Up/Down** -> `airplay-volume`. **Every other forwarded key** -> a single char on the `fb-menu` FIFO `/run/fb-menu.in`, but only while `video-active` is false. To get the TV to forward remote keys at all, the Pi must be the CEC **active source**, so cec-volume sends One Touch Play (Image View On + Active Source) **at startup if idle** and **on every video<->idle transition**. Answers `<Menu Request>` with `<Menu Status> Activated` while idle. Logs every received key. Key map: `U D L R`=arrows, `E`=OK, `B`=back, `P`=play, `A`=pause, `S`=stop, `F`=fast-fwd, `W`=rewind, `T`=subtitles, `0`-`9`=numbers, `Z X G Y`=blue/red/green/yellow. |
| `airplay-volume` (sh) | Routes a volume step: video over HDMI -> nothing (TV handles HDMI volume); audio-only over 3.5mm (shairport playing) -> `amixer -c 0 set PCM 5%+/-`. |
| `video-active` (sh) | Exit 0 if uxplay has an established client TCP connection (= AirPlay video session active). Shared "is video playing?" probe. |
| `fb-menu` (C) + `font16x32.h` | **The TV home menu / app launcher** (default idle screen), drawn to `/dev/fb0`. Screens: **MAIN** 3x2 grid (AirPlay / Videos / Screensaver / Settings / **Status**); **AIRPLAY** receiver status; **BROWSER** local video files; **SETTINGS**; **STATUS** (CPU/MEM/TEMP + active torrents). Renders into a fixed **1920x1080 virtual canvas** that `blit()` scales to the real framebuffer, so the UI is correctly sized at any resolution (720p, 1080p, …). Reads nav chars from `/run/fb-menu.in` and line commands from `/run/fb-menu.cmd` (`play <path>` / `stop` / `home`, used by the web file manager). Only redraws while animating -> idle CPU ~0%. Font Terminus 16x32 in `font16x32.h`. Dev preview: `FBMENU_DUMP=out.ppm FBMENU_SCREEN=main\|airplay\|browser\|settings\|status FBMENU_SEL=n [FBMENU_DIR=path] ./fb-menu`. Settings persist in `/var/lib/fb-menu/settings.conf`. |
| `fb-status` (py) | Prints a compact, line-prefixed status (CPU/MEM/TEMP/NET + per-torrent TOR lines) from /proc, thermal_zone0, and the qBittorrent API. Run by fb-menu's STATUS screen via `popen` (~1.5s refresh). |
| `fb-mount-usb` (sh) | Mounts every unmounted USB (removable) partition read-only under `/media/<kname>`. Called by the video browser so USB drives show up. |
| `fb-set-resolution` (sh) | `fb-set-resolution <connector> <mode\|auto>` rewrites the `video=` token in `cmdline.txt` for that DRM connector (`auto` removes it -> native EDID mode). Applies on next reboot. The Resolution setting's first option is **Auto**, and the selector reflects the current cmdline mode. |
| `fb-idle-anim` (C) | The **screensaver** (6 superformula objects, elastic collisions, motion-blur trails). Launched by fb-menu from the Screensaver tile and after the idle timeout; runs until the next remote key. Re-enable it as the *whole* idle screen (instead of the menu) with `IDLE=/usr/local/bin/fb-idle-anim` in `airplay-idle.service`. |
| `airplay-idle-watch` (sh) + `airplay-idle.service` | Supervisor: runs `$IDLE` (default `/usr/local/bin/fb-menu`) whenever `video-active` is false; SIGTERM-kills it the instant video starts so UxPlay gets the display. |

### Video playback
Selecting a file in the BROWSER runs **mpv** fullscreen via the DRM output
(`--vo=gpu --gpu-context=drm`). Because mpv needs the DRM master that uxplay
holds, fb-menu **stops `airplay.service` for the duration and restarts it when
playback ends**. mpv is controlled through its JSON IPC socket `/run/mpv.sock`;
fb-menu relays remote keys to it (most pop an OSD message/progress bar):
OK = pause toggle, Play / Pause = explicit play/pause, Stop / Back = quit,
Left/Right = ±10s, Rewind/Fast-fwd = ±60s, Up/Down = volume, 0-9 = seek to %,
Subtitle = cycle subtitle track, Green = subtitles on/off, Red = cycle audio track,
Yellow = cycle speed (1/1.25/1.5/2/0.5x), Blue = stats overlay. Pausing pops an
on-screen **controls legend** (mpv `show-text`, macro `PAUSE_LEGEND`); Play clears it.
External `.srt` next to the file auto-loads (`--sub-auto=fuzzy`).

The same playback can be triggered from the **raspimanager web file manager**
(`http://<pi>/files`): its Play button POSTs to `/api/files/play`, which writes
`play <path>` to `/run/fb-menu.cmd` — fb-menu runs mpv exactly as above.

Note: `airplay.service` (separate, pre-existing) also has the console-hiding fix:
`ExecStartPre` unbinds the framebuffer console + clears `/dev/fb0`; `ExecStopPost`
rebinds it.

## Rebuild / reinstall after editing a source file

    sudo ./build.sh

## Editing the menu (in fb-menu.c, then rebuild)

- `APPS[]`  the MAIN tile list (name + accent RGB); grid is `COLS`x`ROWS`.
- Per-screen behaviour lives in the input `switch` blocks in `main()` keyed by
  the `screen` state machine (MAIN / AIRPLAY / BROWSER / SETTINGS / PLAYING).
- Settings rows: enum `S_RES .. S_REBOOT`; add a row by extending that enum and
  the `names[]`/`val[]` arrays in `render_settings()` plus the SETTINGS handler.

## Common tweaks (in fb-idle-anim.c, then rebuild)

- `NOBJ`  number of objects
- `FADE`  trail length (0.5 short .. 0.9 long)
- `frame` nsec  -> framerate (16ms=60fps, 25ms=40fps, 33ms=30fps)
- object velocities in the `Obj o[NOBJ]` init array -> motion speed
- `NVERT`  outline smoothness

## Logs

    sudo journalctl -u cec-volume   -f      # CEC keys / One Touch Play
    sudo journalctl -u airplay-idle -f      # idle menu (fb-menu) supervisor + stderr
