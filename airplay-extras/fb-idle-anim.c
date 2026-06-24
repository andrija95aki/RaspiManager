// fb-idle-anim: idle screensaver for the AirPlay appliance.
// Six bouncing, hue-cycling objects that morph between shapes (circle,
// polygons, stars, flowers) via the Gielis superformula. Each object holds a
// shape steady for a few seconds, then morphs into a new random one. They
// collide elastically with each other and the screen edges, and leave fading
// color trails (motion blur). Drawn straight into the Linux framebuffer.
//
// Motion blur: a persistent backbuffer is faded toward black every frame (via a
// 64K-entry RGB565 lookup table, so it stays cheap), the shapes are drawn on
// top, then blitted to /dev/fb0. To stay light on CPU the canvas is rendered at
// half resolution and nearest-neighbour 2x upscaled on blit, which quarters the
// expensive per-pixel fade. Shapes are scanline-filled from a sampled outline,
// so there are no per-pixel transcendental calls.
//
// Runs only while no AirPlay video session is active (the supervisor stops it
// the moment UxPlay takes the display).
//
// Build: cc -O2 -Wall -o fb-idle-anim fb-idle-anim.c -lm
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>

#define NOBJ  6
#define NVERT 140
#define TWO_PI 6.283185307179586
#define FADE  0.55              // per-frame trail decay (higher = longer trails)

// Shape change pacing (at ~40 fps): hold a shape steady, then briefly morph to
// the next one. SHAPE_HOLD is the 3s "pause between changing shapes".
#define SHAPE_HOLD  120         // frames a shape is held steady (~3s)
#define SHAPE_MORPH  24         // frames to morph into the next shape (~0.6s)
#define SHAPE_CYCLE (SHAPE_HOLD + SHAPE_MORPH)

static volatile sig_atomic_t running = 1;
static void on_term(int s) { (void)s; running = 0; }

// cx,cy,vx,vy: position/velocity. Rbase/R: size. phase/hue0: per-object offsets.
// ms/n1s/n23s -> mt/n1t/n23t: superformula shape morph (start -> target).
// sp: frame counter within the current hold+morph cycle.
typedef struct {
    double cx, cy, vx, vy, Rbase, phase, hue0, R;
    double ms, n1s, n23s, mt, n1t, n23t;
    int sp;
} Obj;

static inline unsigned short rgb565(int r, int g, int b) {
    return (unsigned short)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static double frand(double lo, double hi) {
    return lo + (hi - lo) * (rand() / (double)RAND_MAX);
}

static unsigned short hsv565(double h, double s, double v) {
    double c = v * s, x = c * (1 - fabs(fmod(h / 60.0, 2) - 1)), m = v - c;
    double r = 0, g = 0, b = 0;
    if (h < 60)      { r = c; g = x; }
    else if (h <120) { r = x; g = c; }
    else if (h <180) { g = c; b = x; }
    else if (h <240) { g = x; b = c; }
    else if (h <300) { r = x; b = c; }
    else             { r = c; b = x; }
    return rgb565((int)((r + m) * 255), (int)((g + m) * 255), (int)((b + m) * 255));
}

static double superformula(double phi, double m, double n1, double n2, double n3) {
    double t = m * phi / 4.0;
    double a = pow(fabs(cos(t)), n2);
    double b = pow(fabs(sin(t)), n3);
    return pow(a + b, -1.0 / n1);
}

// scanline-fill one superformula shape into the backbuffer
static void draw_shape(unsigned short *bb, int W, int H, double cx, double cy,
                       double R, double theta, double m, double n1, double n23,
                       unsigned short col) {
    double vxp[NVERT], vyp[NVERT], rr[NVERT], xs[NVERT], rmax = 1e-9;
    for (int k = 0; k < NVERT; k++) {
        double r = superformula(TWO_PI * k / NVERT, m, n1, n23, n23);
        if (!isfinite(r)) r = 0;
        rr[k] = r;
        if (r > rmax) rmax = r;
    }
    double scale = R / rmax, ct = cos(theta), st = sin(theta);
    for (int k = 0; k < NVERT; k++) {
        double phi = TWO_PI * k / NVERT, r = rr[k] * scale;
        double px = r * cos(phi), py = r * sin(phi);
        vxp[k] = cx + px * ct - py * st;
        vyp[k] = cy + px * st + py * ct;
    }
    int y0 = (int)(cy - R - 2), y1 = (int)(cy + R + 2);
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;
    for (int y = y0; y <= y1; y++) {
        double fy = y + 0.5;
        int n = 0;
        for (int k = 0; k < NVERT; k++) {
            int j = (k + 1) % NVERT;
            double a = vyp[k], b = vyp[j];
            if ((a <= fy && b > fy) || (b <= fy && a > fy))
                xs[n++] = vxp[k] + (fy - a) / (b - a) * (vxp[j] - vxp[k]);
        }
        for (int a = 1; a < n; a++) {
            double key = xs[a]; int b = a - 1;
            while (b >= 0 && xs[b] > key) { xs[b + 1] = xs[b]; b--; }
            xs[b + 1] = key;
        }
        unsigned short *row = bb + (size_t)y * W;
        for (int a = 0; a + 1 < n; a += 2) {
            int xa = (int)ceil(xs[a] - 0.5), xb = (int)floor(xs[a + 1] - 0.5);
            if (xa < 0) xa = 0;
            if (xb >= W) xb = W - 1;
            for (int x = xa; x <= xb; x++) row[x] = col;
        }
    }
}

int main(void) {
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);

    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) { perror("open fb0"); return 1; }
    struct fb_var_screeninfo vi;
    struct fb_fix_screeninfo fi;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vi) || ioctl(fd, FBIOGET_FSCREENINFO, &fi)) {
        perror("ioctl fb"); return 1;
    }
    if (vi.bits_per_pixel != 16) {
        fprintf(stderr, "fb-idle-anim: expected 16bpp RGB565, got %u\n", vi.bits_per_pixel);
        return 1;
    }
    const int W = vi.xres, H = vi.yres, stride = fi.line_length;
    unsigned char *fb = mmap(NULL, fi.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fb == MAP_FAILED) { perror("mmap"); return 1; }

    // Render at half resolution and 2x upscale on blit: this quarters the
    // per-frame fade work (the dominant cost) for a big CPU saving.
    const int RW = W / 2, RH = H / 2;
    unsigned short *bb = calloc((size_t)RW * RH, sizeof(unsigned short));
    if (!bb) { perror("calloc"); return 1; }
    memset(fb, 0, (size_t)stride * H);

    // fade lookup table: pixel -> pixel*FADE (per channel), for the trail decay
    static unsigned short fade_lut[65536];
    for (int p = 0; p < 65536; p++) {
        int r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
        fade_lut[p] = (unsigned short)(((int)(r * FADE) << 11) |
                                       ((int)(g * FADE) << 5) | (int)(b * FADE));
    }

    double S = (RH < RW ? RH : RW);   // shape sizing in half-res space
    // Heavier, weightier feel: slower velocities (~0.5x the old fast ones).
    Obj o[NOBJ] = {
        { RW * 0.20, RH * 0.25,  5.25, 4.30, S * 0.12, 0.0,   0, 0 },
        { RW * 0.72, RH * 0.30, -4.65, 5.05, S * 0.10, 1.1,  60, 0 },
        { RW * 0.40, RH * 0.72,  4.15,-4.80, S * 0.13, 2.2, 120, 0 },
        { RW * 0.80, RH * 0.66, -5.10,-4.10, S * 0.11, 3.3, 180, 0 },
        { RW * 0.55, RH * 0.45,  4.70, 4.50, S * 0.09, 4.4, 240, 0 },
        { RW * 0.30, RH * 0.55, -4.40, 4.80, S * 0.115,5.5, 300, 0 },
    };
    // Give each object an initial shape and a staggered cycle phase so they
    // don't all change shape on the same frame.
    srand((unsigned)time(NULL));
    for (int k = 0; k < NOBJ; k++) {
        o[k].ms = o[k].mt   = frand(2.0, 7.0);
        o[k].n1s = o[k].n1t = frand(0.30, 2.00);
        o[k].n23s = o[k].n23t = frand(0.60, 5.60);
        o[k].sp = (k * SHAPE_CYCLE) / NOBJ;
    }

    long t = 0;
    struct timespec frame = { .tv_sec = 0, .tv_nsec = 40000000 }; // ~25 fps (lighter idle CPU)

    while (running) {
        // fade the whole (half-res) canvas toward black -> motion-blur trails
        size_t npx = (size_t)RW * RH;
        for (size_t i = 0; i < npx; i++) bb[i] = fade_lut[bb[i]];

        // draw each object on top. The shape is held steady, then smoothly
        // morphed to a fresh random target once per SHAPE_CYCLE; size pulse and
        // rotation stay continuous so the held shape still has life.
        for (int k = 0; k < NOBJ; k++) {
            double ph = o[k].phase;
            o[k].R    = o[k].Rbase * (1.0 + 0.20 * sin(t * 0.012 + ph));
            double th = t * 0.018 + ph;

            // morph fraction: smoothstep over SHAPE_MORPH frames, then hold at 1
            double u = 1.0;
            if (o[k].sp < SHAPE_MORPH) {
                double f = (double)o[k].sp / SHAPE_MORPH;
                u = f * f * (3.0 - 2.0 * f);
            }
            double m   = o[k].ms   + (o[k].mt   - o[k].ms)   * u;
            double n1  = o[k].n1s  + (o[k].n1t  - o[k].n1s)  * u;
            double n23 = o[k].n23s + (o[k].n23t - o[k].n23s) * u;

            unsigned short col = hsv565(fmod(o[k].hue0 + t * 0.8, 360.0), 1.0, 1.0);
            draw_shape(bb, RW, RH, o[k].cx, o[k].cy, o[k].R, th, m, n1, n23, col);

            // advance shape cycle; at the end, lock in the target and pick a new one
            if (++o[k].sp >= SHAPE_CYCLE) {
                o[k].ms = o[k].mt; o[k].n1s = o[k].n1t; o[k].n23s = o[k].n23t;
                o[k].mt   = frand(2.0, 7.0);
                o[k].n1t  = frand(0.30, 2.00);
                o[k].n23t = frand(0.60, 5.60);
                o[k].sp = 0;
            }
        }

        // blit canvas to framebuffer with nearest-neighbour 2x upscale:
        // expand each row writing two identical pixels per 32-bit store, then
        // duplicate the row with a single memcpy.
        for (int y = 0; y < RH; y++) {
            unsigned short *src = bb + (size_t)y * RW;
            unsigned char *r0 = fb + (size_t)(2 * y) * stride;
            uint32_t *d0 = (uint32_t *)r0;
            for (int x = 0; x < RW; x++)
                d0[x] = (uint32_t)src[x] | ((uint32_t)src[x] << 16);
            memcpy(fb + (size_t)(2 * y + 1) * stride, r0, (size_t)RW * 4);
        }

        // integrate motion + bounce off the screen edges
        for (int k = 0; k < NOBJ; k++) {
            double R = o[k].R;
            o[k].cx += o[k].vx; o[k].cy += o[k].vy;
            if (o[k].cx < R)      { o[k].cx = R;      o[k].vx = -o[k].vx; }
            if (o[k].cx > RW - R) { o[k].cx = RW - R; o[k].vx = -o[k].vx; }
            if (o[k].cy < R)      { o[k].cy = R;      o[k].vy = -o[k].vy; }
            if (o[k].cy > RH - R) { o[k].cy = RH - R; o[k].vy = -o[k].vy; }
        }

        // pairwise elastic collisions (equal mass: swap velocity along normal)
        for (int i = 0; i < NOBJ; i++)
            for (int j = i + 1; j < NOBJ; j++) {
                double dx = o[j].cx - o[i].cx, dy = o[j].cy - o[i].cy;
                double dist = sqrt(dx * dx + dy * dy);
                double mind = o[i].R + o[j].R;
                if (dist > 0 && dist < mind) {
                    double nx = dx / dist, ny = dy / dist;
                    double rel = (o[j].vx - o[i].vx) * nx + (o[j].vy - o[i].vy) * ny;
                    if (rel < 0) {
                        o[i].vx += rel * nx; o[i].vy += rel * ny;
                        o[j].vx -= rel * nx; o[j].vy -= rel * ny;
                    }
                    double push = (mind - dist) * 0.5;
                    o[i].cx -= nx * push; o[i].cy -= ny * push;
                    o[j].cx += nx * push; o[j].cy += ny * push;
                }
            }

        t++;
        nanosleep(&frame, NULL);
    }

    memset(fb, 0, (size_t)stride * H);
    munmap(fb, fi.smem_len);
    free(bb);
    close(fd);
    return 0;
}
