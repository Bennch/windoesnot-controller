/*
 * nsw.c - Nintendo Switch Pro Controller support via evdev
 *
 * Copyright (C) 2026 André Lameira
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * - Uses the kernel hid-nintendo driver for communication
 * - Reads events from /dev/input/eventX
 * - Writes rumble via ioctl EVIOCSFF on the same fd
 * - Inotify for immediate disconnection detection
 * - Rate limiting to avoid duplicate commands
 * - Keybind support (button remapping) via keymap system
 * - Per-slot context cache for stability
 * - Rate limiting when forwarding to uinput
 * - PREVENTION AGAINST DOUBLE INITIALIZATION
 * - ROBUST UINPUT ERROR HANDLING
 * - UHID SUPPORT (Nintendo Switch Pro)
 * - BLUETOOTH OFFSET CORRECTION (kernel bug)
 * - Digital trigger mode support (L2/R2) via is_trigger_digital flag
 * - Capture button (BTN_Z) mapped to PHY_BTN_TOUCH
 */

#include "dstx.h"
#include "axes.h"
#include "keys.h"
#include <linux/input.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/inotify.h>
#include <limits.h>
#include <math.h>
#include <string.h>

// Macro to test bits
#define test_bit(nr, addr) \
    (((1UL << ((nr) % (sizeof(unsigned long) * 8))) & \
      ((addr)[(nr) / (sizeof(unsigned long) * 8)])) != 0)

// ========================================================================
// CONSTANTS
// ========================================================================
#define PADMAP_MAX                    64
#define NSW_INOTIFY_BUFFER_SIZE     4096
#define NSW_MAX_EFFECTS              16
#define NSW_FF_GAIN               0xFFFF
#define NSW_RUMBLE_RATE_LIMIT_US   50000  // 50ms minimum between rumble commands
#define NSW_UINPUT_RATE_LIMIT_US   4000   // 4ms minimum between uinput events
#define NSW_MAX_RUMBLE_LOGS          5    // Maximum rumble logs per second

// Stick centre: some kernels (and some controllers) report a resting stick off-centre, which makes the camera
// spin in games. Instead of fixed numbers the daemon learns the resting position of every stick: when a stick
// stays perfectly still for a while and close to the middle, that position is taken as the centre. Switch off
// with the file /etc/dstx/nsw-no-autocenter (switch in WinDoesNot Settings > Input and in the controller app).
#define NSW_AC_STILL_BAND     600     // a stick counts as still within +-600 (about 2 %)
#define NSW_AC_STILL_MS      1500     // ... for this long
#define NSW_AC_MAX_OFFSET    6000     // a centre further away than about 18 % is a held stick, not a resting one
#define NSW_AC_MIN_CHANGE     120     // do not chase tiny changes

// ========================================================================
// INTERNAL STRUCTURES (COMPLETELY PRIVATE)
// ========================================================================

typedef struct {
    int event_fd;                    // /dev/input/eventX file descriptor
    int inotify_fd;                  // inotify file descriptor
    int inotify_wd;                  // inotify watch descriptor
    int effect_id;                   // ID of active rumble effect
    bool connected;                  // Connection state
    bool initialized;                // Whether initialized
    char event_path[PATH_MAX];       // Event device path
    int slot_index;                  // Slot index (for logging)
    
    // Cache of last rumble sent
    uint8_t last_strong;             // Last strong value sent
    uint8_t last_weak;               // Last weak value sent
    struct timeval last_rumble_time; // Time of last rumble command
    int rumble_log_count;            // Counter for log rate limiting
    struct timeval last_rumble_log_time; // Last time rumble was logged
    
    // Cache of last state sent to uinput
    uint8_t last_cross, last_circle, last_square, last_triangle;
    uint8_t last_l1, last_r1, last_l2, last_r2;
    uint8_t last_share, last_options, last_ps, last_l3, last_r3;
    int16_t last_lx, last_ly, last_rx, last_ry;
    int16_t last_lt, last_rt;
    int last_hatx, last_haty;
    
    // Rate limiting for uinput
    struct timeval last_uinput_time;
    
    // Prevention against double initialization
    bool is_active;                  // Whether thread is active
    pid_t thread_pid;                // Thread PID (for debugging)
    
    // ===== UHID SUPPORT =====
    int uhid_fd;                     // UHID fd (-1 if not used)
    
    // ===== STICK VALUES (already normalized by kernel) =====
    int16_t lx, ly, rx, ry;

    // ===== STICK CENTRE LEARNED AT RUN TIME (see NSW_AC_*) =====
    int32_t ac_off[4];               // learned centre per axis: LX LY RX RY
    int32_t ac_anchor[4];            // position the current still phase started at
    long ac_since[2];                // when the left / right stick became still (ms), 0 = moving
    
    // ===== RAW PHYSICAL BUTTON STATE (persistent across calls) =====
    uint8_t phy_raw[PHY_BTN_COUNT];

    // ===== GENERIC GAMEPAD SUPPORT (WinDoesNot extension) =====
    // A generic pad is any evdev gamepad that is not natively handled. Axis roles
    // and ranges differ between devices, so they are detected once at init.
    bool generic;
    int ax_lx, ax_ly, ax_rx, ax_ry;  // ABS codes of the sticks (-1 = absent)
    int ax_lt, ax_rt;                // ABS codes of analog triggers (-1 = digital buttons)
    int32_t abs_min[ABS_CNT];
    int32_t abs_max[ABS_CNT];
    bool grabbed;                    // EVIOCGRAB active (exclusive access)

    // ----- Per-device mapping table ("padmap", see padmap_parse) -----
    uint16_t vid, pid;               // USB ids, name of the stored map file
    bool has_map;                    // a mapping table replaces the built-in defaults
    int nmap;
    struct {
        uint8_t kind;                // 1 = EV_KEY code, 2 = half of an axis acting as button
        uint16_t code;
        int8_t dir;                  // kind 2: +1 / -1 side of the axis
        uint8_t phy;                 // target PHY_BTN_*
    } map[PADMAP_MAX];
    bool ax_inv[6];                  // axis roles lx ly rx ry lt rt: reversed direction
    int32_t abs_rest[ABS_CNT];       // resting value of every axis (read at init)
    int8_t abs_active[ABS_CNT];      // raw-event reporting: side currently deflected
} nsw_context_t;

// Global context (one per slot) - COMPLETELY PRIVATE TO THIS FILE
static nsw_context_t g_nsw_contexts[MAX_SLOTS] = {0};

// Counters for diagnostic logs (not reentrant, but sufficient for debugging)
static int rumble_log_counter = 0;
static int read_events_counter = 0;
static int keymap_counter = 0;
#define RUMBLE_LOG_RATE 10
#define READ_LOG_RATE 100
#define KEYMAP_LOG_RATE 100

// ========================================================================
// STATIC HELPER FUNCTIONS
// ========================================================================

static inline int get_slot_index(controller_t *slot)
{
    return (int)(slot - shm_ptr->slots);
}

static inline nsw_context_t *get_context(controller_t *slot)
{
    int idx = get_slot_index(slot);
    if (idx < 0 || idx >= MAX_SLOTS) return NULL;
    return &g_nsw_contexts[idx];
}

/**
 * clamp_u8 - Ensures an integer value is within uint8_t range
 */
static inline uint8_t clamp_u8(int val, uint8_t min, uint8_t max, uint8_t def)
{
    if (val < min || val > max) return def;
    return (uint8_t)val;
}

/**
 * should_log_rumble - Rate limiting for rumble logs
 */
static inline bool should_log_rumble(nsw_context_t *ctx)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    
    long elapsed_us = (now.tv_sec - ctx->last_rumble_log_time.tv_sec) * 1000000L +
                      (now.tv_usec - ctx->last_rumble_log_time.tv_usec);
    
    if (elapsed_us > 1000000) { // 1 second
        ctx->rumble_log_count = 0;
        ctx->last_rumble_log_time = now;
    }
    
    if (ctx->rumble_log_count < NSW_MAX_RUMBLE_LOGS) {
        ctx->rumble_log_count++;
        return true;
    }
    
    return false;
}

/**
 * nsw_find_evdev_device - Finds the NSW Pro evdev device
 * @param slot: Pointer to slot (to fill input_nodes)
 * @return file descriptor of the device, or -1 if not found
 */
static int nsw_find_evdev_device(controller_t *slot)
{
    if (slot && slot->type == TYPE_GENERIC) {
        // Generic pads are registered by their evdev path, no search needed
        int gfd = open(slot->dev_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (gfd < 0) gfd = open(slot->dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (gfd < 0) {
            syslog(LOG_ERR, "GENERIC: Cannot open %s: %s", slot->dev_path, strerror(errno));
            return -1;
        }
        char gname[256] = "";
        ioctl(gfd, EVIOCGNAME(sizeof(gname)), gname);
        snprintf(slot->input_nodes[0].path, PATH_MAX, "%s", slot->dev_path);
        snprintf(slot->input_nodes[0].name, sizeof(slot->input_nodes[0].name), "%s", gname);
        slot->num_input_nodes = 1;
        return gfd;
    }

    DIR *dir = opendir("/dev/input");
    if (!dir) {
        syslog(LOG_ERR, "NSW: Could not open /dev/input");
        return -1;
    }

    struct dirent *entry;
    int found_fd = -1;
    int event_index = 0;

    syslog(LOG_INFO, "NSW: Looking for Pro Controller device...");

    while ((entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, "event", 5) != 0)
            continue;

        char path[PATH_MAX];
        snprintf(path, sizeof(path), "/dev/input/%s", entry->d_name);

        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;

        // Get device name
        char name[256];
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) < 0) {
            close(fd);
            continue;
        }

        // Check if it's a Pro Controller (ignore IMU devices)
        bool is_pro_controller = false;
        
        if (strstr(name, "Pro Controller") != NULL && strstr(name, "IMU") == NULL) {
            is_pro_controller = true;
        } else if (strstr(name, "Nintendo") != NULL && 
                   strstr(name, "Controller") != NULL &&
                   strstr(name, "IMU") == NULL) {
            is_pro_controller = true;
        }

        if (is_pro_controller) {
            syslog(LOG_INFO, "NSW: Found: %s - %s", path, name);
            
            // Store in SHM for future reference
            if (slot && event_index < MAX_INPUT_NODES) {
                snprintf(slot->input_nodes[event_index].path, PATH_MAX, "%s", path);
                
                int len = snprintf(slot->input_nodes[event_index].name, 
                                   sizeof(slot->input_nodes[event_index].name), 
                                   "%s", name);
                if (len >= (int)sizeof(slot->input_nodes[event_index].name)) {
                    syslog(LOG_DEBUG, "NSW: Device name truncated");
                }
                
                slot->num_input_nodes = event_index + 1;
            }
            
            found_fd = fd;
            event_index++;
            break; // Take only the first non-IMU device
        } else {
            close(fd);
        }
    }

    closedir(dir);
    
    if (found_fd >= 0) {
        syslog(LOG_INFO, "NSW: Event device found (fd=%d)", found_fd);
    } else {
        syslog(LOG_ERR, "NSW: No Pro Controller device found");
    }
    
    return found_fd;
}

/**
 * nsw_setup_inotify - Configures inotify monitoring for the device
 * @param ctx: NSW context
 * @return true if configured successfully
 */
static bool nsw_setup_inotify(nsw_context_t *ctx)
{
    ctx->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ctx->inotify_fd < 0) {
        syslog(LOG_WARNING, "NSW: Failed to create inotify: %s", strerror(errno));
        return false;
    }

    // Monitor the directory containing the device
    char dir_path[PATH_MAX];
    strncpy(dir_path, ctx->event_path, sizeof(dir_path)-1);
    dir_path[sizeof(dir_path)-1] = '\0';
    char *last_slash = strrchr(dir_path, '/');
    if (last_slash) {
        *last_slash = '\0';
    } else {
        strcpy(dir_path, "/dev/input");
    }

    ctx->inotify_wd = inotify_add_watch(ctx->inotify_fd, dir_path, IN_DELETE);
    if (ctx->inotify_wd < 0) {
        syslog(LOG_WARNING, "NSW: Failed to add inotify watch: %s", strerror(errno));
        close(ctx->inotify_fd);
        ctx->inotify_fd = -1;
        return false;
    }

    syslog(LOG_INFO, "NSW: Inotify configured for %s", dir_path);
    return true;
}

/**
 * nsw_check_inotify - Checks if the device has been removed
 * @param ctx: NSW context
 * @return true if the device was removed
 */
static bool nsw_check_inotify(nsw_context_t *ctx)
{
    if (ctx->inotify_fd < 0) return false;

    char buffer[NSW_INOTIFY_BUFFER_SIZE] __attribute__ ((aligned(__alignof__(struct inotify_event))));
    ssize_t len = read(ctx->inotify_fd, buffer, sizeof(buffer));
    
    if (len <= 0) return false;

    for (char *ptr = buffer; ptr < buffer + len; ) {
        struct inotify_event *event = (struct inotify_event *)ptr;
        
        if (event->wd == ctx->inotify_wd && (event->mask & IN_DELETE)) {
            if (strstr(ctx->event_path, event->name) != NULL) {
                syslog(LOG_INFO, "NSW: Device %s was removed", event->name);
                return true;
            }
        }
        
        ptr += sizeof(struct inotify_event) + event->len;
    }
    
    return false;
}

/**
 * clamp_axis - Keeps values within allowed range (-32768..32767)
 */
static inline int16_t clamp_axis(int32_t val) {
    if (val > 32767) return 32767;
    if (val < -32768) return -32768;
    return (int16_t)val;
}

/**
 * generic_scale_stick - Maps a raw axis value to the full int16 range
 */
static int16_t generic_scale_stick(const nsw_context_t *ctx, int code, int32_t value)
{
    int32_t lo = ctx->abs_min[code], hi = ctx->abs_max[code];
    if (hi <= lo) return 0;
    int64_t scaled = ((int64_t)(value - lo) * 65535) / (hi - lo) - 32768;
    return clamp_axis((int32_t)scaled);
}

/**
 * generic_scale_trigger - Maps a raw axis value to 0..255
 */
static uint8_t generic_scale_trigger(const nsw_context_t *ctx, int code, int32_t value)
{
    int32_t lo = ctx->abs_min[code], hi = ctx->abs_max[code];
    if (hi <= lo) return 0;
    int64_t scaled = ((int64_t)(value - lo) * 255) / (hi - lo);
    if (scaled < 0) scaled = 0;
    if (scaled > 255) scaled = 255;
    return (uint8_t)scaled;
}

/**
 * generic_handle_abs - Axis event of a generic pad (roles detected at init)
 */
static void generic_handle_abs(nsw_context_t *ctx, controller_t *slot, const struct input_event *ev)
{
    int c = ev->code;
    if (c == ABS_HAT0X) {
        ctx->phy_raw[PHY_BTN_DPAD_LEFT]  = (ev->value < 0);
        ctx->phy_raw[PHY_BTN_DPAD_RIGHT] = (ev->value > 0);
    } else if (c == ABS_HAT0Y) {
        ctx->phy_raw[PHY_BTN_DPAD_UP]    = (ev->value < 0);
        ctx->phy_raw[PHY_BTN_DPAD_DOWN]  = (ev->value > 0);
    } else if (c < 0 || c >= ABS_CNT) {
        return;
    } else if (c == ctx->ax_lx) {
        ctx->lx = generic_scale_stick(ctx, c, ev->value);
    } else if (c == ctx->ax_ly) {
        ctx->ly = generic_scale_stick(ctx, c, ev->value);
    } else if (c == ctx->ax_rx) {
        ctx->rx = generic_scale_stick(ctx, c, ev->value);
    } else if (c == ctx->ax_ry) {
        ctx->ry = generic_scale_stick(ctx, c, ev->value);
    } else if (c == ctx->ax_lt) {
        uint8_t t = generic_scale_trigger(ctx, c, ev->value);
        slot->LT = t;
        ctx->phy_raw[PHY_BTN_L2] = (t > 77);
    } else if (c == ctx->ax_rt) {
        uint8_t t = generic_scale_trigger(ctx, c, ev->value);
        slot->RT = t;
        ctx->phy_raw[PHY_BTN_R2] = (t > 77);
    }
}

/**
 * generic_probe_axes - Reads axis ranges and decides which axis is which
 */
static void generic_probe_axes(nsw_context_t *ctx, int fd)
{
    unsigned long abs_bits[(ABS_CNT + 8 * sizeof(unsigned long) - 1) / (8 * sizeof(unsigned long))];
    memset(abs_bits, 0, sizeof(abs_bits));
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits);

    for (int code = 0; code < ABS_CNT; code++) {
        if (!test_bit(code, abs_bits)) continue;
        struct input_absinfo info;
        if (ioctl(fd, EVIOCGABS(code), &info) == 0) {
            ctx->abs_min[code] = info.minimum;
            ctx->abs_max[code] = info.maximum;
            ctx->abs_rest[code] = info.value;
        }
    }

    ctx->ax_lx = test_bit(ABS_X, abs_bits) ? ABS_X : -1;
    ctx->ax_ly = test_bit(ABS_Y, abs_bits) ? ABS_Y : -1;
    ctx->ax_lt = ctx->ax_rt = -1;
    if (test_bit(ABS_RX, abs_bits) && test_bit(ABS_RY, abs_bits)) {
        // Xbox-like: right stick on RX/RY, analog triggers on Z/RZ (if present)
        ctx->ax_rx = ABS_RX;
        ctx->ax_ry = ABS_RY;
        if (test_bit(ABS_Z, abs_bits))  ctx->ax_lt = ABS_Z;
        if (test_bit(ABS_RZ, abs_bits)) ctx->ax_rt = ABS_RZ;
    } else if (test_bit(ABS_Z, abs_bits) && test_bit(ABS_RZ, abs_bits)) {
        // Classic HID pad: right stick on Z/RZ, triggers are buttons
        ctx->ax_rx = ABS_Z;
        ctx->ax_ry = ABS_RZ;
    } else {
        ctx->ax_rx = ctx->ax_ry = -1;
    }
    syslog(LOG_INFO, "GENERIC: axes LX=%d LY=%d RX=%d RY=%d LT=%d RT=%d",
           ctx->ax_lx, ctx->ax_ly, ctx->ax_rx, ctx->ax_ry, ctx->ax_lt, ctx->ax_rt);
}

// ------------------------------------------------------------------------
// PER-DEVICE MAPPING TABLE ("padmap", WinDoesNot extension)
//
// Text format, one entry per line (# starts a comment):
//   key  <evdev code> <phy>              button -> PHY_BTN_* index
//   abs  <abs code> <+1|-1> <phy>        one side of an axis acts as a button (hats, ...)
//   axis <abs code> <lx|ly|rx|ry|lt|rt> [inv]   analog stick / trigger role
// Stored per vendor/product in <base>/padmaps/VVVV_PPPP.map.
// ------------------------------------------------------------------------
#ifdef DSTX_BASE_DIR
#define PADMAP_BASE DSTX_BASE_DIR
#else
#define PADMAP_BASE "/etc/dstx"
#endif

static const char *const padmap_roles[6] = { "lx", "ly", "rx", "ry", "lt", "rt" };

static void padmap_file(const nsw_context_t *ctx, char *out, size_t n)
{
    snprintf(out, n, PADMAP_BASE "/padmaps/%04x_%04x.map", ctx->vid, ctx->pid);
}

static void raw_publish(controller_t *slot, uint8_t kind, uint16_t code, uint8_t dir)
{
    atomic_store(&slot->raw_code, code);
    atomic_store(&slot->raw_kind, kind);
    atomic_store(&slot->raw_dir, dir);
    atomic_fetch_add(&slot->raw_seq, 1);
}

/** Reports the side of an axis once it leaves its rest position (for the wizard). */
static void generic_report_abs(nsw_context_t *ctx, controller_t *slot, const struct input_event *ev)
{
    int c = ev->code;
    if (c < 0 || c >= ABS_CNT) return;
    int32_t range = ctx->abs_max[c] - ctx->abs_min[c];
    if (range <= 0) return;
    int32_t d = ev->value - ctx->abs_rest[c];
    int32_t ad = d < 0 ? -d : d;
    int8_t act = ctx->abs_active[c];
    if (act == 0) {
        if ((int64_t)ad * 5 > (int64_t)range * 2) {          // beyond 40 % of the range
            act = d > 0 ? 1 : -1;
            raw_publish(slot, 2, (uint16_t)c, act > 0 ? 1 : 2);
        }
    } else if ((int64_t)ad * 5 < range) {                     // back below 20 %
        act = 0;
    }
    ctx->abs_active[c] = act;
}

static void padmap_set_phy(nsw_context_t *ctx, controller_t *slot, uint8_t phy, int pressed)
{
    ctx->phy_raw[phy] = pressed ? 1 : 0;
    if (phy == PHY_BTN_L2) slot->LT = pressed ? 255 : 0;
    else if (phy == PHY_BTN_R2) slot->RT = pressed ? 255 : 0;
}

static void padmap_key(nsw_context_t *ctx, controller_t *slot, int code, int value)
{
    if (value > 1) return;                                    // ignore auto-repeat
    for (int i = 0; i < ctx->nmap; i++)
        if (ctx->map[i].kind == 1 && ctx->map[i].code == code)
            padmap_set_phy(ctx, slot, ctx->map[i].phy, value);
}

static void padmap_abs(nsw_context_t *ctx, controller_t *slot, const struct input_event *ev)
{
    int c = ev->code;
    if (c < 0 || c >= ABS_CNT) return;
    int32_t range = ctx->abs_max[c] - ctx->abs_min[c];
    for (int i = 0; i < ctx->nmap && range > 0; i++) {
        if (ctx->map[i].kind != 2 || ctx->map[i].code != c) continue;
        int64_t d = (int64_t)ev->value - ctx->abs_rest[c];
        if (ctx->map[i].dir < 0) d = -d;
        padmap_set_phy(ctx, slot, ctx->map[i].phy, d * 5 > (int64_t)range * 2);
    }
    int16_t st = 0;
    uint8_t tr = 0;
    if (c == ctx->ax_lx || c == ctx->ax_ly || c == ctx->ax_rx || c == ctx->ax_ry) {
        st = generic_scale_stick(ctx, c, ev->value);
        if (c == ctx->ax_lx) { ctx->lx = ctx->ax_inv[0] ? clamp_axis(-(int32_t)st) : st; }
        if (c == ctx->ax_ly) { ctx->ly = ctx->ax_inv[1] ? clamp_axis(-(int32_t)st) : st; }
        if (c == ctx->ax_rx) { ctx->rx = ctx->ax_inv[2] ? clamp_axis(-(int32_t)st) : st; }
        if (c == ctx->ax_ry) { ctx->ry = ctx->ax_inv[3] ? clamp_axis(-(int32_t)st) : st; }
    }
    if (c == ctx->ax_lt) {
        tr = generic_scale_trigger(ctx, c, ev->value);
        if (ctx->ax_inv[4]) tr = 255 - tr;
        slot->LT = tr;
        ctx->phy_raw[PHY_BTN_L2] = (tr > 77);
    }
    if (c == ctx->ax_rt) {
        tr = generic_scale_trigger(ctx, c, ev->value);
        if (ctx->ax_inv[5]) tr = 255 - tr;
        slot->RT = tr;
        ctx->phy_raw[PHY_BTN_R2] = (tr > 77);
    }
}

/** Parses a table; on success it replaces the active mapping. */
static bool padmap_parse(nsw_context_t *ctx, const char *text)
{
    typeof(ctx->map) map;
    int nmap = 0;
    int axc[6] = { -1, -1, -1, -1, -1, -1 };
    bool inv[6] = { false };
    char *copy = strdup(text);
    if (!copy) return false;
    bool ok = true;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line && ok; line = strtok_r(NULL, "\n", &save)) {
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '#' || *line == '\0') continue;
        int a, b, c;
        char role[8], flag[8];
        flag[0] = '\0';
        if (sscanf(line, "key %d %d", &a, &b) == 2) {
            if (a < 0 || a > KEY_MAX || b < 0 || b >= PHY_BTN_COUNT || nmap >= PADMAP_MAX) { ok = false; break; }
            map[nmap].kind = 1; map[nmap].code = a; map[nmap].dir = 0; map[nmap].phy = b; nmap++;
        } else if (sscanf(line, "abs %d %d %d", &a, &b, &c) == 3) {
            if (a < 0 || a >= ABS_CNT || (b != 1 && b != -1) || c < 0 || c >= PHY_BTN_COUNT || nmap >= PADMAP_MAX) { ok = false; break; }
            map[nmap].kind = 2; map[nmap].code = a; map[nmap].dir = b; map[nmap].phy = c; nmap++;
        } else if (sscanf(line, "axis %d %7s %7s", &a, role, flag) >= 2) {
            int r = -1;
            for (int i = 0; i < 6; i++) if (strcmp(role, padmap_roles[i]) == 0) r = i;
            if (a < 0 || a >= ABS_CNT || r < 0) { ok = false; break; }
            axc[r] = a;
            inv[r] = (strcmp(flag, "inv") == 0);
        } else {
            ok = false;
        }
    }
    free(copy);
    if (!ok) return false;

    memcpy(ctx->map, map, sizeof(map[0]) * nmap);
    ctx->nmap = nmap;
    ctx->ax_lx = axc[0]; ctx->ax_ly = axc[1]; ctx->ax_rx = axc[2]; ctx->ax_ry = axc[3];
    ctx->ax_lt = axc[4]; ctx->ax_rt = axc[5];
    memcpy(ctx->ax_inv, inv, sizeof(inv));
    ctx->has_map = true;
    memset(ctx->phy_raw, 0, sizeof(ctx->phy_raw));
    ctx->lx = ctx->ly = ctx->rx = ctx->ry = 0;
    return true;
}

static void padmap_load(nsw_context_t *ctx, controller_t *slot)
{
    char path[160];
    padmap_file(ctx, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[sizeof(slot->padmap_text)];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    if (padmap_parse(ctx, buf)) {
        memcpy(slot->padmap_text, buf, n + 1);
        syslog(LOG_INFO, "GENERIC: Slot %d loaded pad map %s (%d entries)", ctx->slot_index, path, ctx->nmap);
    } else {
        syslog(LOG_WARNING, "GENERIC: Slot %d ignores invalid pad map %s", ctx->slot_index, path);
    }
}

static void padmap_save(nsw_context_t *ctx, const char *text)
{
    mkdir(PADMAP_BASE, 0755);
    mkdir(PADMAP_BASE "/padmaps", 0755);
    char path[160];
    padmap_file(ctx, path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f) { syslog(LOG_WARNING, "GENERIC: Cannot write %s: %s", path, strerror(errno)); return; }
    fputs(text, f);
    fclose(f);
}

/** Applies a mapping or clear request sent by the UI (called from nsw_monitor). */
static void padmap_poll(nsw_context_t *ctx, controller_t *slot)
{
    if (atomic_exchange(&slot->padmap_clear_request, false)) {
        ctx->has_map = false;
        ctx->nmap = 0;
        memset(ctx->ax_inv, 0, sizeof(ctx->ax_inv));
        memset(ctx->phy_raw, 0, sizeof(ctx->phy_raw));
        generic_probe_axes(ctx, ctx->event_fd);
        char path[160];
        padmap_file(ctx, path, sizeof(path));
        unlink(path);
        slot->padmap_text[0] = '\0';
        atomic_fetch_add(&slot->padmap_gen, 1);
        syslog(LOG_INFO, "GENERIC: Slot %d pad map cleared", ctx->slot_index);
    }
    if (atomic_exchange(&slot->padmap_set_request, false)) {
        char buf[sizeof(slot->padmap_text)];
        memcpy(buf, slot->padmap_text, sizeof(buf));
        buf[sizeof(buf) - 1] = '\0';
        if (padmap_parse(ctx, buf)) {
            padmap_save(ctx, buf);
            atomic_fetch_add(&slot->padmap_gen, 1);
            syslog(LOG_INFO, "GENERIC: Slot %d pad map applied (%d entries)", ctx->slot_index, ctx->nmap);
        } else {
            syslog(LOG_WARNING, "GENERIC: Slot %d rejected invalid pad map", ctx->slot_index);
        }
    }
}

static long nsw_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static bool nsw_autocenter_enabled(void)
{
    // The file is looked at again every two seconds, so the switches take effect without restarting the daemon.
    static _Atomic int enabled = -1;
    static _Atomic long checked_ms = 0;
    long now = nsw_now_ms();
    if (atomic_load(&enabled) < 0 || now - atomic_load(&checked_ms) >= 2000) {
        atomic_store(&enabled, access("/etc/dstx/nsw-no-autocenter", F_OK) != 0);
        atomic_store(&checked_ms, now);
    }
    return atomic_load(&enabled) != 0;
}

// Learn the resting position of one stick (axes a, a+1 of ac_*). Returns nothing; updates ctx->ac_off.
static void nsw_autocenter_stick(nsw_context_t *ctx, int stick, int16_t x, int16_t y, long now)
{
    int a = stick * 2;
    int32_t cur[2] = { x, y };
    bool moved = false;
    for (int i = 0; i < 2; i++) {
        int32_t d = cur[i] - ctx->ac_anchor[a + i];
        if (d > NSW_AC_STILL_BAND || d < -NSW_AC_STILL_BAND) moved = true;
    }
    if (moved || ctx->ac_since[stick] == 0) {
        ctx->ac_anchor[a] = cur[0];
        ctx->ac_anchor[a + 1] = cur[1];
        ctx->ac_since[stick] = now;
        return;
    }
    if (now - ctx->ac_since[stick] < NSW_AC_STILL_MS) return;
    for (int i = 0; i < 2; i++) {
        int32_t c = ctx->ac_anchor[a + i];
        if (c > NSW_AC_MAX_OFFSET || c < -NSW_AC_MAX_OFFSET) return;    // held, not resting
    }
    for (int i = 0; i < 2; i++) {
        int32_t c = ctx->ac_anchor[a + i];
        int32_t d = c - ctx->ac_off[a + i];
        if (d > NSW_AC_MIN_CHANGE || d < -NSW_AC_MIN_CHANGE) {
            ctx->ac_off[a + i] = c;
            syslog(LOG_INFO, "NSW: Slot %d stick centre learned: %s %d", ctx->slot_index,
                   (const char *[]){"LX","LY","RX","RY"}[a + i], (int)c);
        }
    }
    ctx->ac_since[stick] = now;
}

/**
 * nsw_apply_transforms - Applies transforms to axes, including the learned stick centre
 * @param slot: Pointer to slot
 * @param ctx: NSW context
 *
 * The kernel already provides values in the correct standard (Y positive = down).
 * The resting position of each stick is learned at run time (see nsw_autocenter_stick).
 */
static void nsw_apply_transforms(controller_t *slot, nsw_context_t *ctx)
{
    if (!slot || !ctx) return;
    
    // Raw stick values (read from evdev and kept in context)
    int16_t lx = ctx->lx;
    int16_t ly = ctx->ly;
    int16_t rx = ctx->rx;
    int16_t ry = ctx->ry;
    
    // === STICK CENTRE (learned) ===
    if (!ctx->generic && nsw_autocenter_enabled()) {
        long now = nsw_now_ms();
        nsw_autocenter_stick(ctx, 0, lx, ly, now);
        nsw_autocenter_stick(ctx, 1, rx, ry, now);
        lx = clamp_axis((int32_t)lx - ctx->ac_off[0]);
        ly = clamp_axis((int32_t)ly - ctx->ac_off[1]);
        rx = clamp_axis((int32_t)rx - ctx->ac_off[2]);
        ry = clamp_axis((int32_t)ry - ctx->ac_off[3]);
    }
    
    // Store normalized values
    slot->LX = lx;
    slot->LY = ly;
    slot->RX = rx;
    slot->RY = ry;
    
    // === APPLY SENSITIVITY ===
    apply_sensitivity_left(slot, &slot->LX, &slot->LY);
    apply_sensitivity_right(slot, &slot->RX, &slot->RY);
    
    // === USER-CONFIGURABLE Y-AXIS INVERSION (already normalized as boolean) ===
    bool invert_ly = (atomic_load(&slot->invert_ly) != 0);
    bool invert_ry = (atomic_load(&slot->invert_ry) != 0);
    
    if (invert_ly) {
        if (slot->LY == -32768)
            slot->LY = 32767;
        else
            slot->LY = -slot->LY;
    }
    
    if (invert_ry) {
        if (slot->RY == -32768)
            slot->RY = 32767;
        else
            slot->RY = -slot->RY;
    }
    
    // === APPLY RADIAL DEADZONE (validate range 0-100) ===
    uint8_t dz = atomic_load(&slot->deadzone);
    if (dz > 100) {
        syslog(LOG_WARNING, "NSW: Invalid deadzone (%d), using 0", dz);
        dz = 0;
    }
    if (dz > 0) {
        apply_deadzone(&slot->LX, &slot->LY, dz);
        apply_deadzone(&slot->RX, &slot->RY, dz);
    }
}

// ========================================================================
// PUBLIC FUNCTIONS
// ========================================================================

bool nsw_init(int fd, controller_t *slot)
{
    (void)fd;
    
    int idx = get_slot_index(slot);
    nsw_context_t *ctx = &g_nsw_contexts[idx];
    
    // Check if already initialized
    if (ctx->initialized) {
        syslog(LOG_WARNING, "NSW: Slot %d already initialized, ignoring duplicate init", idx);
        return true;
    }
    
    memset(ctx, 0, sizeof(nsw_context_t));
    ctx->slot_index = idx;
    ctx->effect_id = -1;
    ctx->last_strong = 0;
    ctx->last_weak = 0;
    ctx->is_active = true;
    ctx->thread_pid = getpid();
    ctx->uhid_fd = -1;
    ctx->lx = 0;
    ctx->ly = 0;
    ctx->rx = 0;
    ctx->ry = 0;
    memset(ctx->phy_raw, 0, sizeof(ctx->phy_raw));
    gettimeofday(&ctx->last_rumble_time, NULL);
    gettimeofday(&ctx->last_rumble_log_time, NULL);
    
    // Initialize uinput caches
    ctx->last_cross = 0;
    ctx->last_circle = 0;
    ctx->last_square = 0;
    ctx->last_triangle = 0;
    ctx->last_l1 = 0;
    ctx->last_r1 = 0;
    ctx->last_l2 = 0;
    ctx->last_r2 = 0;
    ctx->last_share = 0;
    ctx->last_options = 0;
    ctx->last_ps = 0;
    ctx->last_l3 = 0;
    ctx->last_r3 = 0;
    ctx->last_lx = 0;
    ctx->last_ly = 0;
    ctx->last_rx = 0;
    ctx->last_ry = 0;
    ctx->last_lt = -1;
    ctx->last_rt = -1;
    ctx->last_hatx = 0;
    ctx->last_haty = 0;
    gettimeofday(&ctx->last_uinput_time, NULL);
    
    syslog(LOG_INFO, "========== STARTING NSW PRO INITIALIZATION (Slot %d) ==========", idx);
    
    int event_fd = nsw_find_evdev_device(slot);
    if (event_fd < 0) {
        syslog(LOG_ERR, "NSW: ✗ Failed to find event device");
        ctx->is_active = false;
        return false;
    }
    
    ctx->event_fd = event_fd;
    ctx->generic = (slot->type == TYPE_GENERIC);
    ctx->ax_lx = ctx->ax_ly = ctx->ax_rx = ctx->ax_ry = ctx->ax_lt = ctx->ax_rt = -1;
    if (ctx->generic) {
        generic_probe_axes(ctx, event_fd);
        struct input_id gid;
        if (ioctl(event_fd, EVIOCGID, &gid) == 0) { ctx->vid = gid.vendor; ctx->pid = gid.product; }
        ctx->has_map = false;
        ctx->nmap = 0;
        memset(ctx->ax_inv, 0, sizeof(ctx->ax_inv));
        memset(ctx->abs_active, 0, sizeof(ctx->abs_active));
        padmap_load(ctx, slot);
    }
    
    char proc_path[PATH_MAX];
    snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", event_fd);
    ssize_t len = readlink(proc_path, ctx->event_path, sizeof(ctx->event_path)-1);
    if (len > 0) {
        ctx->event_path[len] = '\0';
        syslog(LOG_INFO, "NSW: Event device: %s", ctx->event_path);
    }
    
    nsw_setup_inotify(ctx);
    
    unsigned long ff_bits[256 / sizeof(unsigned long)];
    if (ioctl(event_fd, EVIOCGBIT(EV_FF, sizeof(ff_bits)), ff_bits) >= 0) {
        if (test_bit(FF_RUMBLE, ff_bits)) {
            syslog(LOG_INFO, "NSW: ✓ Rumble support detected");
            
            struct input_event gain_ev;
            memset(&gain_ev, 0, sizeof(gain_ev));
            gain_ev.type = EV_FF;
            gain_ev.code = FF_GAIN;
            gain_ev.value = NSW_FF_GAIN;
            if (safe_write(event_fd, &gain_ev, sizeof(gain_ev)) != sizeof(gain_ev)) {
                syslog(LOG_WARNING, "NSW: Failed to set FF_GAIN");
            }
        } else {
            syslog(LOG_WARNING, "NSW: ⚠ Device does not support rumble");
        }
    }
    
    int flags = fcntl(event_fd, F_GETFL, 0);
    fcntl(event_fd, F_SETFL, flags | O_NONBLOCK);
    
    ctx->connected = true;
    ctx->initialized = true;
    
    syslog(LOG_INFO, "========== NSW PRO INITIALIZATION COMPLETE (Slot %d) ==========", idx);
    return true;
}

/**
 * nsw_set_uhid_fd - Updates the UHID file descriptor in the NSW context
 * @param slot: Pointer to controller slot
 * @param uhid_fd: UHID file descriptor (-1 to disable)
 */
void nsw_set_uhid_fd(controller_t *slot, int uhid_fd)
{
    nsw_context_t *ctx = get_context(slot);
    if (!ctx || !ctx->initialized) return;
    
    ctx->uhid_fd = uhid_fd;
    // Rate-limited log (1 per second) for this category
    log_ratelimit_time(LOG_CAT_NSW, 1000000, LOG_DEBUG,
                       "NSW: Slot %d UHID fd updated to %d", ctx->slot_index, uhid_fd);
}

/**
 * nsw_read_events - Reads events from evdev device and updates SHM
 * @param slot: Pointer to controller slot
 * @param ufd: uinput file descriptor (for forwarding)
 * @return Number of events processed
 */
int nsw_read_events(controller_t *slot, int ufd)
{
    nsw_context_t *ctx = get_context(slot);
    if (!ctx || !ctx->initialized || !ctx->is_active || ctx->event_fd < 0) return 0;
    
    // Periodic log with time-based rate limit (1 per second) instead of pure counter
    if (log_ratelimit_time(LOG_CAT_NSW, 1000000, LOG_DEBUG,
                           "NSW_READ: slot %d, event_fd=%d", ctx->slot_index, ctx->event_fd)) {
        read_events_counter = 0; // reset for consistency, not strictly needed
    }
    
    // Get UHID fd from context
    int uhid_fd = ctx->uhid_fd;
    bool use_uhid = (uhid_fd >= 0);
    
    struct input_event ev;
    int count = 0;
    bool state_changed = false;
    
    // Process all available events (non-blocking)
    while (1) {
        ssize_t r = read(ctx->event_fd, &ev, sizeof(ev));
        if (r != sizeof(ev)) {
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            }
            if (r == 0 || (r < 0 && errno != EINTR)) {
                syslog(LOG_WARNING, "NSW: Event read error: %s", strerror(errno));
                ctx->connected = false;
                return count;
            }
            continue;
        }
        
        count++;
        state_changed = true;
        
        switch (ev.type) {
            case EV_KEY:
#ifdef DSTX_DEBUG_VERBOSE
                syslog(LOG_DEBUG, "NSW_EVENT: EV_KEY code=%d value=%d", ev.code, ev.value);
#endif
                if (ctx->generic) {
                    if (ev.value == 1) raw_publish(slot, 1, ev.code, 0);
                    if (ctx->has_map) { padmap_key(ctx, slot, ev.code, ev.value); break; }
                }
                switch (ev.code) {
                    // Face buttons (physical mapping)
                    case BTN_SOUTH: ctx->phy_raw[PHY_BTN_CROSS] = ev.value; break;
                    case BTN_EAST:  ctx->phy_raw[PHY_BTN_CIRCLE] = ev.value; break;
                    // Xbox-style pads (xpad & co.) use the legacy kernel naming: BTN_X (=BTN_NORTH)
                    // is the LEFT button and BTN_Y (=BTN_WEST) the TOP one. The Switch Pro driver
                    // reports true positions, so generic pads swap the two.
                    case BTN_NORTH: ctx->phy_raw[ctx->generic ? PHY_BTN_SQUARE : PHY_BTN_TRIANGLE] = ev.value; break;
                    case BTN_WEST:  ctx->phy_raw[ctx->generic ? PHY_BTN_TRIANGLE : PHY_BTN_SQUARE] = ev.value; break;
                    
                    // L1/R1 buttons
                    case BTN_TL:    ctx->phy_raw[PHY_BTN_L1] = ev.value; break;
                    case BTN_TR:    ctx->phy_raw[PHY_BTN_R1] = ev.value; break;
                    
                    // L2/R2 triggers
                    case BTN_DPAD_UP:    ctx->phy_raw[PHY_BTN_DPAD_UP]    = ev.value; break;
                    case BTN_DPAD_DOWN:  ctx->phy_raw[PHY_BTN_DPAD_DOWN]  = ev.value; break;
                    case BTN_DPAD_LEFT:  ctx->phy_raw[PHY_BTN_DPAD_LEFT]  = ev.value; break;
                    case BTN_DPAD_RIGHT: ctx->phy_raw[PHY_BTN_DPAD_RIGHT] = ev.value; break;

                    case BTN_TL2:
                        if (ctx->generic && ctx->ax_lt >= 0) break;  // analog axis drives L2
                        slot->LT = ev.value ? 255 : 0;   // analog value (for axes and LED)
                        ctx->phy_raw[PHY_BTN_L2] = ev.value; // raw state for keymap
                        break;
                    case BTN_TR2:
                        if (ctx->generic && ctx->ax_rt >= 0) break;  // analog axis drives R2
                        slot->RT = ev.value ? 255 : 0;
                        ctx->phy_raw[PHY_BTN_R2] = ev.value;
                        break;
                    
                    // System buttons
                    case BTN_SELECT: ctx->phy_raw[PHY_BTN_SHARE] = ev.value; break;
                    case BTN_START:  ctx->phy_raw[PHY_BTN_OPTIONS] = ev.value; break;
                    case BTN_MODE:   ctx->phy_raw[PHY_BTN_PS] = ev.value; break;
                    
                    // Stick buttons
                    case BTN_THUMBL: ctx->phy_raw[PHY_BTN_L3] = ev.value; break;
                    case BTN_THUMBR: ctx->phy_raw[PHY_BTN_R3] = ev.value; break;
                    
                    // Capture button (mapped to TOUCH)
                    case BTN_Z:
                        ctx->phy_raw[PHY_BTN_TOUCH] = ev.value;
                        break;
                }
                break;
                
            case EV_ABS:
#ifdef DSTX_DEBUG_VERBOSE
                syslog(LOG_DEBUG, "NSW_EVENT: EV_ABS code=%d value=%d", ev.code, ev.value);
#endif
                if (ctx->generic) {
                    generic_report_abs(ctx, slot, &ev);
                    if (ctx->has_map) padmap_abs(ctx, slot, &ev);
                    else generic_handle_abs(ctx, slot, &ev);
                    break;
                }
                switch (ev.code) {
                    case ABS_X:   ctx->lx = ev.value; break;
                    case ABS_Y:   ctx->ly = ev.value; break;
                    case ABS_RX:  ctx->rx = ev.value; break;
                    case ABS_RY:  ctx->ry = ev.value; break;
                    case ABS_HAT0X:
                        ctx->phy_raw[PHY_BTN_DPAD_LEFT]  = (ev.value == -1);
                        ctx->phy_raw[PHY_BTN_DPAD_RIGHT] = (ev.value == 1);
                        break;
                    case ABS_HAT0Y:
                        ctx->phy_raw[PHY_BTN_DPAD_UP]    = (ev.value == -1);
                        ctx->phy_raw[PHY_BTN_DPAD_DOWN]  = (ev.value == 1);
                        break;
                }
                break;
        }
    }
    
    // Log number of processed events (time-based rate limit)
    if (log_ratelimit_time(LOG_CAT_NSW, 1000000, LOG_DEBUG,
                           "NSW_READ: processed %d events, state_changed=%d", count, state_changed)) {
        read_events_counter = 0;
    }
    
    // ===== APPLY AXIS TRANSFORMS (sticks) =====
    nsw_apply_transforms(slot, ctx);
    
    // ===== APPLY KEYBIND (physical → logical mapping) =====
    // Rate-limited log for keymap application (1 per second)
    if (log_ratelimit_time(LOG_CAT_NSW, 1000000, LOG_DEBUG,
                           "NSW_KEYMAP: applying map, phy_raw[0-3]=%d,%d,%d,%d, phy_raw[L2,R2]=%d,%d, phy_raw[TOUCH]=%d",
                           ctx->phy_raw[0], ctx->phy_raw[1], ctx->phy_raw[2], ctx->phy_raw[3],
                           ctx->phy_raw[PHY_BTN_L2], ctx->phy_raw[PHY_BTN_R2],
                           ctx->phy_raw[PHY_BTN_TOUCH])) {
        keymap_counter = 0;
    }
    keys_apply_map(slot, slot->keymap, ctx->phy_raw);
    
    // ===== FORWARD TO UINPUT OR UHID =====
    if (state_changed) {
        struct timeval now;
        gettimeofday(&now, NULL);
        long elapsed_us = (now.tv_sec - ctx->last_uinput_time.tv_sec) * 1000000L +
                          (now.tv_usec - ctx->last_uinput_time.tv_usec);
        
        if (elapsed_us >= NSW_UINPUT_RATE_LIMIT_US) {
            
            // ===== UINPUT =====
            if (ufd >= 0 && !use_uhid) {
                struct input_event new_ev;
                memset(&new_ev, 0, sizeof(new_ev));
                gettimeofday(&new_ev.time, NULL);
                bool sent = false;
                
                // Logical buttons (result of keymap)
                if (slot->cross != ctx->last_cross) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_SOUTH; new_ev.value = slot->cross;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send cross event");
                    sent = true;
                    ctx->last_cross = slot->cross;
                }
                if (slot->circle != ctx->last_circle) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_EAST; new_ev.value = slot->circle;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send circle event");
                    sent = true;
                    ctx->last_circle = slot->circle;
                }
                if (slot->square != ctx->last_square) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_NORTH; new_ev.value = slot->square;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send square event");
                    sent = true;
                    ctx->last_square = slot->square;
                }
                if (slot->triangle != ctx->last_triangle) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_WEST; new_ev.value = slot->triangle;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send triangle event");
                    sent = true;
                    ctx->last_triangle = slot->triangle;
                }
                if (slot->L1 != ctx->last_l1) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_TL; new_ev.value = slot->L1;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send L1 event");
                    sent = true;
                    ctx->last_l1 = slot->L1;
                }
                if (slot->R1 != ctx->last_r1) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_TR; new_ev.value = slot->R1;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send R1 event");
                    sent = true;
                    ctx->last_r1 = slot->R1;
                }
                if (slot->Share != ctx->last_share) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_SELECT; new_ev.value = slot->Share;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send Share event");
                    sent = true;
                    ctx->last_share = slot->Share;
                }
                if (slot->Options != ctx->last_options) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_START; new_ev.value = slot->Options;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send Options event");
                    sent = true;
                    ctx->last_options = slot->Options;
                }
                if (slot->PS != ctx->last_ps) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_MODE; new_ev.value = slot->PS;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send PS event");
                    sent = true;
                    ctx->last_ps = slot->PS;
                }
                if (slot->L3 != ctx->last_l3) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_THUMBL; new_ev.value = slot->L3;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send L3 event");
                    sent = true;
                    ctx->last_l3 = slot->L3;
                }
                if (slot->R3 != ctx->last_r3) {
                    new_ev.type = EV_KEY; new_ev.code = BTN_THUMBR; new_ev.value = slot->R3;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send R3 event");
                    sent = true;
                    ctx->last_r3 = slot->R3;
                }
                
                // Stick axes
                if (slot->LX != ctx->last_lx) {
                    new_ev.type = EV_ABS; new_ev.code = ABS_X; new_ev.value = slot->LX;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send LX axis");
                    sent = true;
                    ctx->last_lx = slot->LX;
                }
                if (slot->LY != ctx->last_ly) {
                    new_ev.type = EV_ABS; new_ev.code = ABS_Y; new_ev.value = slot->LY;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send LY axis");
                    sent = true;
                    ctx->last_ly = slot->LY;
                }
                if (slot->RX != ctx->last_rx) {
                    new_ev.type = EV_ABS; new_ev.code = ABS_RX; new_ev.value = slot->RX;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send RX axis");
                    sent = true;
                    ctx->last_rx = slot->RX;
                }
                if (slot->RY != ctx->last_ry) {
                    new_ev.type = EV_ABS; new_ev.code = ABS_RY; new_ev.value = slot->RY;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send RY axis");
                    sent = true;
                    ctx->last_ry = slot->RY;
                }
                
                bool trig_digital = (atomic_load(&slot->is_trigger_digital) != 0);
                
                if (!trig_digital) {
                    int16_t left_trigger_val = get_trigger_axis_value(slot, true);
                    int16_t right_trigger_val = get_trigger_axis_value(slot, false);

                    if (left_trigger_val != ctx->last_lt) {
                        new_ev.type = EV_ABS;
                        new_ev.code = ABS_Z;
                        new_ev.value = left_trigger_val;
                        if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                            syslog(LOG_WARNING, "NSW: Failed to send L2 axis");
                        sent = true;
                        ctx->last_lt = left_trigger_val;
                    }
                    if (right_trigger_val != ctx->last_rt) {
                        new_ev.type = EV_ABS;
                        new_ev.code = ABS_RZ;
                        new_ev.value = right_trigger_val;
                        if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                            syslog(LOG_WARNING, "NSW: Failed to send R2 axis");
                        sent = true;
                        ctx->last_rt = right_trigger_val;
                    }
                } else {
                    // Digital mode: send BTN_TL2/BTN_TR2 buttons, do not send axes
                    // slot->L2 and slot->R2 are already set by keys_apply_map
                    if (slot->L2 != ctx->last_l2) {
                        new_ev.type = EV_KEY;
                        new_ev.code = BTN_TL2;
                        new_ev.value = slot->L2;
                        if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                            syslog(LOG_WARNING, "NSW: Failed to send digital L2 button");
                        sent = true;
                        ctx->last_l2 = slot->L2;
                        // Digital log rate-limited (1 per second)
                        log_ratelimit_time(LOG_CAT_NSW, 1000000, LOG_DEBUG, "NSW: Digital L2=%d", slot->L2);
                    }
                    if (slot->R2 != ctx->last_r2) {
                        new_ev.type = EV_KEY;
                        new_ev.code = BTN_TR2;
                        new_ev.value = slot->R2;
                        if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                            syslog(LOG_WARNING, "NSW: Failed to send digital R2 button");
                        sent = true;
                        ctx->last_r2 = slot->R2;
                        log_ratelimit_time(LOG_CAT_NSW, 1000000, LOG_DEBUG, "NSW: Digital R2=%d", slot->R2);
                    }
                }
                
                // D-Pad
                if (slot->HATX != ctx->last_hatx) {
                    new_ev.type = EV_ABS; new_ev.code = ABS_HAT0X; new_ev.value = slot->HATX;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send HATX");
                    sent = true;
                    ctx->last_hatx = slot->HATX;
                }
                if (slot->HATY != ctx->last_haty) {
                    new_ev.type = EV_ABS; new_ev.code = ABS_HAT0Y; new_ev.value = slot->HATY;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send HATY");
                    sent = true;
                    ctx->last_haty = slot->HATY;
                }
                
                if (sent) {
                    new_ev.type = EV_SYN; new_ev.code = SYN_REPORT; new_ev.value = 0;
                    if (safe_write(ufd, &new_ev, sizeof(new_ev)) != sizeof(new_ev))
                        syslog(LOG_WARNING, "NSW: Failed to send SYN_REPORT");
                }
            }
            
            // ===== UHID =====
            if (use_uhid && uhid_fd >= 0) {
                uint8_t uhid_report[64];
                size_t report_size = uhid_build_input_report(slot, uhid_report, sizeof(uhid_report));
                if (report_size > 0) {
                    uhid_send_input(uhid_fd, uhid_report, report_size);
                }
            }
            
            ctx->last_uinput_time = now;
        }
    }
    
    return count;
}

/**
 * nsw_send_rumble - Sends rumble command via Force Feedback
 *
 * SHM VALIDATION: rumble_gain is clamped to 0-100.
 */
void nsw_send_rumble(int fd, controller_t *slot, uint16_t freq_left, uint16_t freq_right)
{
    (void)fd;
    (void)freq_left;
    (void)freq_right;
    
    nsw_context_t *ctx = get_context(slot);
    if (!ctx || !ctx->initialized || !ctx->is_active || ctx->event_fd < 0) return;
    if (!ctx->connected) return;
    
    if (!atomic_load(&slot->rumble_active)) {
        if (ctx->effect_id >= 0) {
            struct input_event stop_ev;
            memset(&stop_ev, 0, sizeof(stop_ev));
            stop_ev.type = EV_FF;
            stop_ev.code = ctx->effect_id;
            stop_ev.value = 0;
            if (safe_write(ctx->event_fd, &stop_ev, sizeof(stop_ev)) != sizeof(stop_ev))
                syslog(LOG_WARNING, "NSW: Failed to stop rumble");
            ioctl(ctx->event_fd, EVIOCRMFF, ctx->effect_id);
            ctx->effect_id = -1;
            ctx->last_strong = 0;
            ctx->last_weak = 0;
            if (should_log_rumble(ctx)) {
                syslog(LOG_DEBUG, "NSW: Rumble disabled - forcing stop on slot %d", 
                       ctx->slot_index);
            }
        }
        return;
    }
    
    struct pollfd pfd = { .fd = ctx->event_fd, .events = POLLOUT };
    int poll_ret = poll(&pfd, 1, 0);
    if (poll_ret < 0 || (pfd.revents & (POLLHUP | POLLERR))) {
        ctx->connected = false;
        return;
    }
    
    uint8_t rumble_strong, rumble_weak;
    uint8_t gain;
    
    // Atomic read of rumble fields (shared with UI and effects)
    rumble_strong = atomic_load(&slot->rumble_strong);
    rumble_weak = atomic_load(&slot->rumble_weak);
    gain = atomic_load(&slot->rumble_gain);
    
    // VALIDATION: ensure gain is within 0-100
    gain = clamp_u8(gain, 0, 100, 100);
    
    uint8_t target_strong = (uint16_t)rumble_strong * gain / 100;
    uint8_t target_weak   = (uint16_t)rumble_weak * gain / 100;
    
    // Periodic log of rumble state (already rate-limited by RUMBLE_LOG_RATE counter)
    if (++rumble_log_counter % RUMBLE_LOG_RATE == 0) {
        log_ratelimit_time(LOG_CAT_RUMBLE, 1000000, LOG_DEBUG,
                           "NSW_RUMBLE: raw(S=%d,W=%d) gain=%d -> target(S=%d,W=%d) effect_id=%d",
                           rumble_strong, rumble_weak, gain, target_strong, target_weak, ctx->effect_id);
    }
    
    struct timeval now;
    gettimeofday(&now, NULL);
    
    if (target_strong == ctx->last_strong && target_weak == ctx->last_weak) {
        ctx->last_rumble_time = now;
        return;
    }
    
    if (target_strong == 0 && target_weak == 0) {
        if (ctx->effect_id == -1) {
            ctx->last_strong = 0;
            ctx->last_weak = 0;
            ctx->last_rumble_time = now;
            return;
        }
        struct input_event stop_ev;
        memset(&stop_ev, 0, sizeof(stop_ev));
        stop_ev.type = EV_FF;
        stop_ev.code = ctx->effect_id;
        stop_ev.value = 0;
        if (safe_write(ctx->event_fd, &stop_ev, sizeof(stop_ev)) == sizeof(stop_ev)) {
            ioctl(ctx->event_fd, EVIOCRMFF, ctx->effect_id);
            ctx->effect_id = -1;
            ctx->last_strong = 0;
            ctx->last_weak = 0;
            ctx->last_rumble_time = now;
            if (should_log_rumble(ctx)) {
                syslog(LOG_DEBUG, "NSW: Rumble STOPPED on slot %d", ctx->slot_index);
            }
        }
        return;
    }
    
    long elapsed_us = (now.tv_sec - ctx->last_rumble_time.tv_sec) * 1000000L +
                      (now.tv_usec - ctx->last_rumble_time.tv_usec);
    if (elapsed_us < NSW_RUMBLE_RATE_LIMIT_US) {
        ctx->last_strong = target_strong;
        ctx->last_weak = target_weak;
        return;
    }
    
    uint16_t strong_mag = (uint16_t)target_strong * 257;
    uint16_t weak_mag = (uint16_t)target_weak * 257;
    
    if (ctx->effect_id >= 0) {
        struct input_event stop_ev;
        memset(&stop_ev, 0, sizeof(stop_ev));
        stop_ev.type = EV_FF;
        stop_ev.code = ctx->effect_id;
        stop_ev.value = 0;
        if (safe_write(ctx->event_fd, &stop_ev, sizeof(stop_ev)) != sizeof(stop_ev))
            syslog(LOG_WARNING, "NSW: Failed to stop effect before recreating");
        ioctl(ctx->event_fd, EVIOCRMFF, ctx->effect_id);
        ctx->effect_id = -1;
        usleep(1000);
    }
    
    struct ff_effect effect;
    memset(&effect, 0, sizeof(effect));
    effect.type = FF_RUMBLE;
    effect.id = -1;
    effect.u.rumble.strong_magnitude = strong_mag;
    effect.u.rumble.weak_magnitude = weak_mag;
    effect.replay.length = 0;
    effect.replay.delay = 0;
    
    if (ioctl(ctx->event_fd, EVIOCSFF, &effect) < 0) {
        if (errno != EAGAIN && errno != EBUSY) {
            syslog(LOG_ERR, "NSW: Rumble upload failed: %s", strerror(errno));
        }
        return;
    }
    
    if (effect.id >= 0) {
        ctx->effect_id = effect.id;
        struct input_event play_ev;
        memset(&play_ev, 0, sizeof(play_ev));
        play_ev.type = EV_FF;
        play_ev.code = effect.id;
        play_ev.value = 1;
        if (safe_write(ctx->event_fd, &play_ev, sizeof(play_ev)) == sizeof(play_ev)) {
            ctx->last_strong = target_strong;
            ctx->last_weak = target_weak;
            ctx->last_rumble_time = now;
            if (should_log_rumble(ctx)) {
                syslog(LOG_DEBUG, "NSW: NEW rumble (S=%d, W=%d, id=%d)", 
                       target_strong, target_weak, effect.id);
            }
        } else {
            syslog(LOG_WARNING, "NSW: Failed to start new rumble effect");
        }
    }
}

/**
 * nsw_set_grab - Exclusive access to the physical pad (Switch Pro and generic pads)
 *
 * While emulation is active the virtual pad replaces the physical one, so the
 * physical device must be hidden from games to avoid double inputs.
 */
void nsw_set_grab(controller_t *slot, bool grab)
{
    nsw_context_t *ctx = get_context(slot);
    if (!ctx || !ctx->initialized || ctx->event_fd < 0) return;
    if (ctx->grabbed == grab) return;
    if (ioctl(ctx->event_fd, EVIOCGRAB, grab ? 1 : 0) == 0) {
        ctx->grabbed = grab;
        syslog(LOG_INFO, "NSW: Slot %d %s physical device", ctx->slot_index, grab ? "grabbed" : "released");
    } else {
        syslog(LOG_WARNING, "GENERIC: EVIOCGRAB failed: %s", strerror(errno));
    }
}

/**
 * nsw_dup_event_fd - Duplicate of the event fd for the worker's poll loop
 */
int nsw_dup_event_fd(controller_t *slot)
{
    nsw_context_t *ctx = get_context(slot);
    if (!ctx || !ctx->initialized || ctx->event_fd < 0) return -1;
    return fcntl(ctx->event_fd, F_DUPFD_CLOEXEC, 0);
}

bool nsw_monitor(controller_t *slot, int fd)
{
    (void)fd;
    nsw_context_t *ctx = get_context(slot);
    if (!ctx || !ctx->initialized || !ctx->is_active) return true;
    if (ctx->generic) padmap_poll(ctx, slot);
    if (nsw_check_inotify(ctx)) {
        if (ctx->connected) {
            syslog(LOG_WARNING, "NSW: Slot %d - Device removed (inotify)", ctx->slot_index);
            ctx->connected = false;
        }
        return false;
    }
    return ctx->connected;
}

void nsw_cleanup(controller_t *slot)
{
    nsw_context_t *ctx = get_context(slot);
    if (!ctx || !ctx->initialized) return;
    syslog(LOG_INFO, "NSW: Slot %d finalizing", ctx->slot_index);
    ctx->is_active = false;
    if (ctx->grabbed && ctx->event_fd >= 0) {
        ioctl(ctx->event_fd, EVIOCGRAB, 0);
        ctx->grabbed = false;
    }
    if (ctx->effect_id >= 0) {
        struct input_event stop_ev;
        memset(&stop_ev, 0, sizeof(stop_ev));
        stop_ev.type = EV_FF;
        stop_ev.code = ctx->effect_id;
        stop_ev.value = 0;
        if (safe_write(ctx->event_fd, &stop_ev, sizeof(stop_ev)) != sizeof(stop_ev))
            syslog(LOG_WARNING, "NSW: Failed to stop rumble during cleanup");
        ioctl(ctx->event_fd, EVIOCRMFF, ctx->effect_id);
        ctx->effect_id = -1;
    }
    if (ctx->inotify_fd >= 0) {
        if (ctx->inotify_wd >= 0) inotify_rm_watch(ctx->inotify_fd, ctx->inotify_wd);
        close(ctx->inotify_fd);
        ctx->inotify_fd = -1;
    }
    if (ctx->event_fd >= 0) {
        close(ctx->event_fd);
        ctx->event_fd = -1;
    }
    ctx->initialized = false;
    ctx->connected = false;
    syslog(LOG_INFO, "NSW: Slot %d cleaned up", ctx->slot_index);
}
