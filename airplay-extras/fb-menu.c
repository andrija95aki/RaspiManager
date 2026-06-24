// fb-menu: a TV-style home menu / app launcher for the AirPlay appliance, drawn
// straight into the Linux framebuffer (/dev/fb0, 16bpp RGB565) and driven by the
// TV remote over HDMI-CEC.
//
// Navigation arrives as single bytes on the FIFO /run/fb-menu.in, written by
// cec-volume when the TV forwards remote keys:
//   U D L R = arrows   E = OK/select   B = back
//   P = play   A = pause   S = stop   F = fast-fwd   W = rewind   T = subtitles
//   '0'..'9' = number keys   Z X G Y = blue/red/green/yellow
//
// Screens:
//   MAIN     - 2x2 grid: AirPlay, Videos, Screensaver, Settings
//   AIRPLAY  - info/status for the AirPlay receiver
//   BROWSER  - browse + play local video files (~/Videos and mounted USB) via mpv
//   SETTINGS - resolution (reboot), screensaver timeout, sound output, volume
//
// Local video playback: mpv needs the DRM master, which uxplay holds, so we stop
// airplay.service for the duration and restart it afterwards. mpv is driven via
// its JSON IPC socket (/run/mpv.sock); remote keys are relayed to it.
//
// The screen is only redrawn while something changes / animates; otherwise the
// process blocks on the FIFO (idle CPU ~0%). After `screensaver_timeout` seconds
// with no input on the main screen, the bouncing-shapes screensaver launches and
// runs until the next key.
//
// Build: cc -O2 -Wall -o fb-menu fb-menu.c -lm
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <math.h>
#include <time.h>
#include <errno.h>
#include <poll.h>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <linux/fb.h>
#include "font16x32.h"

#define FIFO_PATH    "/run/fb-menu.in"
#define CMD_FIFO     "/run/fb-menu.cmd"   // line commands (e.g. from the web UI)
#define MPV_SOCK     "/run/mpv.sock"
#define SETTINGS_DIR "/var/lib/fb-menu"
#define CFG_FILE     SETTINGS_DIR "/settings.conf"
#define VIDEOS_DIR   "/home/andrija/Videos"
#define SCREENSAVER  "/usr/local/bin/fb-idle-anim"

// ---- global framebuffer state ----------------------------------------------
// All rendering is done in a fixed 1920x1080 VIRTUAL canvas (W,H) so the layout
// is resolution-independent; blit() scales it to the real framebuffer (fw x fh,
// row stride `stride`). This keeps the UI correctly sized at 720p, 1080p, etc.
static int W, H;              // virtual canvas size (always 1920x1080)
static int fw, fh, stride;    // real framebuffer size + row stride (bytes)
static int *xmap = NULL;      // fb-x -> canvas-x lookup (when scaling)
static uint16_t *bb;          // virtual-res backbuffer
static uint16_t *bg;          // precomputed gradient background
static unsigned char *fb;     // mmap'd framebuffer
static int dump_mode = 0;     // offscreen render-to-PPM (dev/verification)

static volatile sig_atomic_t running = 1;
static void on_term(int s) { (void)s; running = 0; }

// ---- settings ----------------------------------------------------------------
static struct {
    int  scr_timeout;         // screensaver idle timeout, seconds (0 = off)
    char sound[8];            // "hdmi" or "jack"
    int  volume;              // 0..100
} cfg = { 120, "hdmi", 60 };

static void settings_load(void) {
    FILE *f = fopen(CFG_FILE, "r");
    if (!f) return;
    char k[64], v[64];
    while (fscanf(f, "%63[^=]=%63s\n", k, v) == 2) {
        if (!strcmp(k, "scr_timeout")) cfg.scr_timeout = atoi(v);
        else if (!strcmp(k, "sound"))  { strncpy(cfg.sound, v, sizeof cfg.sound - 1); }
        else if (!strcmp(k, "volume")) cfg.volume = atoi(v);
    }
    fclose(f);
}
static void settings_save(void) {
    mkdir(SETTINGS_DIR, 0755);
    FILE *f = fopen(CFG_FILE, "w");
    if (!f) return;
    fprintf(f, "scr_timeout=%d\nsound=%s\nvolume=%d\n", cfg.scr_timeout, cfg.sound, cfg.volume);
    fclose(f);
}

// ---- drawing primitives ------------------------------------------------------
static inline int clamp8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
static inline uint16_t rgb565(int r, int g, int b) {
    r = clamp8(r); g = clamp8(g); b = clamp8(b);
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static uint16_t mix565(uint16_t a, uint16_t b, double t) {
    int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
    int br = (b >> 11) & 0x1F, bg_ = (b >> 5) & 0x3F, bb_ = b & 0x1F;
    return (uint16_t)((((int)(ar + (br - ar) * t)) << 11) |
                      (((int)(ag + (bg_ - ag) * t)) << 5) |
                      ((int)(ab + (bb_ - ab) * t)));
}

static void fill_round(uint16_t *buf, int x0, int y0, int w, int h, int rad, uint16_t c) {
    if (rad > w / 2) rad = w / 2;
    if (rad > h / 2) rad = h / 2;
    int x1 = x0 + w, y1 = y0 + h, cy0 = y0 + rad, cy1 = y1 - rad;
    for (int y = y0; y < y1; y++) {
        if (y < 0 || y >= H) continue;
        int xs = x0, xe = x1;
        if (y < cy0 || y >= cy1) {
            int dy = (y < cy0) ? (cy0 - y) : (y - cy1 + 1);
            int dx = (int)(rad - sqrt((double)rad * rad - (double)dy * dy));
            xs = x0 + dx; xe = x1 - dx;
        }
        if (xs < 0) xs = 0;
        if (xe > W) xe = W;
        uint16_t *row = buf + (size_t)y * W;
        for (int x = xs; x < xe; x++) row[x] = c;
    }
}
static void stroke_round(uint16_t *buf, int x0, int y0, int w, int h, int rad,
                         int th, uint16_t c) {
    if (rad > w / 2) rad = w / 2;
    if (rad > h / 2) rad = h / 2;
    int x1 = x0 + w, y1 = y0 + h, cy0 = y0 + rad, cy1 = y1 - rad;
    for (int y = y0; y < y1; y++) {
        if (y < 0 || y >= H) continue;
        int xs = x0, xe = x1;
        if (y < cy0 || y >= cy1) {
            int dy = (y < cy0) ? (cy0 - y) : (y - cy1 + 1);
            int dx = (int)(rad - sqrt((double)rad * rad - (double)dy * dy));
            xs = x0 + dx; xe = x1 - dx;
        }
        int top = (y < y0 + th) || (y >= y1 - th);
        uint16_t *row = buf + (size_t)y * W;
        for (int x = xs; x < xe; x++) {
            if (x < 0 || x >= W) continue;
            if (top || x < xs + th || x >= xe - th) row[x] = c;
        }
    }
}
static int draw_glyph(uint16_t *buf, int x, int y, char ch, int sc, uint16_t c) {
    if (ch < FONT_LO || ch > FONT_HI) ch = ' ';
    const uint16_t *g = FONT[ch - FONT_LO];
    for (int ry = 0; ry < FONT_H; ry++) {
        uint16_t bits = g[ry];
        for (int rx = 0; rx < FONT_W; rx++) {
            if (!(bits & (0x8000 >> rx))) continue;
            int px = x + rx * sc, py = y + ry * sc;
            for (int sy = 0; sy < sc; sy++) {
                int yy = py + sy;
                if (yy < 0 || yy >= H) continue;
                uint16_t *row = buf + (size_t)yy * W;
                for (int sx = 0; sx < sc; sx++) {
                    int xx = px + sx;
                    if (xx >= 0 && xx < W) row[xx] = c;
                }
            }
        }
    }
    return FONT_W * sc;
}
static int text_w(const char *s, int sc) { return (int)strlen(s) * FONT_W * sc; }
static void draw_text(uint16_t *buf, int x, int y, const char *s, int sc, uint16_t c) {
    for (; *s; s++) x += draw_glyph(buf, x, y, *s, sc, c);
}
static void draw_text_center(uint16_t *buf, int cx, int y, const char *s, int sc, uint16_t c) {
    draw_text(buf, cx - text_w(s, sc) / 2, y, s, sc, c);
}
// draw text clipped/truncated to a max pixel width (adds ".." if cut)
static void draw_text_clip(uint16_t *buf, int x, int y, const char *s, int sc,
                           int maxw, uint16_t c) {
    int cw = FONT_W * sc, n = maxw / cw;
    if (n <= 0) return;
    if ((int)strlen(s) <= n) { draw_text(buf, x, y, s, sc, c); return; }
    char tmp[256];
    int keep = n - 2; if (keep < 0) keep = 0;
    if (keep > (int)sizeof tmp - 3) keep = sizeof tmp - 3;
    memcpy(tmp, s, keep); tmp[keep] = '.'; tmp[keep+1] = '.'; tmp[keep+2] = 0;
    draw_text(buf, x, y, tmp, sc, c);
}

static void build_background(void) {
    for (int y = 0; y < H; y++) {
        double t = (double)y / H;
        uint16_t c = rgb565((int)(18 + 6 * (1 - t)), (int)(20 + 18 * (1 - t)),
                            (int)(40 + 40 * (1 - t)));
        uint16_t *row = bg + (size_t)y * W;
        for (int x = 0; x < W; x++) row[x] = c;
    }
}
static void blit(void) {
    if (dump_mode) return;
    if (fw == W && fh == H) {                       // native 1080p: straight copy
        for (int y = 0; y < H; y++)
            memcpy(fb + (size_t)y * stride, bb + (size_t)y * W, (size_t)W * 2);
        return;
    }
    // scale the virtual canvas to the real framebuffer (nearest-neighbour)
    for (int y = 0; y < fh; y++) {
        int sy = (int)((long)y * H / fh);
        uint16_t *src = bb + (size_t)sy * W;
        uint16_t *dst = (uint16_t *)(fb + (size_t)y * stride);
        for (int x = 0; x < fw; x++) dst[x] = src[xmap[x]];
    }
}
static void dump_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror("dump"); return; }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (size_t i = 0; i < (size_t)W * H; i++) {
        uint16_t p = bb[i];
        unsigned char rgb[3] = { (unsigned char)(((p >> 11) & 0x1F) * 255 / 31),
                                 (unsigned char)(((p >> 5) & 0x3F) * 255 / 63),
                                 (unsigned char)((p & 0x1F) * 255 / 31) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}
static void draw_header(const char *crumb) {
    draw_text(bb, W * 5 / 100, H * 7 / 100, "RPi", 3, rgb565(255, 255, 255));
    draw_text(bb, W * 5 / 100 + text_w("RPi", 3) + 16, H * 7 / 100 + 8,
              crumb, 2, rgb565(120, 130, 160));
}
static void draw_footer(const char *hint) {
    draw_text_center(bb, W / 2, H * 92 / 100, hint, 1, rgb565(110, 120, 150));
}

// =============================== MAIN GRID ===================================
typedef struct { const char *name; uint8_t r, g, b; } App;
static const App APPS[] = {
    { "AirPlay",     0x3a, 0xd0, 0xff },
    { "Videos",      0x35, 0xd6, 0x7a },
    { "Screensaver", 0xb0, 0x7a, 0xff },
    { "Settings",    0x9a, 0xa3, 0xb2 },
    { "Status",      0xff, 0x9f, 0x43 },
    { "Music",       0xff, 0x6b, 0xd6 },
};
#define NAPP ((int)(sizeof(APPS) / sizeof(APPS[0])))
#define COLS 3
#define ROWS 2

static void tile_rect(int i, int *x, int *y, int *w, int *h) {
    int col = i % COLS, row = i / COLS;
    int mx = W * 5 / 100, top = H * 27 / 100, bottom = H * 13 / 100;
    int gx = W / 44, gy = H / 22;
    int gw = (W - 2 * mx - (COLS - 1) * gx) / COLS;
    int gh = (H - top - bottom - (ROWS - 1) * gy) / ROWS;
    *x = mx + col * (gw + gx);
    *y = top + row * (gh + gy);
    *w = gw; *h = gh;
}
static double hx, hy, hw, hh;   // animated highlight rect (MAIN)

static void render_main(int sel) {
    memcpy(bb, bg, (size_t)W * H * 2);
    draw_header("HOME");

    int hxi = (int)(hx + 0.5), hyi = (int)(hy + 0.5);
    int hwi = (int)(hw + 0.5), hhi = (int)(hh + 0.5);
    int pad = H / 90;
    fill_round(bb, hxi - pad, hyi - pad, hwi + 2 * pad, hhi + 2 * pad, H / 36, rgb565(255,255,255));
    stroke_round(bb, hxi - pad, hyi - pad, hwi + 2 * pad, hhi + 2 * pad, H / 36, 4,
                 rgb565(APPS[sel].r, APPS[sel].g, APPS[sel].b));

    for (int i = 0; i < NAPP; i++) {
        int x, y, w, h; tile_rect(i, &x, &y, &w, &h);
        int rad = H / 38;
        uint16_t base = rgb565(34, 38, 52);
        uint16_t accent = rgb565(APPS[i].r, APPS[i].g, APPS[i].b);
        uint16_t face = (i == sel) ? mix565(base, accent, 0.22) : base;
        fill_round(bb, x, y, w, h, rad, face);
        int bs = h * 40 / 100;
        int bx = x + (w - bs) / 2, by = y + h * 14 / 100;
        fill_round(bb, bx, by, bs, bs, bs / 5, accent);
        char letter[2] = { APPS[i].name[0], 0 };
        int gsc = bs / FONT_H; if (gsc < 1) gsc = 1;
        draw_text_center(bb, bx + bs / 2, by + (bs - FONT_H * gsc) / 2, letter, gsc, rgb565(16,18,28));
        uint16_t lcol = (i == sel) ? rgb565(255,255,255) : rgb565(170,178,196);
        int lsc = (text_w(APPS[i].name, 2) < w - 20) ? 2 : 1;   // shrink if it won't fit
        draw_text_center(bb, x + w / 2, y + h * 66 / 100, APPS[i].name, lsc, lcol);
        // number hint bottom-left of tile (1-indexed)
        char nkey[3]; snprintf(nkey, sizeof nkey, "%d", i + 1);
        draw_text(bb, x + 10, y + h - FONT_H * 1 - 8, nkey, 1, rgb565(80, 85, 100));
    }
    draw_footer("ARROWS/1-6: SELECT     OK: OPEN");
    blit();
}

// =============================== AIRPLAY ======================================
static int svc_active(const char *unit) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "systemctl is-active --quiet %s", unit);
    return system(cmd) == 0;
}
static void render_airplay(void) {
    memcpy(bb, bg, (size_t)W * H * 2);
    draw_header("AIRPLAY");
    int vid = svc_active("airplay.service"), aud = svc_active("shairport-sync.service");
    int cx = W / 2, y = H * 30 / 100;
    fill_round(bb, cx - W*30/100, y, W*60/100, H*44/100, H/30, rgb565(28,32,46));
    draw_text_center(bb, cx, y + H*5/100, "RPi AirPlay", 3, rgb565(255,255,255));
    draw_text_center(bb, cx, y + H*15/100, "CAST FROM IPHONE / IPAD / MAC", 1, rgb565(150,160,185));

    char line[128];
    snprintf(line, sizeof line, "VIDEO RECEIVER:  %s", vid ? "READY" : "OFF");
    draw_text_center(bb, cx, y + H*24/100, line, 2, vid ? rgb565(80,220,130) : rgb565(220,90,90));
    snprintf(line, sizeof line, "AUDIO RECEIVER:  %s", aud ? "READY" : "OFF");
    draw_text_center(bb, cx, y + H*31/100, line, 2, aud ? rgb565(80,220,130) : rgb565(220,90,90));
    draw_footer("BACK: HOME");
    blit();
}

// =============================== BROWSER ======================================
#define MAXENT 1024
typedef struct { char name[256]; int is_dir; } Entry;
static Entry ents[MAXENT];
static int   nent = 0;
static char  cwd[PATH_MAX] = "";     // "" = the synthetic "Places" root
static int   bsel = 0, btop = 0;     // browser selection + scroll offset

static int has_video_ext(const char *n) {
    const char *dot = strrchr(n, '.');
    if (!dot) return 0;
    const char *ex[] = {".mp4",".mkv",".avi",".mov",".m4v",".webm",".ts",
                        ".m2ts",".wmv",".flv",".mpg",".mpeg",".vob",0};
    for (int i = 0; ex[i]; i++) if (!strcasecmp(dot, ex[i])) return 1;
    return 0;
}
static int has_audio_ext(const char *n) {
    const char *dot = strrchr(n, '.');
    if (!dot) return 0;
    const char *ex[] = {".mp3",".flac",".ogg",".wav",".aac",".m4a",
                        ".opus",".wma",".ape",".aiff",".mka",".ac3",
                        ".dts",".alac",".m4b",".oga",".spx",0};
    for (int i = 0; ex[i]; i++) if (!strcasecmp(dot, ex[i])) return 1;
    return 0;
}
static int ent_cmp(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir;   // dirs first
    return strcasecmp(x->name, y->name);
}
// Favourites file written by the RaspiManager web file manager.
#define FAVS_FILE "/var/lib/raspimanager/file-favourites.json"
// Favourite root paths (populated by list_places, used for back-navigation).
#define MAXFAVS 32
static char fav_roots[MAXFAVS][PATH_MAX];
static int  n_fav_roots = 0;

// Parse the favourites JSON and call cb(label, path) for each entry.
// Walks object-by-object so each {…} is parsed independently — avoids the
// cross-object label bleed that occurs when advancing only past "path".
static void load_favs(void (*cb)(const char *, const char *)) {
    FILE *f = fopen(FAVS_FILE, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f);
    if (sz <= 0 || sz > 65536) { fclose(f); return; }
    char *buf = malloc(sz + 1);
    if (!buf) { fclose(f); return; }
    if (fread(buf, 1, sz, f) != (size_t)sz) { free(buf); fclose(f); return; }
    buf[sz] = 0; fclose(f);

    char *p = buf;
    while (*p) {
        // Find the start of a JSON object.
        char *obj = strchr(p, '{');
        if (!obj) break;
        // Find matching closing brace.
        char *end = obj + 1; int depth = 1;
        while (*end && depth > 0) {
            if (*end == '{') depth++;
            else if (*end == '}') depth--;
            end++;
        }
        // Extract "path" from within [obj, end).
        char path[PATH_MAX] = "", label[128] = "";
        char *pk = strstr(obj, "\"path\"");
        if (pk && pk < end) {
            char *pv = strchr(pk + 6, '"');
            if (pv && pv < end) {
                pv++;
                int i = 0;
                while (*pv && *pv != '"' && i < (int)sizeof path - 1) path[i++] = *pv++;
                path[i] = 0;
            }
        }
        // Extract "label" from within [obj, end).
        char *lk = strstr(obj, "\"label\"");
        if (lk && lk < end) {
            char *lv = strchr(lk + 7, '"');
            if (lv && lv < end) {
                lv++;
                int i = 0;
                while (*lv && *lv != '"' && i < (int)sizeof label - 1) label[i++] = *lv++;
                label[i] = 0;
            }
        }
        if (path[0] && label[0]) cb(label, path);
        p = end;   // advance past the entire object
    }
    free(buf);
}

// Callback used by list_places to add each favourite as a Places entry.
static void _add_fav(const char *label, const char *path) {
    if (nent >= MAXENT) return;
    // Skip if the path doesn't exist
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    // Display name: "★ <label>" stored in name[]; actual path after the null terminator.
    // This works because:
    //   • Drawing functions, strcmp, strlen all stop at the first '\0' → display label only.
    //   • place_path() reads the byte after strlen(name)+1 and checks if it starts with '/'.
    char *nm = ents[nent].name;
    // "★" = U+2605, UTF-8: E2 98 85
    int dlen = snprintf(nm, 128, "\xe2\x98\x85 %s", label);
    if (dlen > 0 && (size_t)(dlen + 1 + strlen(path)) < sizeof ents[nent].name)
        memcpy(nm + dlen + 1, path, strlen(path) + 1);  // embed path after the \0
    ents[nent].is_dir = 1;
    nent++;
    // Register as a favourite root for back-navigation
    if (n_fav_roots < MAXFAVS)
        strncpy(fav_roots[n_fav_roots++], path, PATH_MAX - 1);
}

// Build the synthetic root: Videos, starred favourites, then mounted removables.
static void list_places(void) {
    nent = 0;
    n_fav_roots = 0;
    system("/usr/local/bin/fb-mount-usb >/dev/null 2>&1");
    if (nent < MAXENT) { strcpy(ents[nent].name, "Videos"); ents[nent].is_dir = 1; nent++; }
    // Starred favourites from the web file manager
    load_favs(_add_fav);
    // Mounted removable filesystems
    FILE *m = fopen("/proc/mounts", "r");
    if (m) {
        char dev[128], mp[256], rest[256];
        while (fscanf(m, "%127s %255s %255[^\n]\n", dev, mp, rest) >= 2) {
            if ((!strncmp(mp, "/media/", 7) || !strncmp(mp, "/mnt/", 5) ||
                 !strncmp(mp, "/run/media/", 11)) && nent < MAXENT) {
                // Skip only if this exact mount path is already a favourite.
                int already = 0;
                for (int fi = 0; fi < n_fav_roots; fi++)
                    if (!strcmp(fav_roots[fi], mp)) { already = 1; break; }
                if (!already) {
                    strncpy(ents[nent].name, mp, sizeof ents[nent].name - 1);
                    ents[nent].is_dir = 1; nent++;
                }
            }
        }
        fclose(m);
    }
    bsel = btop = 0;
}
// Resolve the real path for a Places-root entry.
// - "Videos"  → ~/Videos
// - starred favourites → path encoded after the name's null terminator
// - anything else → name is the literal path (e.g. /media/sda1)
static void place_path(const Entry *e, char *out, size_t n) {
    if (!strcmp(e->name, "Videos")) { snprintf(out, n, "%s", VIDEOS_DIR); return; }
    // Favourite: check for embedded path after the display-name null terminator.
    size_t nl = strlen(e->name);
    const char *emb = e->name + nl + 1;
    if (emb < e->name + sizeof(((Entry*)0)->name) && emb[0] == '/') {
        strncpy(out, emb, n - 1); out[n-1] = 0; return;
    }
    snprintf(out, n, "%s", e->name);
}
static void list_dir(const char *path) {
    nent = 0;
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && nent < MAXENT) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX];
        snprintf(full, sizeof full, "%s/%s", path, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        int isd = S_ISDIR(st.st_mode);
        if (!isd && !has_video_ext(de->d_name)) continue;
        strncpy(ents[nent].name, de->d_name, sizeof ents[nent].name - 1);
        ents[nent].name[sizeof ents[nent].name - 1] = 0;
        ents[nent].is_dir = isd; nent++;
    }
    closedir(d);
    qsort(ents, nent, sizeof(Entry), ent_cmp);
    bsel = btop = 0;
}
static void render_browser(void) {
    memcpy(bb, bg, (size_t)W * H * 2);
    draw_header("VIDEOS");
    const char *loc = cwd[0] ? cwd : "Places";
    draw_text(bb, W*5/100, H*17/100, loc, 1, rgb565(140,150,175));

    int x = W*5/100, top = H*23/100, rowh = H*7/100, vis = (H*66/100) / rowh;
    if (bsel < btop) btop = bsel;
    if (bsel >= btop + vis) btop = bsel - vis + 1;

    if (nent == 0)
        draw_text(bb, x, top + rowh, "(no video files here)", 1, rgb565(150,150,150));

    for (int i = 0; i < vis && btop + i < nent; i++) {
        int idx = btop + i, ry = top + i * rowh;
        Entry *e = &ents[idx];
        if (idx == bsel)
            fill_round(bb, x - 10, ry + 2, W - 2*(x-10), rowh - 4, H/50, rgb565(46,86,120));
        uint16_t col = idx == bsel ? rgb565(255,255,255) : rgb565(190,198,214);
        const char *icon = e->is_dir ? "[+] " : "    ";
        char label[300]; snprintf(label, sizeof label, "%s%s", icon, e->name);
        draw_text_clip(bb, x + 8, ry + (rowh - FONT_H)/2 - 2, label, 1, W - 2*x - 40, col);
    }
    // scrollbar
    if (nent > vis) {
        int track_h = vis * rowh, th = track_h * vis / nent;
        int ty = top + (track_h - th) * btop / (nent - vis);
        fill_round(bb, W - W*4/100, ty, 8, th, 4, rgb565(120,130,160));
    }
    draw_footer("OK: OPEN/PLAY    BACK: UP");
    blit();
}

// =============================== SETTINGS =====================================
enum { S_RES = 0, S_SCR, S_SND, S_VOL, S_REBOOT, S_NSET };
static int ssel = 0;
static char conn_name[32] = "HDMI-A-1";
static char modes[16][16]; static int nmodes = 0, cur_mode = 0;
static int need_reboot = 0;

// read the currently-forced mode from the kernel cmdline (video=<conn>:WxH);
// returns "" if none (= Auto / native).
static void current_cmdline_mode(char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen("/boot/firmware/cmdline.txt", "r");
    if (!f) f = fopen("/boot/cmdline.txt", "r");
    if (!f) return;
    char buf[1024]; if (!fgets(buf, sizeof buf, f)) { fclose(f); return; }
    fclose(f);
    char needle[48]; snprintf(needle, sizeof needle, "video=%s:", conn_name);
    char *p = strstr(buf, needle);
    if (!p) return;
    p += strlen(needle);
    size_t i = 0;
    while (i < n - 1 && p[i] && p[i] != ' ' && p[i] != '\n' && p[i] != '@') { out[i] = p[i]; i++; }
    out[i] = 0;
}

static void detect_modes(void) {
    DIR *d = opendir("/sys/class/drm");
    char dir[PATH_MAX] = "";
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strncmp(de->d_name, "card", 4) || !strstr(de->d_name, "HDMI")) continue;
            char st[PATH_MAX], buf[32] = "";
            snprintf(st, sizeof st, "/sys/class/drm/%s/status", de->d_name);
            FILE *f = fopen(st, "r");
            if (f) { if (fscanf(f, "%31s", buf) != 1) buf[0]=0; fclose(f); }
            if (strcmp(buf, "connected")) continue;
            const char *dash = strchr(de->d_name, '-');  // card1-HDMI-A-1 -> HDMI-A-1
            if (dash) strncpy(conn_name, dash + 1, sizeof conn_name - 1);
            snprintf(dir, sizeof dir, "/sys/class/drm/%s/modes", de->d_name);
            break;
        }
        closedir(d);
    }
    // Slot 0 is always "Auto" (native EDID mode; clears the forced video= token)
    // so the user can always get back to the TV's preferred resolution.
    strcpy(modes[0], "Auto"); nmodes = 1;
    FILE *f = dir[0] ? fopen(dir, "r") : NULL;
    if (f) {
        char line[32];
        while (fgets(line, sizeof line, f) && nmodes < 16) {
            line[strcspn(line, "\n")] = 0;
            if (strchr(line, 'i') || !line[0]) continue;   // skip interlaced/blank
            int dup = 0;
            for (int i = 0; i < nmodes; i++) if (!strcmp(modes[i], line)) dup = 1;
            if (!dup) { strncpy(modes[nmodes], line, 15); modes[nmodes][15]=0; nmodes++; }
        }
        fclose(f);
    }
    // Point the selector at whatever the cmdline currently forces (else Auto).
    char cur[16]; current_cmdline_mode(cur, sizeof cur);
    cur_mode = 0;
    for (int i = 0; i < nmodes; i++) if (!strcmp(modes[i], cur)) { cur_mode = i; break; }
}
static const char *scr_label(int s) {
    static char b[16];
    if (s == 0) return "Off";
    if (s % 60 == 0) snprintf(b, sizeof b, "%dm", s/60); else snprintf(b, sizeof b, "%ds", s);
    return b;
}
static void apply_volume(void) {
    char cmd[160];
    int card = strcmp(cfg.sound, "jack") == 0 ? 0 : 1;
    // The 3.5mm card has a "PCM" control; HDMI volume is normally the TV's job,
    // but we set it if a control exists. Errors are harmless.
    snprintf(cmd, sizeof cmd, "amixer -c %d set PCM %d%% >/dev/null 2>&1 || "
                              "amixer -c %d set Master %d%% >/dev/null 2>&1",
             card, cfg.volume, card, cfg.volume);
    (void)system(cmd);
}
static void render_settings(void) {
    memcpy(bb, bg, (size_t)W * H * 2);
    draw_header("SETTINGS");
    int x = W*8/100, top = H*24/100, rowh = H*11/100;
    const char *names[S_NSET] = { "Resolution", "Screensaver", "Sound output", "Volume", "Reboot" };
    char val[S_NSET][32];
    snprintf(val[S_RES], 32, "%s", nmodes ? modes[cur_mode] : "?");
    snprintf(val[S_SCR], 32, "%s", scr_label(cfg.scr_timeout));
    snprintf(val[S_SND], 32, "%s", strcmp(cfg.sound,"jack")==0 ? "3.5mm Jack" : "HDMI (TV)");
    snprintf(val[S_VOL], 32, "%d%%", cfg.volume);
    snprintf(val[S_REBOOT], 32, "%s", need_reboot ? "needed -> OK" : "OK to apply");

    for (int i = 0; i < S_NSET; i++) {
        int ry = top + i * rowh;
        if (i == ssel)
            fill_round(bb, x - 16, ry - 6, W - 2*(x-16), rowh - 12, H/44, rgb565(40,52,74));
        uint16_t col = i == ssel ? rgb565(255,255,255) : rgb565(190,198,214);
        draw_text(bb, x, ry + (rowh - FONT_H)/2 - 4, names[i], 1, col);
        if (i != S_REBOOT) {
            const char *arrows = (i == ssel) ? "< " : "  ";
            int vx = W*60/100;
            draw_text(bb, vx, ry + (rowh - FONT_H)/2 - 4, arrows, 1, rgb565(120,200,255));
            draw_text(bb, vx + text_w("< ",1), ry + (rowh - FONT_H)/2 - 4, val[i], 1, col);
            if (i == ssel) draw_text(bb, vx + text_w("< ",1) + text_w(val[i],1) + 8,
                                     ry + (rowh - FONT_H)/2 - 4, " >", 1, rgb565(120,200,255));
        } else {
            draw_text(bb, W*60/100, ry + (rowh - FONT_H)/2 - 4, val[i], 1,
                      need_reboot ? rgb565(255,180,80) : rgb565(150,160,185));
        }
    }
    draw_footer("LEFT/RIGHT: CHANGE    OK: APPLY    BACK: HOME");
    blit();
}

// ============================ mpv PLAYBACK ====================================
static pid_t mpv_pid = 0;

#define STRINGIFY_INNER(x) #x
#define STRINGIFY(x) STRINGIFY_INNER(x)
// Forward-declared so sm_* code below can call them before their definitions.
static void mpv_cmd(const char *json);
static void mpv_get(const char *prop, char *out, size_t n);

// ---- Subtitle menu (OSD overlay drawn by mpv during PLAYING) ----------------
typedef struct { int id; char lang[16]; char title[64]; int external; int selected; } SmTr;
static SmTr  sm_trk[16];
static int   sm_n    = 0;   // number of sub tracks fetched
static int   sm_open = 0;   // is sub menu currently shown?
static int   sm_row  = 0;   // highlighted row: 0=Off, 1..sm_n=tracks, sm_n+1=SIZE, sm_n+2=OFFSET
#define SM_ROW_SIZE   (sm_n + 1)
#define SM_ROW_OFFSET (sm_n + 2)
#define SM_NROWS      (sm_n + 3)   // Off + tracks + SIZE + OFFSET
#define SM_OVL_ID     42           // overlay id (won't clash with mpv internal overlays)

// JSON-escape src into dst (for embedding in a JSON string value).
static void sm_jesc(const char *src, char *dst, size_t n) {
    char *d = dst, *end = dst + n - 3;
    while (*src && d < end) {
        if      (*src == '"')  { *d++='\\'; *d++='"'; }
        else if (*src == '\\') { *d++='\\'; *d++='\\'; }
        else if (*src == '\n') { *d++='\\'; *d++='n';  }
        else                   { *d++ = *src; }
        src++;
    }
    *d = 0;
}

// Read the track-list from mpv IPC and populate sm_trk[].
static void sm_fetch(void) {
    sm_n = 0;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct sockaddr_un sa; memset(&sa,0,sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, MPV_SOCK, sizeof sa.sun_path-1);
    if (connect(fd,(struct sockaddr*)&sa,sizeof sa)<0) { close(fd); return; }
    struct timeval tv = {1,0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    const char *req = "{\"command\":[\"get_property\",\"track-list\"]}\n";
    write(fd, req, strlen(req));
    char buf[8192]; int tot=0;
    while (tot < (int)sizeof buf-1) {
        int r = read(fd, buf+tot, sizeof buf-1-tot);
        if (r <= 0) break;
        tot += r;
        if (memchr(buf,'\n',tot)) break;
    }
    buf[tot]=0; close(fd);
    // Parse: walk JSON objects, collect those with "type":"sub"
    char *p = buf;
    while (*p && sm_n < 16) {
        char *obj = strchr(p,'{');
        if (!obj) break;
        // find matching closing brace
        char *e = obj+1; int depth=1;
        while (*e && depth>0) { if(*e=='{') depth++; else if(*e=='}') depth--; e++; }
        char blk[512]; int bl=(int)(e-obj); if(bl>(int)sizeof blk-1) bl=sizeof blk-1;
        memcpy(blk,obj,bl); blk[bl]=0;
        if (strstr(blk,"\"type\":\"sub\"")) {
            SmTr *t = &sm_trk[sm_n];
            char *f;
            f = strstr(blk,"\"id\":"); t->id = f?atoi(f+5):0;
            t->lang[0]=0;
            f = strstr(blk,"\"lang\":\"");
            if(f){ f+=8; int i=0; while(*f&&*f!='"'&&i<15) t->lang[i++]=*f++; t->lang[i]=0; }
            t->title[0]=0;
            f = strstr(blk,"\"title\":\"");
            if(f){ f+=9; int i=0; while(*f&&*f!='"'&&i<63) t->title[i++]=*f++; t->title[i]=0; }
            t->external  = strstr(blk,"\"external\":true") != NULL;
            t->selected  = strstr(blk,"\"selected\":true") != NULL;
            sm_n++;
        }
        p = e;
    }
}

// Render (or clear) the subtitle OSD overlay.
static void sm_render(void) {
    if (!sm_open) {
        mpv_cmd("{\"command\":[\"osd-overlay\"," STRINGIFY(SM_OVL_ID) ",\"none\",\"\",1920,1080]}");
        return;
    }
    char sid_s[16], delay_s[32], scale_s[32];
    mpv_get("sid",       sid_s,   sizeof sid_s);
    mpv_get("sub-delay", delay_s, sizeof delay_s);
    mpv_get("sub-scale", scale_s, sizeof scale_s);
    int   cur_sid = (sid_s[0] && strcmp(sid_s,"no")) ? atoi(sid_s) : -1;
    float delay   = delay_s[0] ? atof(delay_s) : 0.0f;
    float scale   = scale_s[0] ? atof(scale_s) : 1.0f;

    // Virtual canvas: 1920x1080.  Panel top-left corner.
    int px=60, py=50, pw=660, row_h=48;
    int ph = 70 + SM_NROWS*row_h + 45;  // header + rows + footer

    // Build multi-event ASS string.
    // Events are separated by actual \n; each carries its own \pos() tag.
    char ass[6144]; ass[0]=0;
    char *a = ass;
    int rem = (int)sizeof ass;
#define APND(...) do { int _n=snprintf(a,rem,__VA_ARGS__); a+=_n; rem-=_n; } while(0)

    // Background rectangle (draw mode, semi-transparent black)
    APND("{\\an7\\pos(%d,%d)\\1c&H000000&\\1a&H80&\\bord0\\shad0\\p1}"
         "m 0 0 l %d 0 l %d %d l 0 %d{\\p0}", px, py, pw, pw, ph, ph);

    // Title bar
    APND("\n{\\an7\\pos(%d,%d)\\1c&HFFFFFF&\\bord2\\shad1\\fs28\\b1}=== SUBTITLES ===",
         px+18, py+14);

    int y = py + 68;

    // Off row (row 0)
    int is_off = (cur_sid <= 0);
    APND("\n{\\an7\\pos(%d,%d)\\1c&H%s&\\bord2\\shad1\\fs24}%s [%s]  Off",
         px+18, y,
         (sm_row==0) ? "00FFFF" : (is_off ? "78FF78" : "DDDDDD"),
         (sm_row==0) ? ">>" : "  ", is_off ? "*" : " ");
    y += row_h;

    // Track rows
    for (int i=0; i<sm_n; i++) {
        SmTr *t = &sm_trk[i]; int row = i+1;
        int is_cur = (cur_sid == t->id);
        char lbl[72];
        if (t->title[0] && t->lang[0])
            snprintf(lbl,sizeof lbl,"%s [%s]%s", t->title, t->lang, t->external?" (ext)":"");
        else if (t->title[0])
            snprintf(lbl,sizeof lbl,"%s%s", t->title, t->external?" (ext)":"");
        else if (t->lang[0])
            snprintf(lbl,sizeof lbl,"%s%s", t->lang, t->external?" (ext)":"");
        else
            snprintf(lbl,sizeof lbl,"Track %d%s", t->id, t->external?" (ext)":"");
        APND("\n{\\an7\\pos(%d,%d)\\1c&H%s&\\bord2\\shad1\\fs24}%s [%s]  %s",
             px+18, y,
             (sm_row==row) ? "00FFFF" : (is_cur ? "78FF78" : "DDDDDD"),
             (sm_row==row) ? ">>" : "  ", is_cur ? "*" : " ", lbl);
        y += row_h;
    }

    // SIZE row
    APND("\n{\\an7\\pos(%d,%d)\\1c&H%s&\\bord2\\shad1\\fs24}%s  SIZE    < %.2fx >",
         px+18, y,
         (sm_row==SM_ROW_SIZE) ? "00FFFF" : "AAAAAA",
         (sm_row==SM_ROW_SIZE) ? ">>" : "  ", scale);
    y += row_h;

    // OFFSET row
    APND("\n{\\an7\\pos(%d,%d)\\1c&H%s&\\bord2\\shad1\\fs24}%s  OFFSET  < %+.3fs >",
         px+18, y,
         (sm_row==SM_ROW_OFFSET) ? "00FFFF" : "AAAAAA",
         (sm_row==SM_ROW_OFFSET) ? ">>" : "  ", delay);
    y += row_h + 6;

    // Footer
    APND("\n{\\an7\\pos(%d,%d)\\1c&H888888&\\bord1\\shad0\\fs20}"
         "[Back] close  [OK] select  [</>/U/D] navigate",
         px+18, y);
#undef APND

    // JSON-escape and send as osd-overlay
    char esc[sizeof ass * 2];
    sm_jesc(ass, esc, sizeof esc);
    char cmd[sizeof esc + 80];
    snprintf(cmd, sizeof cmd,
        "{\"command\":[\"osd-overlay\",%d,\"ass-events\",\"%s\",1920,1080]}",
        SM_OVL_ID, esc);
    mpv_cmd(cmd);
}

static void mpv_cmd(const char *json) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return;
    struct sockaddr_un a; memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, MPV_SOCK, sizeof a.sun_path - 1);
    if (connect(s, (struct sockaddr *)&a, sizeof a) == 0)
        dprintf(s, "%s\n", json);
    close(s);
}
// Read a property's value as a string over IPC into out. mpv does NOT expand
// ${prop} in show-text sent via the JSON socket (that only happens for input.conf
// bindings), so we fetch the value here and substitute it ourselves.
static void mpv_get(const char *prop, char *out, size_t n) {
    out[0] = 0;
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return;
    struct sockaddr_un a; memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, MPV_SOCK, sizeof a.sun_path - 1);
    if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) {
        struct timeval tv = { 0, 300000 };           // 300ms read timeout
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        dprintf(s, "{\"command\":[\"get_property_string\",\"%s\"]}\n", prop);
        char buf[512]; int r = read(s, buf, sizeof buf - 1);
        if (r > 0) {
            buf[r] = 0;
            char *d = strstr(buf, "\"data\":");
            if (d) {
                d += 7; while (*d == ' ') d++;
                if (*d == '"') {                       // string value
                    d++; size_t i = 0;
                    while (*d && *d != '"' && i < n - 1) out[i++] = *d++;
                    out[i] = 0;
                } else {                               // bare number / literal
                    size_t i = 0;
                    while (*d && *d != ',' && *d != '}' && i < n - 1) out[i++] = *d++;
                    out[i] = 0;
                }
            }
        }
    }
    close(s);
}
// Show "<label>: <value><suffix>" using the real property value.
static void mpv_osd_prop(const char *label, const char *prop, const char *suffix) {
    char v[64]; mpv_get(prop, v, sizeof v);
    if (!v[0]) return;
    if (strchr(v, '.')) {                              // trim trailing zeros on floats
        char *e = v + strlen(v) - 1;
        while (e > v && *e == '0') *e-- = 0;
        if (*e == '.') *e = 0;
    }
    char msg[200];
    snprintf(msg, sizeof msg, "{\"command\":[\"show-text\",\"%s: %s%s\",1500]}", label, v, suffix);
    mpv_cmd(msg);
}
static void play_file(const char *path) {
    unlink(MPV_SOCK);
    (void)system("systemctl stop airplay.service");   // free the DRM master
    memset(fb, 0, (size_t)stride * fh);

    // mpv needs each option as a single "--opt=value" token.
    char adev[80], vol[24];
    if (strcmp(cfg.sound, "jack") == 0)
        snprintf(adev, sizeof adev, "--audio-device=alsa/plughw:CARD=Headphones");
    else
        snprintf(adev, sizeof adev, "--audio-device=alsa/plughw:vc4hdmi0");
    snprintf(vol, sizeof vol, "--volume=%d", cfg.volume);

    mpv_pid = fork();
    if (mpv_pid == 0) {
        char *argv[] = {
            "mpv", "--really-quiet", "--fs",
            "--vo=gpu", "--gpu-context=drm",
            // v4l2m2m-copy: Pi 4 hardware decode (H.264/HEVC/VP9) with copy-back.
            // More reliable than --hwdec=auto with the DRM output path.
            "--hwdec=v4l2m2m-copy",
            "--video-sync=display-resample",  // smooth sync to display refresh
            "--cache=yes", "--demuxer-max-bytes=128MiB",
            "--input-ipc-server=" MPV_SOCK,
            "--sub-auto=fuzzy", "--slang=en,eng",
            adev, vol, "--", (char *)path, NULL
        };
        execvp("mpv", argv);
        _exit(127);
    }
}
static void stop_playback_cleanup(void) {
    sm_open = 0;  // always dismiss the subtitle menu when playback ends
    if (mpv_pid > 0) {
        mpv_cmd("{ \"command\": [\"quit\"] }");
        for (int i = 0; i < 30 && waitpid(mpv_pid, NULL, WNOHANG) == 0; i++) {
            struct timespec ts = { 0, 100000000 }; nanosleep(&ts, NULL);
        }
        kill(mpv_pid, SIGKILL);
        waitpid(mpv_pid, NULL, 0);
        mpv_pid = 0;
    }
    unlink(MPV_SOCK);
    (void)system("systemctl start airplay.service");
}
// helper: run an mpv command and pop an OSD bar showing time/position
static void mpv_seek(const char *cmd) { mpv_cmd(cmd); mpv_cmd("{\"command\":[\"show-progress\"]}"); }

// On-screen controls legend shown while paused (mpv owns the display, so it is
// drawn via mpv's OSD). Stays up for 60s; cleared when playback resumes.
#define PAUSE_LEGEND \
    "{\"command\":[\"show-text\",\"|| PAUSED  -  REMOTE CONTROLS\\n" \
    "OK: play/pause     Left/Right: seek 10s     Rewind/FastFwd: 60s\\n" \
    "Up/Down: volume     0-9: jump to 0-90%\\n" \
    "SUBTITLE: cycle track     GREEN: subtitle settings menu\\n" \
    "RED: audio track     YELLOW: speed     BLUE: stats\\n" \
    "STOP or BACK: exit\",60000]}"
#define OSD_CLEAR "{\"command\":[\"show-text\",\"\",1]}"

// relay one remote key to mpv during playback. returns 1 if playback should end.
// Most actions pop an on-screen OSD message so the user sees what changed.
static int mpv_key(char c) {
    // ---- subtitle menu intercepts keys when open ----------------------------
    if (sm_open) {
        switch (c) {
            case 'B': case 'b':
                // Back: close menu (don't quit playback)
                sm_open = 0; sm_render();
                mpv_cmd(OSD_CLEAR);
                return 0;
            case 'U': case 'u':
                if (sm_row > 0) { sm_row--; sm_render(); }
                return 0;
            case 'D': case 'd':
                if (sm_row < SM_NROWS-1) { sm_row++; sm_render(); }
                return 0;
            case 'T': case 't':
            case 'G': case 'g':
                // T or Green again: close sub menu
                sm_open = 0; sm_render();
                mpv_cmd(OSD_CLEAR);
                return 0;
            case 'E': case 'e': case 'R': case 'r':
                // OK or Right: activate the selected row
                if (sm_row == 0) {
                    mpv_cmd("{\"command\":[\"set\",\"sid\",\"no\"]}");
                    mpv_cmd("{\"command\":[\"show-text\",\"Subtitles: Off\",1200]}");
                } else if (sm_row <= sm_n) {
                    char cmd[80];
                    snprintf(cmd, sizeof cmd,
                        "{\"command\":[\"set\",\"sid\",%d]}", sm_trk[sm_row-1].id);
                    mpv_cmd(cmd);
                    mpv_osd_prop("Subtitle track", "sid", "");
                } else if (sm_row == SM_ROW_SIZE) {
                    mpv_cmd("{\"command\":[\"add\",\"sub-scale\",0.1]}");
                    mpv_osd_prop("Sub size", "sub-scale", "x");
                } else if (sm_row == SM_ROW_OFFSET) {
                    mpv_cmd("{\"command\":[\"add\",\"sub-delay\",0.1]}");
                    mpv_osd_prop("Sub offset", "sub-delay", "s");
                }
                sm_render();
                return 0;
            case 'L': case 'l':
                // Left: decrease value on SIZE/OFFSET rows
                if (sm_row == SM_ROW_SIZE) {
                    mpv_cmd("{\"command\":[\"add\",\"sub-scale\",-0.1]}");
                    mpv_osd_prop("Sub size", "sub-scale", "x");
                } else if (sm_row == SM_ROW_OFFSET) {
                    mpv_cmd("{\"command\":[\"add\",\"sub-delay\",-0.1]}");
                    mpv_osd_prop("Sub offset", "sub-delay", "s");
                } else if (sm_row > 0) {
                    sm_row--; // also navigate up for track rows
                }
                sm_render();
                return 0;
            default:
                // Other keys: pass through to mpv (e.g. numbers for seek)
                break;
        }
        // For any key not handled above (while menu is open), refresh the menu
        sm_render();
        return 0;
    }

    // ---- normal playback key handling ---------------------------------------
    switch (c) {
        case 'S': case 'B': return 1;                                   // stop / back -> quit
        case 'E': mpv_cmd("{\"command\":[\"cycle\",\"pause\"]}");       // OK toggles pause
                  mpv_cmd(PAUSE_LEGEND); break;
        case 'P': mpv_cmd("{\"command\":[\"set\",\"pause\",\"no\"]}");
                  mpv_cmd(OSD_CLEAR); break;
        case 'A': mpv_cmd("{\"command\":[\"set\",\"pause\",\"yes\"]}");
                  mpv_cmd(PAUSE_LEGEND); break;
        case 'R': mpv_seek("{\"command\":[\"seek\",10]}");  break;
        case 'L': mpv_seek("{\"command\":[\"seek\",-10]}"); break;
        case 'F': mpv_seek("{\"command\":[\"seek\",60]}");  break;
        case 'W': mpv_seek("{\"command\":[\"seek\",-60]}"); break;
        case 'U': mpv_cmd("{\"command\":[\"add\",\"volume\",5]}");
                  mpv_osd_prop("Volume", "volume", "%"); break;
        case 'D': mpv_cmd("{\"command\":[\"add\",\"volume\",-5]}");
                  mpv_osd_prop("Volume", "volume", "%"); break;
        case 'T': mpv_cmd("{\"command\":[\"cycle\",\"sub\"]}");   // T cycles subtitle track
                  mpv_osd_prop("Subtitle", "sid", ""); break;
        case 'G': // Green opens the subtitle settings menu
                  sm_row = 0; sm_fetch(); sm_open = 1; sm_render();
                  break;
        case 'X': mpv_cmd("{\"command\":[\"cycle\",\"audio\"]}");
                  mpv_osd_prop("Audio track", "aid", ""); break;
        case 'Y': mpv_cmd("{\"command\":[\"cycle-values\",\"speed\",\"1.0\",\"1.25\",\"1.5\",\"2.0\",\"0.5\"]}");
                  mpv_osd_prop("Speed", "speed", "x"); break;
        case 'Z': mpv_cmd("{\"command\":[\"script-binding\",\"stats/display-stats-toggle\"]}"); break;
        default:
            if (c >= '0' && c <= '9') {
                char j[80]; snprintf(j, sizeof j,
                    "{\"command\":[\"seek\",%d,\"absolute-percent\"]}", (c - '0') * 10);
                mpv_seek(j);
            }
            break;
    }
    return 0;
}

// ============================ SCREENSAVER =====================================
static void run_screensaver(int ffd) {
    pid_t pid = fork();
    if (pid == 0) { execlp(SCREENSAVER, SCREENSAVER, (char *)NULL); _exit(127); }
    if (pid < 0) return;
    // wait for any key on the FIFO, then kill it
    struct pollfd pfd = { .fd = ffd, .events = POLLIN };
    for (;;) {
        if (!running) break;
        if (waitpid(pid, NULL, WNOHANG) == pid) { pid = 0; break; }
        int r = poll(&pfd, 1, 200);
        if (r > 0 && (pfd.revents & POLLIN)) { char b[64]; (void)read(ffd, b, sizeof b); break; }
    }
    if (pid > 0) { kill(pid, SIGTERM); waitpid(pid, NULL, 0); }
}

// ---- command channel (/run/fb-menu.cmd) -------------------------------------
// Newline-terminated commands, e.g. from the raspimanager web UI:
//   play <path>   - play a video over HDMI (stops AirPlay for the duration)
//   stop          - stop playback
//   home          - return to the main menu
typedef enum { CMD_NONE, CMD_PLAY, CMD_STOP, CMD_HOME } CmdAction;
static char cmd_path[PATH_MAX];

static CmdAction read_cmd_fifo(int cfd) {
    static char line[PATH_MAX + 16];
    static int len = 0;
    char buf[256];
    int n = read(cfd, buf, sizeof buf);
    CmdAction act = CMD_NONE;
    for (int i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\n' || len >= (int)sizeof line - 1) {
            line[len] = 0; len = 0;
            if (!strncmp(line, "play ", 5)) {
                strncpy(cmd_path, line + 5, sizeof cmd_path - 1);
                cmd_path[sizeof cmd_path - 1] = 0;
                act = CMD_PLAY;
            } else if (!strcmp(line, "stop")) act = CMD_STOP;
            else if (!strcmp(line, "home")) act = CMD_HOME;
        } else line[len++] = c;
    }
    return act;
}

// =============================== STATUS =======================================
typedef struct { int prog, dl, up, seeds, peers; char state[24], name[160]; } Tor;
static int st_cpu, st_mem_u, st_mem_t, st_temp, st_ndl, st_nup, st_ntor;
static Tor st_tor[8];
static char st_host[64], st_ip[48], st_url[96];
static int st_qrn;                 // QR module count (0 = none)
static char st_qr[80][96];         // QR rows, '1' = dark module

// human-readable bytes (e.g. "1.2MB"); set persec=1 to append "/s"
static void human(char *out, size_t n, double v, int persec) {
    const char *u[] = { "B", "KB", "MB", "GB", "TB" };
    int i = 0;
    while (v >= 1024 && i < 4) { v /= 1024; i++; }
    snprintf(out, n, "%.*f%s%s", (v < 10 && i > 0) ? 1 : 0, v, u[i], persec ? "/s" : "");
}

// shorten qBittorrent state names so they fit the status row
static const char *short_state(const char *s) {
    if (strstr(s, "missingFiles") || strstr(s, "error")) return "error";
    if (strstr(s, "paused") || strstr(s, "stopped"))     return "paused";
    if (strstr(s, "checking"))                            return "checking";
    if (strstr(s, "metaDL"))                              return "metadata";
    if (strstr(s, "queued"))                              return "queued";
    if (strstr(s, "stalledDL"))                           return "stalled";
    if (strstr(s, "forcedDL") || strstr(s, "downloading")) return "downloading";
    if (strstr(s, "UP") || strstr(s, "uploading"))        return "seeding";
    return s;
}

// run the fb-status helper and parse its line-oriented output
static void fetch_status(void) {
    st_cpu = st_mem_u = st_mem_t = st_temp = st_ndl = st_nup = st_ntor = 0;
    st_host[0] = st_ip[0] = st_url[0] = 0; st_qrn = 0;
    int qrrow = 0;
    FILE *p = popen("/usr/local/bin/fb-status 2>/dev/null", "r");
    if (!p) return;
    char line[512];
    while (fgets(line, sizeof line, p)) {
        if (!strncmp(line, "CPU ", 4))       st_cpu = atoi(line + 4);
        else if (!strncmp(line, "MEM ", 4))  sscanf(line + 4, "%d %d", &st_mem_u, &st_mem_t);
        else if (!strncmp(line, "TEMP ", 5)) st_temp = atoi(line + 5);
        else if (!strncmp(line, "HOST ", 5)) sscanf(line + 5, "%63[^\n]", st_host);
        else if (!strncmp(line, "IP ", 3))   sscanf(line + 3, "%47[^\n]", st_ip);
        else if (!strncmp(line, "URL ", 4))  sscanf(line + 4, "%95[^\n]", st_url);
        else if (!strncmp(line, "QR ", 3))   { st_qrn = atoi(line + 3); qrrow = 0; }
        else if (!strncmp(line, "QRROW ", 6) && qrrow < 80) { if (sscanf(line + 6, "%95s", st_qr[qrrow]) == 1) qrrow++; }
        else if (!strncmp(line, "NET ", 4))  sscanf(line + 4, "%d %d", &st_ndl, &st_nup);
        else if (!strncmp(line, "TOR ", 4) && st_ntor < 8) {
            Tor *t = &st_tor[st_ntor]; char nm[160] = "";
            int got = sscanf(line + 4, "%d %d %d %d %d %23s %159[^\n]",
                             &t->prog, &t->dl, &t->up, &t->seeds, &t->peers, t->state, nm);
            if (got >= 6) { strncpy(t->name, nm, sizeof t->name - 1); t->name[sizeof t->name-1]=0; st_ntor++; }
        }
    }
    pclose(p);
}

// one stat card (CPU/MEM/TEMP) with a value and a fill bar
static void stat_card(int x, int y, int w, int h, const char *label, const char *val,
                      double frac, uint16_t accent) {
    fill_round(bb, x, y, w, h, H/40, rgb565(28, 32, 46));
    draw_text(bb, x + 22, y + h*14/100, label, 1, rgb565(150,160,185));
    int vsc = (text_w(val, 2) < w - 44) ? 2 : 1;       // shrink if it would overflow
    draw_text(bb, x + 22, y + h*40/100, val, vsc, rgb565(255,255,255));
    int bx = x + 22, by = y + h*82/100, bw = w - 44, bh = H/72;
    fill_round(bb, bx, by, bw, bh, bh/2, rgb565(44,50,68));
    if (frac < 0) frac = 0; if (frac > 1) frac = 1;
    if (frac > 0) fill_round(bb, bx, by, (int)(bw*frac), bh, bh/2, accent);
}

// draw the parsed QR matrix: white background + black modules, module size `ms`px,
// with a 2-module quiet zone. Returns the drawn square's pixel size.
static int draw_qr(int x, int y, int ms) {
    if (st_qrn <= 0 || ms < 1) return 0;
    int quiet = 2, mods = st_qrn + 2*quiet, qsz = ms*mods;
    fill_round(bb, x, y, qsz, qsz, ms, rgb565(255,255,255));
    for (int r = 0; r < st_qrn; r++) {
        int L = (int)strlen(st_qr[r]);
        for (int c = 0; c < st_qrn && c < L; c++) {
            if (st_qr[r][c] != '1') continue;
            int px = x + (quiet+c)*ms, py = y + (quiet+r)*ms;
            for (int yy = 0; yy < ms; yy++) {
                int Y = py+yy; if (Y < 0 || Y >= H) continue;
                uint16_t *row = bb + (size_t)Y*W;
                for (int xx = 0; xx < ms; xx++) { int X = px+xx; if (X >= 0 && X < W) row[X] = 0; }
            }
        }
    }
    return qsz;
}

static void render_status(void) {
    memcpy(bb, bg, (size_t)W * H * 2);
    draw_header("STATUS");

    int x0 = W*5/100, gap = W/40, cwid = W - 2*x0;
    int cw = (cwid - 2*gap) / 3;
    int top = H*15/100, ch = H*16/100;
    char v[48];
    snprintf(v, sizeof v, "%d%%", st_cpu);
    stat_card(x0, top, cw, ch, "CPU", v, st_cpu/100.0, rgb565(58,208,255));
    snprintf(v, sizeof v, "%.1f/%.1f GB", st_mem_u/1024.0, st_mem_t/1024.0);
    stat_card(x0+cw+gap, top, cw, ch, "MEMORY", v, st_mem_t?(double)st_mem_u/st_mem_t:0, rgb565(53,214,122));
    snprintf(v, sizeof v, "%d C", st_temp);
    uint16_t tc = st_temp<60?rgb565(53,214,122):(st_temp<75?rgb565(255,184,77):rgb565(255,93,93));
    stat_card(x0+2*(cw+gap), top, cw, ch, "TEMPERATURE", v, (st_temp-30)/50.0, tc);

    int y2 = top + ch + H*5/100, bottom = H*90/100;
    int rw = W*25/100, rx = x0 + cwid - rw;        // fixed-width QR panel on the right
    int leftw = cwid - rw - gap;                    // torrents get the rest

    // ---- right: device / Web-UI panel with QR ----
    fill_round(bb, rx, y2, rw, bottom - y2, H/40, rgb565(28,32,46));
    draw_text(bb, rx+26, y2 + H*3/100, "WEB UI", 1, rgb565(150,160,185));
    const char *host = st_host[0] ? st_host : "raspberrypi";
    int hsc = (text_w(host, 2) < rw - 52) ? 2 : 1;
    draw_text_clip(bb, rx+26, y2 + H*8/100, host, hsc, rw-52, rgb565(255,255,255));
    draw_text_clip(bb, rx+26, y2 + H*15/100, st_ip[0]?st_ip:"(no network)", 1, rw-52, rgb565(120,200,255));
    if (st_qrn > 0) {
        int mods = st_qrn + 4;
        int boxmax = rw*84/100, hmax = (bottom - y2)*52/100;
        if (boxmax > hmax) boxmax = hmax;
        int ms = boxmax / mods; if (ms < 1) ms = 1;
        int qsz = ms*mods, qx = rx + (rw - qsz)/2, qy = y2 + H*22/100;
        draw_qr(qx, qy, ms);
        draw_text_center(bb, rx + rw/2, qy + qsz + H*2/100, "Scan for the Web UI", 1, rgb565(170,178,196));
    }

    // ---- left: torrents ----
    char gdl[24], gup[24]; human(gdl, sizeof gdl, st_ndl, 1); human(gup, sizeof gup, st_nup, 1);
    char hdr[96]; snprintf(hdr, sizeof hdr, "TORRENTS (%d)     DN %s     UP %s", st_ntor, gdl, gup);
    draw_text_clip(bb, x0, y2, hdr, 1, leftw, rgb565(150,160,185));
    int ty = y2 + H*5/100, rowh = H*11/100;
    int maxrows = (bottom - ty) / rowh;
    if (st_ntor == 0)
        draw_text(bb, x0, ty + 16, "No torrents.", 1, rgb565(140,140,150));
    int shown = st_ntor < maxrows ? st_ntor : maxrows;
    for (int i = 0; i < shown; i++) {
        Tor *t = &st_tor[i];
        int ry = ty + i*rowh, rh = rowh - H/56;
        fill_round(bb, x0, ry, leftw, rh, H/60, rgb565(26,30,42));
        int ix = x0 + leftw*46/100, iw = leftw*54/100 - 12;
        uint16_t pc = t->prog>=100 ? rgb565(53,214,122) : rgb565(58,208,255);
        // left part: name (with the percent right-aligned beside it) + progress bar
        char pl[12]; snprintf(pl, sizeof pl, "%d%%", t->prog);
        int plw = text_w(pl, 1), plx = ix - plw - 12;
        draw_text(bb, plx, ry + rh*14/100, pl, 1, pc);
        draw_text_clip(bb, x0+18, ry + rh*14/100, t->name, 1, plx - (x0+18) - 8, rgb565(230,234,244));
        int pbx = x0+18, pbw = leftw*40/100, pby = ry + rh*74/100, pbh = H/96;
        fill_round(bb, pbx, pby, pbw, pbh, pbh/2, rgb565(44,50,68));
        if (t->prog>0) fill_round(bb, pbx, pby, pbw*t->prog/100, pbh, pbh/2, pc);
        // right part: speeds, then seeds/peers + (short) state
        char dl[24], up[24], info[140];
        human(dl, sizeof dl, t->dl, 1); human(up, sizeof up, t->up, 1);
        snprintf(info, sizeof info, "DN %s    UP %s", dl, up);
        draw_text_clip(bb, ix, ry + rh*16/100, info, 1, iw, rgb565(220,225,238));
        snprintf(info, sizeof info, "S/P %d/%d    %s", t->seeds, t->peers, short_state(t->state));
        draw_text_clip(bb, ix, ry + rh*56/100, info, 1, iw, rgb565(150,160,185));
    }
    if (st_ntor > shown)
        draw_text(bb, x0, ty + shown*rowh + 6, "...more in the Torrents web page", 1, rgb565(140,150,175));
    draw_footer("BACK: HOME");
    blit();
}

// =============================== MAIN =========================================
enum { MAIN, AIRPLAY, BROWSER, SETTINGS, PLAYING, STATUS, MUSIC, PLAYING_MUSIC };

// =============================== MUSIC =======================================
// Visualization presets — rendered by mpv lavfi-complex audio→video filter chain.
#define N_VIS 6
static int cur_vis      = 0;
static int shuffle_mode = 0;

static const char * const vis_names[N_VIS] = {
    "Waves", "Spectrum", "CQT Transform",
    "Vector Scope", "Frequency Bars", "Pulse Waves"
};
// Each string: split audio to [ao] (playback) and [a] (filter → [vo] display).
static const char * const vis_filters[N_VIS] = {
    "[aid1]asplit=2[ao][a];[a]showwaves=s=1920x1080:mode=cline:rate=60:scale=lin:colors=0x3ad0ff,format=yuv420p[vo]",
    "[aid1]asplit=2[ao][a];[a]showspectrum=s=1920x1080:mode=combined:color=rainbow:scale=cbrt:slide=fullframe,format=yuv420p[vo]",
    "[aid1]asplit=2[ao][a];[a]showcqt=s=1920x1080:fps=60:count=6:gamma=5:bar_v=9,format=yuv420p[vo]",
    "[aid1]asplit=2[ao][a];[a]avectorscope=s=1920x1080:zoom=1.5:draw=dot:scale=lin:rc=0:gc=0:bc=255,format=yuv420p[vo]",
    "[aid1]asplit=2[ao][a];[a]showfreqs=s=1920x1080:mode=bar:ascale=log:fscale=log,format=yuv420p[vo]",
    "[aid1]asplit=2[ao][a];[a]showwaves=s=1920x1080:mode=p2p:rate=60:scale=lin:colors=0xb07aff,format=yuv420p[vo]"
};

#define MAX_PLAYLIST 256
#define MUSIC_HOME   "/home/andrija"
static char  music_cwd[PATH_MAX]      = "";
static char  music_play_dir[PATH_MAX] = "";
static char  music_pl[MAX_PLAYLIST][256];
static int   music_order[MAX_PLAYLIST];
static int   n_playlist = 0;
static int   music_pos  = 0;
static pid_t music_pid  = 0;

static void fisher_yates(int *arr, int n) {
    srand((unsigned int)time(NULL));
    for (int i = n-1; i > 0; i--) {
        int j = rand() % (i+1);
        int tmp = arr[i]; arr[i] = arr[j]; arr[j] = tmp;
    }
}

static void build_playlist(const char *dir) {
    strncpy(music_play_dir, dir, PATH_MAX-1);
    n_playlist = 0;
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && n_playlist < MAX_PLAYLIST) {
        if (de->d_name[0] == '.') continue;
        if (!has_audio_ext(de->d_name)) continue;
        strncpy(music_pl[n_playlist], de->d_name, 255);
        music_pl[n_playlist][255] = 0;
        n_playlist++;
    }
    closedir(d);
    // Insertion sort — stable, in-place
    for (int i = 1; i < n_playlist; i++) {
        char tmp[256]; memcpy(tmp, music_pl[i], 256);
        int j = i;
        while (j > 0 && strcasecmp(music_pl[j-1], tmp) > 0) {
            memcpy(music_pl[j], music_pl[j-1], 256); j--;
        }
        memcpy(music_pl[j], tmp, 256);
    }
    for (int i = 0; i < n_playlist; i++) music_order[i] = i;
}

static void play_music_file(const char *path) {
    sm_open = 0;
    unlink(MPV_SOCK);
    (void)system("systemctl stop airplay.service");
    memset(fb, 0, (size_t)stride * fh);
    char adev[80], vol[24], lavfi[512];
    if (strcmp(cfg.sound,"jack") == 0)
        snprintf(adev, sizeof adev, "--audio-device=alsa/plughw:CARD=Headphones");
    else
        snprintf(adev, sizeof adev, "--audio-device=alsa/plughw:vc4hdmi0");
    snprintf(vol,   sizeof vol,   "--volume=%d", cfg.volume);
    snprintf(lavfi, sizeof lavfi, "--lavfi-complex=%s", vis_filters[cur_vis]);
    music_pid = fork();
    if (music_pid == 0) {
        char *argv[] = {
            "mpv", "--really-quiet", "--fs",
            "--vo=gpu", "--gpu-context=drm", "--hwdec=no",
            "--force-window=yes",
            "--input-ipc-server=" MPV_SOCK,
            lavfi, adev, vol, "--", (char *)path, NULL
        };
        execvp("mpv", argv); _exit(127);
    }
}

static void stop_music_cleanup(void) {
    sm_open = 0;
    if (music_pid > 0) {
        mpv_cmd("{\"command\":[\"quit\"]}");
        for (int i = 0; i < 30 && waitpid(music_pid, NULL, WNOHANG) == 0; i++) {
            struct timespec ts = {0, 100000000}; nanosleep(&ts, NULL);
        }
        kill(music_pid, SIGKILL); waitpid(music_pid, NULL, 0);
        music_pid = 0;
    }
    unlink(MPV_SOCK);
    (void)system("systemctl start airplay.service");
}

static void music_switch_vis(int delta) {
    char cur_path[PATH_MAX] = "";
    mpv_get("path", cur_path, sizeof cur_path);
    cur_vis = (cur_vis + delta + N_VIS) % N_VIS;
    if (!cur_path[0]) return;
    if (music_pid > 0) {
        mpv_cmd("{\"command\":[\"quit\"]}");
        for (int i = 0; i < 20 && waitpid(music_pid, NULL, WNOHANG) == 0; i++) {
            struct timespec ts = {0, 100000000}; nanosleep(&ts, NULL);
        }
        kill(music_pid, SIGKILL); waitpid(music_pid, NULL, 0); music_pid = 0;
    }
    unlink(MPV_SOCK);
    play_music_file(cur_path);
    struct timespec ts = {0, 700000000}; nanosleep(&ts, NULL);
    char msg[200];
    snprintf(msg, sizeof msg,
        "{\"command\":[\"show-text\",\"Visualization: %s\",2000]}", vis_names[cur_vis]);
    mpv_cmd(msg);
}

static void music_play_pos(int pos) {
    if (n_playlist == 0) return;
    music_pos = ((pos % n_playlist) + n_playlist) % n_playlist;
    char full[PATH_MAX];
    snprintf(full, sizeof full, "%s/%s", music_play_dir, music_pl[music_order[music_pos]]);
    if (music_pid > 0) {
        mpv_cmd("{\"command\":[\"quit\"]}");
        for (int i = 0; i < 20 && waitpid(music_pid, NULL, WNOHANG) == 0; i++) {
            struct timespec ts = {0, 100000000}; nanosleep(&ts, NULL);
        }
        kill(music_pid, SIGKILL); waitpid(music_pid, NULL, 0); music_pid = 0;
    }
    unlink(MPV_SOCK);
    play_music_file(full);
    struct timespec ts = {0, 700000000}; nanosleep(&ts, NULL);
    char msg[512];
    snprintf(msg, sizeof msg,
        "{\"command\":[\"show-text\",\"%s  [%d/%d]\\n%s\",3000]}",
        vis_names[cur_vis],
        music_order[music_pos]+1, n_playlist,
        music_pl[music_order[music_pos]]);
    mpv_cmd(msg);
}

static void list_music_dir(const char *path) {
    nent = 0;
    DIR *d = opendir(path); if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && nent < MAXENT) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX]; snprintf(full, sizeof full, "%s/%s", path, de->d_name);
        struct stat st; if (stat(full, &st) != 0) continue;
        int isd = S_ISDIR(st.st_mode);
        if (!isd && !has_audio_ext(de->d_name)) continue;
        strncpy(ents[nent].name, de->d_name, sizeof ents[nent].name-1);
        ents[nent].name[sizeof ents[nent].name-1] = 0;
        ents[nent].is_dir = isd; nent++;
    }
    closedir(d);
    qsort(ents, nent, sizeof(Entry), ent_cmp);
    bsel = btop = 0;
}

static void list_music_places(void) {
    nent = 0; n_fav_roots = 0;
    system("/usr/local/bin/fb-mount-usb >/dev/null 2>&1");
    if (nent < MAXENT) { strcpy(ents[nent].name, "Music"); ents[nent].is_dir = 1; nent++; }
    load_favs(_add_fav);
    FILE *m = fopen("/proc/mounts", "r");
    if (m) {
        char dev[128], mp[256], rest[256];
        while (fscanf(m, "%127s %255s %255[^\n]\n", dev, mp, rest) >= 2) {
            if ((!strncmp(mp,"/media/",7)||!strncmp(mp,"/mnt/",5)||
                 !strncmp(mp,"/run/media/",11)) && nent < MAXENT) {
                int already = 0;
                for (int fi = 0; fi < n_fav_roots; fi++)
                    if (!strcmp(fav_roots[fi], mp)) { already=1; break; }
                if (!already) {
                    strncpy(ents[nent].name, mp, sizeof ents[nent].name-1);
                    ents[nent].is_dir = 1; nent++;
                }
            }
        }
        fclose(m);
    }
    bsel = btop = 0;
}

static void music_place_path(const Entry *e, char *out, size_t n) {
    if (!strcmp(e->name, "Music")) { snprintf(out, n, "%s", MUSIC_HOME); return; }
    place_path(e, out, n);
}

static void render_music_browser(void) {
    memcpy(bb, bg, (size_t)W * H * 2);
    draw_header("MUSIC");
    const char *loc = music_cwd[0] ? music_cwd : "Places";
    draw_text(bb, W*5/100, H*17/100, loc, 1, rgb565(140,150,175));
    int x = W*5/100, top = H*23/100, rowh = H*7/100, vis = (H*66/100)/rowh;
    if (bsel < btop) btop = bsel;
    if (bsel >= btop+vis) btop = bsel-vis+1;
    if (nent == 0)
        draw_text(bb, x, top+rowh, "(no audio files here)", 1, rgb565(150,150,150));
    for (int i = 0; i < vis && btop+i < nent; i++) {
        int idx = btop+i, ry = top+i*rowh;
        Entry *e = &ents[idx];
        if (idx == bsel)
            fill_round(bb, x-10, ry+2, W-2*(x-10), rowh-4, H/50, rgb565(60,40,100));
        uint16_t col = idx==bsel ? rgb565(255,200,255) : rgb565(190,178,214);
        const char *icon = e->is_dir ? "[+] " : (e->name[0]?"\xe2\x99\xab ":"    ");
        char label[300]; snprintf(label, sizeof label, "%s%s", icon, e->name);
        draw_text_clip(bb, x+8, ry+(rowh-FONT_H)/2-2, label, 1, W-2*x-40, col);
    }
    if (nent > vis) {
        int track_h = vis*rowh, th = track_h*vis/nent;
        int ty = top+(track_h-th)*btop/(nent-vis);
        fill_round(bb, W-W*4/100, ty, 8, th, 4, rgb565(150,100,200));
    }
    draw_footer("OK: PLAY    GREEN/YELLOW: VIS    RED: SHUFFLE    BACK: UP");
    blit();
}

int main(void) {
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGCHLD, SIG_DFL);
    settings_load();

    // Virtual canvas is always 1920x1080; the real framebuffer may differ.
    W = 1920; H = 1080;
    const char *dump_path = getenv("FBMENU_DUMP");
    struct fb_fix_screeninfo fi;
    int fbfd = -1;
    if (dump_path) { dump_mode = 1; fw = W; fh = H; stride = W * 2; }
    else {
        fbfd = open("/dev/fb0", O_RDWR);
        if (fbfd < 0) { perror("open fb0"); return 1; }
        struct fb_var_screeninfo vi;
        if (ioctl(fbfd, FBIOGET_VSCREENINFO, &vi) || ioctl(fbfd, FBIOGET_FSCREENINFO, &fi)) {
            perror("ioctl fb"); return 1;
        }
        if (vi.bits_per_pixel != 16) {
            fprintf(stderr, "fb-menu: expected 16bpp RGB565, got %u\n", vi.bits_per_pixel);
            return 1;
        }
        fw = vi.xres; fh = vi.yres; stride = fi.line_length;
        fb = mmap(NULL, fi.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
        if (fb == MAP_FAILED) { perror("mmap"); return 1; }
        if (fw != W || fh != H) {            // precompute x scaling map
            xmap = malloc((size_t)fw * sizeof(int));
            for (int x = 0; x < fw; x++) xmap[x] = (int)((long)x * W / fw);
        }
    }
    bb = malloc((size_t)W * H * 2);
    bg = malloc((size_t)W * H * 2);
    if (!bb || !bg) { perror("malloc"); return 1; }
    build_background();
    detect_modes();

    if (dump_mode) {
        const char *scr = getenv("FBMENU_SCREEN");
        int sel = getenv("FBMENU_SEL") ? atoi(getenv("FBMENU_SEL")) : 0;
        { int x,y,w,h; tile_rect(sel<0||sel>=NAPP?0:sel,&x,&y,&w,&h); hx=x;hy=y;hw=w;hh=h; }
        if (scr && !strcmp(scr,"airplay")) render_airplay();
        else if (scr && !strcmp(scr,"browser")) {
            const char *dir = getenv("FBMENU_DIR");
            if (dir && *dir) { strncpy(cwd, dir, sizeof cwd-1); list_dir(dir); }
            else list_places();
            bsel = sel; render_browser();
        }
        else if (scr && !strcmp(scr,"settings")) { ssel = sel; render_settings(); }
        else if (scr && !strcmp(scr,"status")) { fetch_status(); render_status(); }
        else render_main(sel<0||sel>=NAPP?0:sel);
        dump_ppm(dump_path);
        return 0;
    }

    mkfifo(FIFO_PATH, 0666);
    int ffd = open(FIFO_PATH, O_RDWR | O_NONBLOCK);
    if (ffd < 0) { perror("open fifo"); return 1; }
    mkfifo(CMD_FIFO, 0666);
    int cfd = open(CMD_FIFO, O_RDWR | O_NONBLOCK);   // web command channel

    apply_volume();

    int screen = MAIN, sel = 0;
    { int x,y,w,h; tile_rect(sel,&x,&y,&w,&h); hx=x;hy=y;hw=w;hh=h; }
    int animating = 1, dirty = 1;
    time_t last_input = time(NULL);
    struct pollfd pfd[2] = { { .fd = ffd, .events = POLLIN },
                             { .fd = cfd, .events = POLLIN } };

    while (running) {
        // --- determine wait time --------------------------------------------
        int timeout;
        if (screen == PLAYING || screen == PLAYING_MUSIC) timeout = 200;
        else if (screen == STATUS) timeout = 1500;   // live-refresh stats
        else if (animating) timeout = 16;
        else if (screen == MAIN && cfg.scr_timeout > 0) {
            int rem = cfg.scr_timeout - (int)(time(NULL) - last_input);
            timeout = rem <= 0 ? 0 : rem * 1000;
        } else timeout = -1;

        int pr = poll(pfd, 2, timeout);
        if (pr < 0) { if (errno == EINTR) continue; perror("poll"); break; }

        // --- command channel (web UI): play/stop/home, works in any screen --
        if (cfd >= 0 && (pfd[1].revents & POLLIN)) {
            CmdAction ca = read_cmd_fifo(cfd);
            if (ca == CMD_PLAY) {
                if (screen == PLAYING) stop_playback_cleanup();
                play_file(cmd_path); screen = PLAYING;
            } else if (ca == CMD_STOP) {
                if (screen == PLAYING) stop_playback_cleanup();
                screen = MAIN; dirty = 1;
            } else if (ca == CMD_HOME) {
                if (screen == PLAYING) stop_playback_cleanup();
                screen = MAIN; sel = 0; dirty = 1;
            }
            last_input = time(NULL);
        }

        // --- playback: relay keys, watch for mpv exit -----------------------
        if (screen == PLAYING) {
            if (pr > 0 && (pfd[0].revents & POLLIN)) {
                char buf[64]; int n = read(ffd, buf, sizeof buf);
                for (int i = 0; i < n; i++) if (mpv_key(buf[i])) { stop_playback_cleanup(); screen = BROWSER; dirty = 1; break; }
            }
            if (screen == PLAYING && waitpid(mpv_pid, NULL, WNOHANG) == mpv_pid) {
                mpv_pid = 0; unlink(MPV_SOCK);
                (void)system("systemctl start airplay.service");
                screen = BROWSER; dirty = 1;
            }
            continue;
        }

        // --- music playback: key relay + auto-advance on track end ----------
        if (screen == PLAYING_MUSIC) {
            if (pr > 0 && (pfd[0].revents & POLLIN)) {
                char buf[64]; int n = read(ffd, buf, sizeof buf);
                for (int i = 0; i < n; i++) {
                    // key handling done in PLAYING_MUSIC branch of input section below
                    (void)buf[i];
                }
            }
            if (music_pid > 0 && waitpid(music_pid, NULL, WNOHANG) == music_pid) {
                music_pid = 0; unlink(MPV_SOCK);
                int next = (music_pos+1) % n_playlist;
                if (next == 0 && !shuffle_mode && n_playlist > 1) {
                    // end of playlist
                    (void)system("systemctl start airplay.service");
                    screen = MUSIC; dirty = 1;
                    if (music_play_dir[0]) {
                        strncpy(music_cwd, music_play_dir, sizeof music_cwd-1);
                        list_music_dir(music_play_dir);
                    } else { strcpy(music_cwd,""); list_music_places(); }
                } else {
                    music_play_pos(next);
                }
            }
            /* fall through — don't continue, so key input is processed below */
        }

        // --- live-refresh the STATUS screen --------------------------------
        if (pr == 0 && screen == STATUS) { fetch_status(); dirty = 1; }

        // --- screensaver timeout on MAIN ------------------------------------
        if (pr == 0 && screen == MAIN && cfg.scr_timeout > 0 &&
            (int)(time(NULL) - last_input) >= cfg.scr_timeout) {
            run_screensaver(ffd);
            last_input = time(NULL); dirty = 1;
            continue;
        }

        // --- input ----------------------------------------------------------
        if (pr > 0 && (pfd[0].revents & POLLIN)) {
            char buf[64]; int n = read(ffd, buf, sizeof buf);
            for (int i = 0; i < n; i++) {
                char c = buf[i];
                last_input = time(NULL);
                if (screen == MAIN) {
                    int col = sel % COLS, row = sel / COLS, ns = sel;
                    if ((c=='U'||c=='u') && row>0) ns = sel-COLS;
                    else if ((c=='D'||c=='d') && sel+COLS<NAPP) ns = sel+COLS;
                    else if ((c=='L'||c=='l') && col>0) ns = sel-1;
                    else if ((c=='R'||c=='r') && col<COLS-1 && sel+1<NAPP) ns = sel+1;
                    else if (c >= '1' && c <= '0'+NAPP) {
                        // number key: jump straight to tile and open it
                        ns = c - '1';
                        sel = ns;
                        { int x,y,w,h; tile_rect(sel,&x,&y,&w,&h); hx=x;hy=y;hw=w;hh=h; }
                        c = 'E';   // fall through to open
                    }
                    if (c=='E'||c=='e') {
                        if (sel==0) { screen=AIRPLAY; dirty=1; }
                        else if (sel==1) { strcpy(cwd,""); list_places(); screen=BROWSER; dirty=1; }
                        else if (sel==2) { run_screensaver(ffd); last_input=time(NULL); dirty=1; }
                        else if (sel==3) { ssel=0; screen=SETTINGS; dirty=1; }
                        else if (sel==4) { fetch_status(); screen=STATUS; dirty=1; }
                        else if (sel==5) { strcpy(music_cwd,""); list_music_places(); screen=MUSIC; dirty=1; }
                    }
                    if (ns != sel) { sel = ns; animating = 1; }
                }
                else if (screen == STATUS) {
                    if (c=='B'||c=='b'||c=='L'||c=='l') { screen=MAIN; dirty=1; }
                }
                else if (screen == AIRPLAY) {
                    if (c=='B'||c=='b'||c=='L'||c=='l') { screen=MAIN; dirty=1; }
                }
                else if (screen == BROWSER) {
                    if (c=='U'||c=='u') { if (bsel>0) bsel--; dirty=1; }
                    else if (c=='D'||c=='d') { if (bsel<nent-1) bsel++; dirty=1; }
                    else if (c=='E'||c=='e'||c=='R'||c=='r'||c=='P'||c=='p') {
                        if (nent>0) {
                            Entry *e = &ents[bsel];
                            char full[PATH_MAX];
                            if (!cwd[0]) place_path(e, full, sizeof full);
                            else snprintf(full, sizeof full, "%s/%s", cwd, e->name);
                            if (e->is_dir) { strncpy(cwd, full, sizeof cwd-1); cwd[sizeof cwd-1]=0; list_dir(cwd); }
                            else { play_file(full); screen=PLAYING; }
                            dirty=1;
                        }
                    }
                    else if (c=='B'||c=='b'||c=='L'||c=='l') {
                        if (!cwd[0]) { screen=MAIN; dirty=1; }     // at Places root -> Home
                        else {
                            // go to parent; if we leave a place root, return to Places
                            char *slash = strrchr(cwd, '/');
                            int isvid = !strcmp(cwd, VIDEOS_DIR);
                            int ismed = !strncmp(cwd,"/media/",7) && !strchr(cwd+7,'/');
                            int ismnt = !strncmp(cwd,"/mnt/",5)  && !strchr(cwd+5,'/');
                            // Also go back to Places if we're at the root of a starred favourite.
                            int isfav = 0;
                            for (int _fi=0; _fi<n_fav_roots; _fi++)
                                if (!strcmp(cwd, fav_roots[_fi])) { isfav=1; break; }
                            if (isvid || ismed || ismnt || isfav || !slash || slash==cwd) { strcpy(cwd,""); list_places(); }
                            else { *slash = 0; list_dir(cwd); }
                            dirty=1;
                        }
                    }
                }
                else if (screen == SETTINGS) {
                    if (c=='U'||c=='u') { if (ssel>0) ssel--; dirty=1; }
                    else if (c=='D'||c=='d') { if (ssel<S_NSET-1) ssel++; dirty=1; }
                    else if (c=='B'||c=='b') { screen=MAIN; dirty=1; }
                    else if (c=='L'||c=='l'||c=='R'||c=='r') {
                        int d = (c=='R'||c=='r') ? 1 : -1;
                        if (ssel==S_RES && nmodes>0) { cur_mode=(cur_mode+d+nmodes)%nmodes; }
                        else if (ssel==S_SCR) {
                            int presets[] = {0,30,60,120,300,600}; int np=6, idx=0;
                            for (int k=0;k<np;k++) if (presets[k]==cfg.scr_timeout) idx=k;
                            idx=(idx+d+np)%np; cfg.scr_timeout=presets[idx]; settings_save();
                        }
                        else if (ssel==S_SND) {
                            strcpy(cfg.sound, strcmp(cfg.sound,"jack")==0?"hdmi":"jack");
                            settings_save(); apply_volume();
                        }
                        else if (ssel==S_VOL) {
                            cfg.volume += d*5; if (cfg.volume<0) cfg.volume=0; if (cfg.volume>100) cfg.volume=100;
                            settings_save(); apply_volume();
                        }
                        dirty=1;
                    }
                    else if (c=='E'||c=='e') {
                        if (ssel==S_RES && nmodes>0) {
                            // "Auto" (index 0) clears the forced mode -> native EDID.
                            const char *m = (cur_mode==0) ? "auto" : modes[cur_mode];
                            char cmd[160];
                            snprintf(cmd,sizeof cmd,"/usr/local/bin/fb-set-resolution %s %s >/dev/null 2>&1",
                                     conn_name, m);
                            (void)system(cmd); need_reboot=1; dirty=1;
                        } else if (ssel==S_REBOOT) {
                            (void)system("systemctl reboot");
                        }
                    }
                }
                else if (screen == MUSIC) {
                    if (c=='U'||c=='u') { if (bsel>0) bsel--; dirty=1; }
                    else if (c=='D'||c=='d') { if (bsel<nent-1) bsel++; dirty=1; }
                    else if (c=='E'||c=='e'||c=='R'||c=='r'||c=='P'||c=='p') {
                        if (nent>0) {
                            Entry *e = &ents[bsel];
                            char full[PATH_MAX];
                            if (!music_cwd[0]) music_place_path(e, full, sizeof full);
                            else snprintf(full, sizeof full, "%s/%s", music_cwd, e->name);
                            if (e->is_dir) {
                                strncpy(music_cwd, full, sizeof music_cwd-1);
                                list_music_dir(music_cwd);
                            } else {
                                build_playlist(music_cwd[0] ? music_cwd : full);
                                music_pos = 0;
                                for (int i=0; i<n_playlist; i++) {
                                    if (!strcasecmp(music_pl[i], e->name)) { music_pos=i; break; }
                                }
                                char fpath[PATH_MAX];
                                snprintf(fpath, sizeof fpath, "%s/%s",
                                    music_play_dir, music_pl[music_order[music_pos]]);
                                play_music_file(fpath);
                                screen = PLAYING_MUSIC;
                            }
                            dirty=1;
                        }
                    }
                    else if (c=='B'||c=='b'||c=='L'||c=='l') {
                        if (!music_cwd[0]) { screen=MAIN; dirty=1; }
                        else {
                            char *slash = strrchr(music_cwd,'/');
                            int ismus = !strcmp(music_cwd, MUSIC_HOME);
                            int ismed = !strncmp(music_cwd,"/media/",7)&&!strchr(music_cwd+7,'/');
                            int ismnt = !strncmp(music_cwd,"/mnt/",5)&&!strchr(music_cwd+5,'/');
                            int isfav = 0;
                            for (int fi=0; fi<n_fav_roots; fi++)
                                if (!strcmp(music_cwd, fav_roots[fi])) { isfav=1; break; }
                            if (ismus||ismed||ismnt||isfav||!slash||slash==music_cwd) {
                                strcpy(music_cwd,""); list_music_places();
                            } else { *slash=0; list_music_dir(music_cwd); }
                            dirty=1;
                        }
                    }
                }
                else if (screen == PLAYING_MUSIC) {
                    switch (c) {
                        case 'S': case 's': case 'B': case 'b':
                            stop_music_cleanup(); screen=MUSIC; dirty=1;
                            if (music_play_dir[0]) {
                                strncpy(music_cwd, music_play_dir, sizeof music_cwd-1);
                                list_music_dir(music_play_dir);
                            } else { strcpy(music_cwd,""); list_music_places(); }
                            break;
                        case 'E': case 'e':
                            mpv_cmd("{\"command\":[\"cycle\",\"pause\"]}"); break;
                        case 'G': case 'g':   // Green: next visualization
                            music_switch_vis(1); break;
                        case 'Y': case 'y':   // Yellow: prev visualization
                            music_switch_vis(-1); break;
                        case 'Z': case 'z':   // Blue: pause / resume
                            mpv_cmd("{\"command\":[\"cycle\",\"pause\"]}"); break;
                        case 'X': case 'x':   // Red: toggle shuffle
                            shuffle_mode = !shuffle_mode;
                            if (shuffle_mode) fisher_yates(music_order, n_playlist);
                            else for (int i=0; i<n_playlist; i++) music_order[i]=i;
                            { char msg[80];
                              snprintf(msg, sizeof msg,
                                  "{\"command\":[\"show-text\",\"Shuffle: %s\",1500]}",
                                  shuffle_mode ? "ON" : "OFF");
                              mpv_cmd(msg); }
                            break;
                        case 'R': case 'r':   // Right: next track
                            music_play_pos(music_pos+1); break;
                        case 'L': case 'l':   // Left: prev track (or restart if >3s)
                            { char ps[32]; mpv_get("time-pos",ps,sizeof ps);
                              float p = ps[0] ? atof(ps) : 0;
                              if (p > 3.0f)
                                  mpv_cmd("{\"command\":[\"seek\",0,\"absolute\"]}");
                              else
                                  music_play_pos(music_pos==0 ? n_playlist-1 : music_pos-1); }
                            break;
                        case 'F': case 'f': mpv_seek("{\"command\":[\"seek\",30]}");  break;
                        case 'W': case 'w': mpv_seek("{\"command\":[\"seek\",-30]}"); break;
                        case 'U': case 'u':
                            mpv_cmd("{\"command\":[\"add\",\"volume\",5]}");
                            mpv_osd_prop("Volume","volume","%"); break;
                        case 'D': case 'd':
                            mpv_cmd("{\"command\":[\"add\",\"volume\",-5]}");
                            mpv_osd_prop("Volume","volume","%"); break;
                        default: break;
                    }
                }
            }
        }

        // --- animation (MAIN highlight) -------------------------------------
        if (screen == MAIN) {
            int tx,ty,tw,th; tile_rect(sel,&tx,&ty,&tw,&th);
            double k=0.28;
            hx+=(tx-hx)*k; hy+=(ty-hy)*k; hw+=(tw-hw)*k; hh+=(th-hh)*k;
            int settled = fabs(tx-hx)<0.6 && fabs(ty-hy)<0.6 && fabs(tw-hw)<0.6 && fabs(th-hh)<0.6;
            if (settled) { hx=tx;hy=ty;hw=tw;hh=th; animating=0; } else animating=1;
        } else animating=0;

        // --- render ---------------------------------------------------------
        if (animating || dirty) {
            switch (screen) {
                case MAIN:     render_main(sel); break;
                case AIRPLAY:       render_airplay(); break;
                case BROWSER:       render_browser(); break;
                case SETTINGS:      render_settings(); break;
                case STATUS:        render_status(); break;
                case MUSIC:         render_music_browser(); break;
                case PLAYING_MUSIC: break;  // mpv renders to DRM directly
            }
            dirty = 0;
        }
    }

    if (mpv_pid   > 0) stop_playback_cleanup();
    if (music_pid > 0) stop_music_cleanup();
    memset(fb, 0, (size_t)stride * fh);
    munmap(fb, fi.smem_len);
    free(bb); free(bg);
    close(ffd); close(fbfd);
    return 0;
}
