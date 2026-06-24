// cec-volume: HDMI-CEC helper for the AirPlay appliance.
//
//   1. Registers this Pi on /dev/cec0 as a CEC "Playback" device.
//   2. Receives the TV remote's forwarded key presses (User Control Pressed):
//      - Volume Up / Volume Down -> /usr/local/bin/airplay-volume up|down
//        (airplay-volume decides whether that does anything: only the 3.5mm
//         audio-only path is adjusted Pi-side; HDMI volume is left to the TV.)
//      - Navigation (Up/Down/Left/Right/Select/Back) -> forwarded as single
//        chars (U/D/L/R/E/B) to the fb-menu FIFO, but only while no AirPlay
//        video session is active (i.e. while the idle menu owns the screen).
//   3. One Touch Play: when an AirPlay video session starts, sends
//      <Image View On> + <Active Source> so the TV powers on and switches
//      its input to the Pi.
//
// Build: cc -O2 -Wall -o cec-volume cec-volume.c
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <linux/cec.h>
#include <linux/cec-funcs.h>

static const char *CEC_DEV = "/dev/cec0";
#define VOL_CMD "/usr/local/bin/airplay-volume"
#define MENU_FIFO "/run/fb-menu.in"

// Forward one navigation char to the fb-menu FIFO. Non-blocking open so that if
// the menu isn't running (no reader) we just drop the key instead of hanging.
static void menu_send(char c) {
    int fd = open(MENU_FIFO, O_WRONLY | O_NONBLOCK);
    if (fd < 0) return;                  // menu not up; nothing to steer
    if (write(fd, &c, 1) < 0) { /* ENXIO/EPIPE: ignore */ }
    close(fd);
}

// Active AirPlay video session? Delegate to the shared video-active(1) helper
// (an established TCP connection to uxplay) so detection lives in one place.
static int video_active(void) {
    int rc = system("/usr/local/bin/video-active");
    return (rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 0);
}

// ---- CEC setup ---------------------------------------------------------------
static int configure_cec(int fd, __u8 *my_la) {
    struct cec_log_addrs la;

    // If a previous run already claimed a logical address, reuse it: the
    // kernel keeps the configuration and S_LOG_ADDRS would return EBUSY.
    memset(&la, 0, sizeof la);
    if (ioctl(fd, CEC_ADAP_G_LOG_ADDRS, &la) == 0 && la.num_log_addrs > 0) {
        *my_la = la.log_addr[0];
        fprintf(stderr, "cec-volume: reusing existing logical addr %u\n", *my_la);
    } else {
        memset(&la, 0, sizeof la);
        la.cec_version = CEC_OP_CEC_VERSION_1_4;
        la.num_log_addrs = 1;
        la.vendor_id = CEC_VENDOR_ID_NONE;
        strncpy(la.osd_name, "AirPlay", sizeof la.osd_name - 1);
        la.primary_device_type[0] = CEC_OP_PRIM_DEVTYPE_PLAYBACK;
        la.log_addr_type[0] = CEC_LOG_ADDR_TYPE_PLAYBACK;
        la.all_device_types[0] = CEC_OP_ALL_DEVTYPE_PLAYBACK;
        if (ioctl(fd, CEC_ADAP_S_LOG_ADDRS, &la)) {
            perror("CEC_ADAP_S_LOG_ADDRS");
            return -1;
        }
        if (ioctl(fd, CEC_ADAP_G_LOG_ADDRS, &la) == 0 && la.num_log_addrs > 0)
            *my_la = la.log_addr[0];
        else
            *my_la = CEC_LOG_ADDR_UNREGISTERED;
    }

    // Follower mode so the kernel delivers unsolicited messages (remote keys).
    __u32 mode = CEC_MODE_INITIATOR | CEC_MODE_FOLLOWER;
    if (ioctl(fd, CEC_S_MODE, &mode))
        perror("CEC_S_MODE");
    return 0;
}

static void one_touch_play(int fd, __u8 my_la) {
    __u16 pa = CEC_PHYS_ADDR_INVALID;
    if (ioctl(fd, CEC_ADAP_G_PHYS_ADDR, &pa) || pa == CEC_PHYS_ADDR_INVALID)
        return;
    struct cec_msg msg;

    cec_msg_init(&msg, my_la, CEC_LOG_ADDR_TV);
    cec_msg_image_view_on(&msg);
    if (ioctl(fd, CEC_TRANSMIT, &msg)) perror("CEC_TRANSMIT image_view_on");

    cec_msg_init(&msg, my_la, CEC_LOG_ADDR_BROADCAST);
    cec_msg_active_source(&msg, pa);
    if (ioctl(fd, CEC_TRANSMIT, &msg)) perror("CEC_TRANSMIT active_source");

    fprintf(stderr, "cec-volume: One Touch Play sent (phys 0x%04x)\n", pa);
}

// Tell the TV the menu's local menu is active, so it forwards remote keys to us.
static void send_menu_status(int fd, __u8 my_la, __u8 to, __u8 state) {
    struct cec_msg msg;
    cec_msg_init(&msg, my_la, to);
    cec_msg_menu_status(&msg, state);
    if (ioctl(fd, CEC_TRANSMIT, &msg)) perror("CEC_TRANSMIT menu_status");
}

int main(void) {
    setvbuf(stderr, NULL, _IOLBF, 0);
    int fd = open(CEC_DEV, O_RDWR);
    if (fd < 0) { perror("open cec"); return 1; }

    __u8 my_la = CEC_LOG_ADDR_UNREGISTERED;
    if (configure_cec(fd, &my_la)) return 1;
    fprintf(stderr, "cec-volume: registered as Playback, logical addr %u\n", my_la);

    int prev_video = video_active();
    // At idle the menu owns the screen: claim Active Source so the TV gives us
    // remote focus and starts forwarding navigation keys (most TVs only forward
    // User Control Pressed to the active source).
    if (!prev_video) one_touch_play(fd, my_la);

    int tick = 0;
    struct pollfd pfd = { .fd = fd, .events = POLLIN };

    for (;;) {
        int r = poll(&pfd, 1, 300);
        if (r < 0) { if (errno == EINTR) continue; perror("poll"); break; }

        if (r > 0 && (pfd.revents & POLLIN)) {
            struct cec_msg msg;
            memset(&msg, 0, sizeof msg);
            if (ioctl(fd, CEC_RECEIVE, &msg) != 0 || msg.len < 2) continue;
            __u8 from = msg.msg[0] >> 4, op = msg.msg[1];

            if (op == CEC_MSG_USER_CONTROL_PRESSED && msg.len >= 3) {
                __u8 ui = msg.msg[2];
                fprintf(stderr, "cec-volume: key 0x%02x from 0x%x\n", ui, from);
                // Volume rocker -> Pi-side volume (3.5mm only; HDMI left to TV).
                if (ui == CEC_OP_UI_CMD_VOLUME_UP)
                    (void)system(VOL_CMD " up");
                else if (ui == CEC_OP_UI_CMD_VOLUME_DOWN)
                    (void)system(VOL_CMD " down");
                // Everything else -> forwarded to fb-menu as a single char, but
                // only while no AirPlay video session owns the screen. fb-menu
                // decides what each key does per screen (and relays media keys to
                // mpv during local playback). Numbers 0..9 pass through as-is.
                else if (!video_active()) {
                    char c = 0;
                    if (ui >= CEC_OP_UI_CMD_NUMBER_0_OR_NUMBER_10 && ui <= CEC_OP_UI_CMD_NUMBER_9)
                        c = '0' + (ui - CEC_OP_UI_CMD_NUMBER_0_OR_NUMBER_10);
                    else switch (ui) {
                        case CEC_OP_UI_CMD_UP:            c = 'U'; break;
                        case CEC_OP_UI_CMD_DOWN:          c = 'D'; break;
                        case CEC_OP_UI_CMD_LEFT:          c = 'L'; break;
                        case CEC_OP_UI_CMD_RIGHT:         c = 'R'; break;
                        case CEC_OP_UI_CMD_SELECT:        c = 'E'; break;  // OK
                        case CEC_OP_UI_CMD_BACK:          c = 'B'; break;
                        case CEC_OP_UI_CMD_PLAY:          c = 'P'; break;
                        case CEC_OP_UI_CMD_PAUSE:         c = 'A'; break;
                        case CEC_OP_UI_CMD_STOP:          c = 'S'; break;
                        case CEC_OP_UI_CMD_FAST_FORWARD:  c = 'F'; break;
                        case CEC_OP_UI_CMD_REWIND:        c = 'W'; break;
                        case CEC_OP_UI_CMD_SUB_PICTURE:   c = 'T'; break;  // subtitles
                        case CEC_OP_UI_CMD_F1_BLUE:       c = 'Z'; break;
                        case CEC_OP_UI_CMD_F2_RED:        c = 'X'; break;
                        case CEC_OP_UI_CMD_F3_GREEN:      c = 'G'; break;
                        case CEC_OP_UI_CMD_F4_YELLOW:     c = 'Y'; break;
                        default: break;
                    }
                    if (c) menu_send(c);
                }
            }
            // NOTE: we deliberately do NOT auto-answer <Request Active Source>
            // here. Claiming active source unprompted would yank the TV back to
            // the Pi whenever the user switches to another input. We only claim
            // it at startup-if-idle and on video state transitions (below), which
            // is enough to get the TV forwarding the remote to the menu.
            //
            // TV asks our menu state before forwarding keys -> say "activated".
            else if (op == CEC_MSG_MENU_REQUEST) {
                send_menu_status(fd, my_la, from,
                                 video_active() ? CEC_OP_MENU_STATE_DEACTIVATED
                                                : CEC_OP_MENU_STATE_ACTIVATED);
            }
        }

        // Check the video session state ~once a second (each check forks ss).
        if (++tick >= 3) {
            tick = 0;
            int v = video_active();
            // Rising edge of video -> switch the TV to us. Falling edge (back to
            // idle) -> reclaim Active Source so the menu regains remote focus.
            if (v != prev_video) one_touch_play(fd, my_la);
            prev_video = v;
        }
    }
    close(fd);
    return 0;
}
