# RaspiManager — Claude Context

This file is read automatically by Claude Code at session start.

## What this project is

RaspiManager turns a Raspberry Pi 4B into a headless media appliance. It has two
distinct layers that were built together:

1. **Web management dashboard** — FastAPI backend + Vite/React SPA. Served on port 80.
   Captive portal for first-boot setup, then authenticated dashboard for terminal,
   file manager, system stats, GPIO, logs, torrent client.

2. **TV framebuffer UI** — a C program (`fb-menu`) that draws directly to `/dev/fb0`,
   driven by a CEC remote via HDMI. Home menu, video/music browser, AirPlay status,
   settings, live stats. Runs as the idle screen when no AirPlay session is active.

The same Pi also runs uxplay (AirPlay video) and shairport-sync (AirPlay audio).

---

## Device

- **SSH alias:** `ssh raspi` → `andrija@192.168.0.240`
  Key auth set up; `~/.ssh/config` has keepalives and retry for flaky Wi-Fi.
- **Hostname:** `raspi-andrija` (`raspi-andrija.local`)
- **OS:** Raspberry Pi OS Bookworm 64-bit; kernel 6.18 rpi-v8
- **Hardware:** Pi 4B, 8 GB RAM, 30 GB SD, fan cooling; overclocked to 2 GHz
  (`over_voltage=6 arm_freq=2000 gpu_freq=700` in `/boot/firmware/config.txt`)
- **External HDD:** 1.8 TB exFAT (ASMedia 174c:235c enclosure, UAS quirk applied).
  Auto-mounts to `/media/sda1` via udev + `/usr/local/bin/fb-mount-usb`.

## Deployed locations on device

| What | Path |
|------|------|
| Web app (Python) | `/opt/raspimanager/backend/` |
| Web app (built SPA) | `/opt/raspimanager/frontend/dist/` |
| TV UI source | `/usr/local/src/airplay-extras/` |
| TV UI binaries | `/usr/local/bin/` (fb-menu, cec-volume, fb-idle-anim, …) |
| State / favourites | `/var/lib/raspimanager/` |
| Systemd units | `/etc/systemd/system/` |

---

## Repository layout

```
backend/          FastAPI app (all routes, system modules)
frontend/         Vite + React SPA (setup wizard + dashboard)
airplay-extras/   C source for TV UI (fb-menu.c, cec-volume.c, fb-idle-anim.c)
system/           Config files: systemd units, udev rules, samba, journald
scripts/          install.sh, dev-deploy.sh, deploy-tv.sh
image/            pi-gen custom stage (builds a flashable .img — Linux only)
docs/             Architecture notes
INSTALL.md        Step-by-step deployment guide for a new Pi
```

---

## How to push changes

```bash
# Web app (backend + rebuilt frontend):
./scripts/dev-deploy.sh

# TV UI (recompiles C source on device):
./scripts/deploy-tv.sh

# Both use the 'raspi' SSH alias by default.
# Pass a different host as first arg:  ./scripts/dev-deploy.sh andrija@192.168.1.x
```

The install script for a fresh Pi:
```bash
sudo ./scripts/install.sh [--overclock] [--no-airplay] [--no-samba]
```
Full instructions in `INSTALL.md` and at <https://github.com/andrija95aki/RaspiManager/blob/main/INSTALL.md>.

---

## Backend architecture

`backend/raspimanager/`

| Module | Purpose |
|--------|---------|
| `main.py` | FastAPI app, lifespan (watchdog), SPA serving, sidebar injection |
| `config.py` | Settings from env vars; `state_dir`, watchdog flags |
| `state.py` | Persistent device state (`provisioned`, `username`, `wifi_ssid`, …) |
| `auth.py` | Session cookies, password hashing |
| `system/network.py` | nmcli wrappers: scan, connect, AP up/down, connectivity check |
| `system/watchdog.py` | Monitors connectivity; raises captive AP if Wi-Fi drops |
| `system/files.py` | Sandboxed file ops; favourites; remount; mpv playback |
| `system/mpv.py` | mpv JSON IPC: status, pause, sub-delay, sub-settings, track list |
| `system/subtitles.py` | subliminal-based subtitle search + download |
| `system/ytdlp.py` | yt-dlp job manager |
| `system/samba.py` | smbd enable/disable/configure |
| `system/stats.py` | CPU, memory, temperature, processes |
| `system/torrents.py` | qBittorrent WebAPI proxy |
| `routers/files.py` | `/files` page + `/api/files/*` + `/api/mpv/*` |
| `routers/recovery.py` | `/api/recovery/*` — reconnect wizard when watchdog fires |
| `routers/setup.py` | `/api/setup/*` — first-boot wizard |
| `routers/system.py` | Stats, shutdown, apt-update streaming |
| `routers/ytdlp.py` | `/ytdlp` page + `/api/ytdlp/*` |
| `routers/samba.py` | `/api/samba/*` |

Key standalone pages served by the backend (not part of the SPA):
- `/files` → `filemanager.html` (full-featured, uses mpv IPC for subtitle settings)
- `/torrents` → `torrents.html`
- `/ytdlp` → `ytdlp.html`

The SPA sidebar is patched at runtime: `main.py` injects a `<script>` into
`index.html` that adds Files, Torrents, Download nav items to the sidebar DOM.

---

## TV UI architecture (fb-menu.c)

Source: `airplay-extras/fb-menu.c`. Build on device: `sudo /usr/local/src/airplay-extras/build.sh`.

All rendering uses a fixed **1920×1080 virtual canvas** scaled to the real
framebuffer. Coordinates are in virtual pixels.

### Screen state machine

```
MAIN (6-tile grid: AirPlay/Videos/Screensaver/Settings/Status/Music)
├─ AIRPLAY        — AirPlay status info
├─ BROWSER        — video browser  (cwd, ents[], bsel, btop)
├─ PLAYING        — mpv video playback (takes DRM master)
├─ SETTINGS       — resolution, screensaver timeout, sound, volume, reboot
├─ STATUS         — live CPU/MEM/TEMP + torrents + Web UI QR code
├─ MUSIC          — audio browser  (music_cwd, reuses ents[])
└─ PLAYING_MUSIC  — mpv audio + lavfi visualization (takes DRM master)
```

Number keys 1–6 jump directly to the corresponding MAIN tile.

### CEC key map (chars from cec-volume daemon)

`U D L R` = arrows, `E` = OK, `B` = Back, `S` = Stop, `P` = Play, `A` = Pause,
`F` = Fast-fwd, `W` = Rewind, `T` = Subtitle cycle, `G` = Green, `X` = Red,
`Y` = Yellow, `Z` = Blue, `0`–`9` = digits

### Key assignments during video (PLAYING)

- `G` (Green) → subtitle settings OSD menu (sm_open flag; rendered via mpv osd-overlay)
- `T` → cycle subtitle tracks
- `X` → cycle audio track; `Y` → cycle speed; `Z` → stats overlay

### Key assignments during music (PLAYING_MUSIC)

- `G` → next visualization; `Y` → prev visualization
- `Z` → pause / resume; `X` → toggle shuffle
- `R/L` → next/prev track; `B/S` → return to music browser

### Favourites in TV browser

`list_places()` reads `/var/lib/raspimanager/file-favourites.json` (same file as
web UI saves to). Starred entries embed the full path after the display name's
null terminator in `name[256]`. `place_path()` reads it back.

**JSON parsing note:** uses object-by-object parsing (finds each `{…}` block
independently). Earlier cross-object label bleed bug was fixed — don't revert to
advancing only past `"path"` keyword.

### mpv playback args

Video: `--vo=gpu --gpu-context=drm --hwdec=v4l2m2m-copy --video-sync=display-resample --cache=yes --demuxer-max-bytes=128MiB`

Audio + visualization: `--vo=gpu --gpu-context=drm --hwdec=no --force-window=yes --lavfi-complex=<filter>`

---

## Important decisions and gotchas

**journald persistence** — Pi OS ships `40-rpi-volatile-storage.conf` (Storage=volatile).
Override with `system/journald/99-persistent.conf` (the 99- prefix is essential to
sort after 40-). Without this, every reboot erases its own evidence — impossible to
diagnose crashes.

**UAS quirk** — ASMedia 174c:235c USB enclosure has buggy UAS that disconnects
within ~1 second on Pi 4. Fixed by `usb-storage.quirks=174c:235c:u` in cmdline.txt.
Only apply this for that specific chip; don't add to generic installs.

**Samba config** — `system/samba/smb.conf` uses `__OWNER_HOME__` as a placeholder.
`install.sh` substitutes it with the real home dir via `sed`.

**fb-menu.c username** — hardcoded `VIDEOS_DIR "/home/andrija/Videos"` and
`MUSIC_HOME "/home/andrija"`. `install.sh` patches these with `sed` before
compiling. If editing source manually, keep the literal string for sed to find.

**Subtitle JSON parser** — `load_favs()` in fb-menu.c must parse each JSON object
independently. See commit history for the cross-object label bleed bug.

**Browser highlight** — row highlight starts at `ry+2` (not `ry-4`). The -4 offset
extended above the current row into the previous row's space, making selection
appear one row higher than actual bsel.

**Wi-Fi flakiness** — device is on Wi-Fi. SSH connections time out intermittently.
The `raspi` alias has `ConnectionAttempts 10`. Retry rsync/ssh in loops rather than
failing fast.

**No RTC** — Pi 4 has no hardware real-time clock. `fake-hwclock` is installed and
enabled; still syncs via NTP after boot. Without it, clock jumps cause journald to
rotate and lose events.

**exFAT HDD mount race** — udev fires before exFAT is recognised. `fb-mount-usb`
runs `udevadm settle --timeout=5` and retries once after 2 seconds.

---

## Pending / not yet implemented

- **Recovery wizard UI** — backend (`routers/recovery.py`) and frontend
  (`RecoveryWizard.tsx`) are wired. `recovery_mode` flag in `/api/state` drives it.
  Needs end-to-end test with the watchdog actually raising the fallback AP.

- **TV Wi-Fi connect** — on-screen keyboard (T9 + on-screen grid) for entering
  Wi-Fi passwords via CEC remote. Not yet started in fb-menu.c.

- **Dashboard shutdown/apt buttons** — `/api/system/shutdown` and WebSocket
  `/api/system/update/stream` exist but no dashboard UI component yet.

- **Unmount buttons** — requested for both web file manager and TV UI Settings.
  Not yet implemented.

---

## GitHub

Repository: <https://github.com/andrija95aki/RaspiManager>

Push workflow:
```bash
git add -A && git commit -m "message" && git push
```
