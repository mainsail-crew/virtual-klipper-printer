// hardware_bridge_hook.c
//
// Compile: make
// Usage:   FAKE_HARDWARE_SOCKET=/tmp/printer_hook.sock LD_PRELOAD=./hardware_bridge_hook.so klipper.elf
//
// Replaces the GPIO and ADC devices of the Linux MCU with printer_simulator. The hook connects to
// the unix socket FAKE_HARDWARE_SOCKET, the server side is printer_hardware/server.py. Every
// message is one line of text:
//   SETQ key value   hook -> simulator: a pin was written, not answered
//   SUB key          hook -> simulator: subscribe to an input
//   VAL key value    simulator -> hook: value of a subscribed input, sent at once and on changes
// Keys are analogN for ADC channels (values 0-4095) and chipN_gpioM for GPIO pins (values 0 or 1).
#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <linux/gpio.h>

#include <sys/mman.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#define MAX_FAKE_FDS 128
#define SOCKET_PATH_ENV "FAKE_HARDWARE_SOCKET"
#define SOCKET_TIMEOUT_MS 100

/*
Bridge overrides syscalls like open, ioctl, pread, access and close to intercept calls to ADC and GPIO devices.
For ADC: when Klipper tries to open /sys/bus/iio/devices/iio:device0/in_voltageN_raw, we return a dummy fd and track it as an ADC channel
For GPIO: when Klipper tries to open /dev/gpiochipN, we return a dummy fd and track it as a GPIO chip. 
Then we handle ioctls to provide chip info, line info, and line handle requests, and we track line handles to simulate GPIO reads/writes.
*/
static int   (*real_open)(const char*, int, ...)   = NULL;
static int   (*real_close)(int)                    = NULL;
static int   (*real_ioctl)(int, unsigned long, ...) = NULL;
static int   (*real_access)(const char*, int)      = NULL;
static ssize_t (*real_pread)(int, void*, size_t, off_t) = NULL;

static void init_real_funcs(void) {
    if (!real_open)   real_open   = dlsym(RTLD_NEXT, "open");
    if (!real_close)  real_close  = dlsym(RTLD_NEXT, "close");
    if (!real_ioctl)  real_ioctl  = dlsym(RTLD_NEXT, "ioctl");
    if (!real_access) real_access = dlsym(RTLD_NEXT, "access");
    if (!real_pread)  real_pread  = dlsym(RTLD_NEXT, "pread");
}


// ─────────────────────────────────────────────────────────
// FD Tracking
// ─────────────────────────────────────────────────────────

typedef enum { FD_NONE, FD_ADC, FD_GPIO_CHIP, FD_GPIO_LINE } FdType;

typedef struct {
    int    fd;
    FdType type;
    int    channel;                      // ADC: Channel Number
    int    chip;                         // GPIO: Chip Number
    int    line_offsets[GPIOHANDLES_MAX]; // GPIO Line: which Pins
    int    num_lines;
} FakeFd;

static FakeFd fake_fds[MAX_FAKE_FDS];

static FakeFd *find_fake_fd(int fd) {
    for (int i = 0; i < MAX_FAKE_FDS; i++)
        if (fake_fds[i].type != FD_NONE && fake_fds[i].fd == fd)
            return &fake_fds[i];
    return NULL;
}

static FakeFd *alloc_fake_fd(int fd, FdType type) {
    for (int i = 0; i < MAX_FAKE_FDS; i++) {
        if (fake_fds[i].type == FD_NONE) {
            memset(&fake_fds[i], 0, sizeof(FakeFd));
            fake_fds[i].fd   = fd;
            fake_fds[i].type = type;
            return &fake_fds[i];
        }
    }
    return NULL;
}

static void free_fake_fd(int fd) {
    FakeFd *f = find_fake_fd(fd);
    if (f) f->type = FD_NONE;
}

// Close on exec: the MCU restarts itself with execv() on FIRMWARE_RESTART.
static int make_dummy_fd(void) {
    return real_open("/dev/null", O_RDONLY | O_CLOEXEC);
}



// ─────────────────────────────────────────────────────────
// Socket Communication
// ─────────────────────────────────────────────────────────

static int hw_debug(void) {
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("FAKE_HW_DEBUG") != NULL;
    return dbg;
}

// Every hook call runs inside the MCU's timer loop. A call that takes a millisecond delays the
// next step; report such outliers so a stall can be told apart from one outside the hook.
#define SLOW_CALL_MS 1.0
static double hw_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void hw_report_slow(const char *what, const char *key, double start_ms) {
    double ms = hw_now_ms() - start_ms;
    if (ms >= SLOW_CALL_MS)
        fprintf(stderr, "[fake_hw] slow %s %s: %.2f ms\n", what, key, ms);
}

// Pin the MCU process in memory. "klipper.elf -r" would do this itself (mlockall together with
// SCHED_FIFO), but it exits on EPERM as user "printer", so scripts/start_mcu.sh only sets the
// priority with chrt. Without mlockall, pages of the idle MCU can be swapped out or reclaimed;
// the page fault on the next step then stalls the MCU for milliseconds and it shuts down with
// "Stepper too far in past". Needs a large enough memlock limit (docker-compose.yml: ulimits).
__attribute__((constructor))
static void hw_lock_memory(void) {
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == 0) {
        fprintf(stderr, "[fake_hw] MCU memory locked (mlockall)\n");
        return;
    }
    fprintf(stderr, "[fake_hw] mlockall failed: %s (raise the memlock ulimit, see docker-compose.yml)\n",
            strerror(errno));
}

// Persistent connection to the Python server: one socket for all requests instead of one
// connection (and one Python thread) per GPIO toggle, which was too slow for step pulses.
static int hw_sock = -1;

// Stop the MCU process when the simulator is out of sync. A restarted simulator has lost all
// positions, directions and heater states, and a dropped write can't be repeated. Klipper reports
// the lost MCU, supervisor starts a new one, and the axes have to be homed again.
__attribute__((noreturn))
static void hw_die(const char *reason) {
    fprintf(stderr, "[fake_hw] %s: stopping the MCU, use FIRMWARE_RESTART and home again\n", reason);
    _exit(1);
}

static int hw_connect(void) {
    if (hw_sock >= 0) return hw_sock;
    const char *socket_path = getenv(SOCKET_PATH_ENV);
    if (!socket_path) return -1;
    // Close on exec, otherwise the server keeps serving the old connection after a FIRMWARE_RESTART
    int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sock < 0) return -1;
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, socket_path, sizeof(addr.sun_path) - 1);
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(sock);
        return -1;
    }
    struct timeval tv = { .tv_sec = 0, .tv_usec = SOCKET_TIMEOUT_MS * 1000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    hw_sock = sock;
    return hw_sock;
}

// Outgoing messages are queued here and sent without ever blocking the MCU. A unix socket
// accounts ~1 KB of kernel memory per small send, so its buffer holds only a few hundred
// step messages; a short stall of the Python server then blocked send() and the MCU
// missed its step times. The queue absorbs such stalls (1 MB = tens of thousands of steps).
static char hw_wbuf[1 << 20];
static size_t hw_wlen = 0;

static void hw_flush(void) {
    int sock = hw_connect();
    if (sock < 0) return;
    size_t off = 0;
    while (off < hw_wlen) {
        ssize_t n = send(sock, hw_wbuf + off, hw_wlen - off, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        hw_die("simulator connection lost");
    }
    memmove(hw_wbuf, hw_wbuf + off, hw_wlen - off);
    hw_wlen -= off;
}

static void hw_send(const char *msg) {
    size_t len = strlen(msg);
    if (hw_wlen + len > sizeof(hw_wbuf)) hw_flush();
    if (hw_wlen + len > sizeof(hw_wbuf)) {
        // Simulator far behind or not running
        hw_die("send queue full");
    }
    memcpy(hw_wbuf + hw_wlen, msg, len);
    hw_wlen += len;
    hw_flush();
}

// Input values (endstops, ADC, sensors) are cached in the hook. The first read of a key
// subscribes to it ("SUB key"); from then on the server pushes "VAL key value" whenever the
// value changes. Reads never wait for Python, so the MCU's step timers are never delayed.
#define MAX_CACHED 64
static struct { char key[32]; int value; } hw_cache[MAX_CACHED];
static int hw_cache_len = 0;
static char hw_rbuf[8192];
static size_t hw_rlen = 0;

static int cache_find(const char *key) {
    for (int i = 0; i < hw_cache_len; i++)
        if (strcmp(hw_cache[i].key, key) == 0) return i;
    return -1;
}

static void cache_store(const char *key, int value) {
    int i = cache_find(key);
    if (i < 0) {
        if (hw_cache_len >= MAX_CACHED) return;
        i = hw_cache_len++;
        snprintf(hw_cache[i].key, sizeof(hw_cache[i].key), "%s", key);
    }
    hw_cache[i].value = value;
}

// Read whatever the server has pushed and update the cache. With wait_ms > 0 block up to that
// long for the first data (only used for the initial subscription of a key).
static void hw_poll(int wait_ms) {
    if (hw_wlen) hw_flush();  // also drain queued messages when nothing new is written
    int sock = hw_connect();
    if (sock < 0) return;
    for (;;) {
        int flags = MSG_DONTWAIT;
        if (wait_ms > 0) {
            struct timeval tv = { .tv_sec = wait_ms / 1000, .tv_usec = (wait_ms % 1000) * 1000 };
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            flags = 0;
        }
        if (hw_rlen >= sizeof(hw_rbuf) - 1) hw_rlen = 0;  // overlong garbage, drop it
        ssize_t r = recv(sock, hw_rbuf + hw_rlen, sizeof(hw_rbuf) - 1 - hw_rlen, flags);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            return;  // nothing (more) to read right now
        if (r <= 0) hw_die("simulator connection lost");
        hw_rlen += (size_t)r;
        size_t start = 0;
        for (size_t i = 0; i < hw_rlen; i++) {
            if (hw_rbuf[i] != '\n') continue;
            hw_rbuf[i] = '\0';
            char key[32];
            int value;
            if (sscanf(hw_rbuf + start, "VAL %31s %d", key, &value) == 2) cache_store(key, value);
            start = i + 1;
        }
        memmove(hw_rbuf, hw_rbuf + start, hw_rlen - start);
        hw_rlen -= start;
        if (wait_ms > 0) return;
    }
}

static int read_value(const char *key) {
    hw_poll(0);
    int i = cache_find(key);
    if (i >= 0) return hw_cache[i].value;
    // First read of this key: subscribe and wait for the initial value. This may block, so it is
    // done when Klipper sets up the pin (see open() and ioctl()) and not in the timer loop.
    char request[64];
    snprintf(request, sizeof(request), "SUB %s\n", key);
    hw_send(request);
    for (int attempt = 0; attempt < 20 && i < 0; attempt++) {
        hw_flush();
        hw_poll(SOCKET_TIMEOUT_MS);
        i = cache_find(key);
    }
    if (i < 0) hw_die("no answer from the simulator");
    return hw_cache[i].value;
}

static void write_value(const char *key, int value) {
    // fire-and-forget: the server does not answer SETQ, the MCU does not wait
    char request[64];
    snprintf(request, sizeof(request), "SETQ %s %d\n", key, value);
    hw_send(request);
    hw_poll(0);  // keep pushed values flowing so the server never blocks on a full socket
}



// ─────────────────────────────────────────────────────────
// open()
// ─────────────────────────────────────────────────────────

int open(const char *path, int flags, ...) {
    init_real_funcs();
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }

    // ADC: /sys/bus/iio/devices/iio:device0/in_voltageN_raw
    if (strstr(path, "in_voltage") && strstr(path, "_raw")) {
        int channel = 0;
        const char *p = strstr(path, "in_voltage");
        if (p) channel = atoi(p + strlen("in_voltage"));

        int fd = make_dummy_fd();
        if (fd < 0) return -1;
        FakeFd *f = alloc_fake_fd(fd, FD_ADC);
        if (!f) { real_close(fd); errno = ENOMEM; return -1; }
        f->channel = channel;
        char key[32];
        snprintf(key, sizeof(key), "analog%d", channel);
        read_value(key);  // subscribe now, later reads must not block
        if (hw_debug()) fprintf(stderr, "[fake_hw] open ADC channel %d -> fd %d\n", channel, fd);
        return fd;
    }

    // GPIO: /dev/gpiochipN
    if (strstr(path, "/dev/gpiochip")) {
        int chip = 0;
        sscanf(path, "/dev/gpiochip%d", &chip);
        int fd = make_dummy_fd();
        if (fd < 0) return -1;
        FakeFd *f = alloc_fake_fd(fd, FD_GPIO_CHIP);
        if (!f) { real_close(fd); errno = ENOMEM; return -1; }
        f->chip = chip;
        if (hw_debug()) fprintf(stderr, "[fake_hw] open gpiochip%d -> fd %d\n", chip, fd);
        return fd;
    }

    return real_open(path, flags, mode);
}

int open64(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }
    return open(path, flags, mode);
}

// ─────────────────────────────────────────────────────────
// access() — Klipper checks if /dev/gpiochipN exists
// ─────────────────────────────────────────────────────────

int access(const char *path, int mode) {
    init_real_funcs();
    if (strstr(path, "/dev/gpiochip")) {
        if (hw_debug()) fprintf(stderr, "[fake_hw] access(%s) -> OK\n", path);
        return 0;
    }
    return real_access(path, mode);
}

// ─────────────────────────────────────────────────────────
// pread() — Read ADC values when Klipper tries to read from the in_voltageN_raw files
// ─────────────────────────────────────────────────────────

ssize_t pread(int fd, void *buf, size_t count, off_t offset) {
    init_real_funcs();
    FakeFd *f = find_fake_fd(fd);
    if (f && f->type == FD_ADC) {
        char key[32];
        snprintf(key, sizeof(key), "analog%d", f->channel);
        double t0 = hw_now_ms();
        int value = read_value(key);
        hw_report_slow("pread", key, t0);

        char tmp[32];
        int len = snprintf(tmp, sizeof(tmp), "%d\n", value);
        if (offset >= len) return 0;
        size_t n = (size_t)(len - offset) < count ? (size_t)(len - offset) : count;
        memcpy(buf, tmp + offset, n);
        if (hw_debug()) fprintf(stderr, "[fake_hw] pread ADC channel %d = %d\n", f->channel, value);
        return (ssize_t)n;
    }
    return real_pread(fd, buf, count, offset);
}

// ─────────────────────────────────────────────────────────
// ioctl() — GPIO v1 ABI (used by Klipper)
// ─────────────────────────────────────────────────────────

int ioctl(int fd, unsigned long request, ...) {
    init_real_funcs();
    va_list args;
    va_start(args, request);
    void *arg = va_arg(args, void*);
    va_end(args);

    FakeFd *f = find_fake_fd(fd);
    if (!f) return real_ioctl(fd, request, arg);

    // ── Chip-Info ────────────────────────────────────────
    if (request == GPIO_GET_CHIPINFO_IOCTL) {
        struct gpiochip_info *info = (struct gpiochip_info *)arg;
        memset(info, 0, sizeof(*info));
        snprintf(info->name,  sizeof(info->name),  "gpiochip%d", f->chip);
        snprintf(info->label, sizeof(info->label), "fake-gpio%d", f->chip);
        info->lines = 64;
        if (hw_debug()) fprintf(stderr, "[fake_hw] ioctl CHIPINFO chip%d\n", f->chip);
        return 0;
    }

    // ── Line-Info ────────────────────────────────────────
    if (request == GPIO_GET_LINEINFO_IOCTL) {
        struct gpioline_info *info = (struct gpioline_info *)arg;
        snprintf(info->name, sizeof(info->name), "gpio%u", info->line_offset);
        info->flags = 0;
        info->consumer[0] = '\0';
        return 0;
    }

    // ── Line handle request → return a new fd for the line ──
    if (request == GPIO_GET_LINEHANDLE_IOCTL) {
        struct gpiohandle_request *req = (struct gpiohandle_request *)arg;
        int line_fd = make_dummy_fd();
        if (line_fd < 0) { errno = ENOMEM; return -1; }
        FakeFd *lf = alloc_fake_fd(line_fd, FD_GPIO_LINE);
        if (!lf) { real_close(line_fd); errno = ENOMEM; return -1; }
        lf->chip      = f->chip;
        lf->num_lines = req->lines;
        for (int i = 0; i < (int)req->lines && i < GPIOHANDLES_MAX; i++)
            lf->line_offsets[i] = req->lineoffsets[i];
        req->fd = line_fd;
        if (hw_debug()) fprintf(stderr, "[fake_hw] ioctl GET_LINEHANDLE lines=%d -> fd %d\n",
                req->lines, line_fd);
        // Klipper sets the initial level of an output only here, not with a separate write
        if (req->flags & GPIOHANDLE_REQUEST_OUTPUT) {
            for (int i = 0; i < lf->num_lines && i < GPIOHANDLES_MAX; i++) {
                char key[32];
                snprintf(key, sizeof(key), "chip%d_gpio%d", lf->chip, lf->line_offsets[i]);
                write_value(key, req->default_values[i]);
            }
        } else {
            // Subscribe to inputs now, later reads must not block
            for (int i = 0; i < lf->num_lines && i < GPIOHANDLES_MAX; i++) {
                char key[32];
                snprintf(key, sizeof(key), "chip%d_gpio%d", lf->chip, lf->line_offsets[i]);
                read_value(key);
            }
        }
        return 0;
    }

    // ── read GPIO ─────────────────────────────────────────
    if (request == GPIOHANDLE_GET_LINE_VALUES_IOCTL) {
        struct gpiohandle_data *data = (struct gpiohandle_data *)arg;
        memset(data, 0, sizeof(*data));
        for (int i = 0; i < f->num_lines && i < GPIOHANDLES_MAX; i++) {
            char key[32];
            snprintf(key, sizeof(key), "chip%d_gpio%d", f->chip, f->line_offsets[i]);
            double t0 = hw_now_ms();
            data->values[i] = read_value(key) ? 1 : 0;
            hw_report_slow("GET", key, t0);
            if (hw_debug()) fprintf(stderr, "[fake_hw] ioctl GET %s = %d\n", key, data->values[i]);
        }
        return 0;
    }

    // ── write GPIO ───────────────────────────────────────
    if (request == GPIOHANDLE_SET_LINE_VALUES_IOCTL) {
        struct gpiohandle_data *data = (struct gpiohandle_data *)arg;
        for (int i = 0; i < f->num_lines && i < GPIOHANDLES_MAX; i++) {
            char key[32];
            snprintf(key, sizeof(key), "chip%d_gpio%d", f->chip, f->line_offsets[i]);
            if (hw_debug()) fprintf(stderr, "[fake_hw] ioctl SET %s = %d\n", key, data->values[i]);
            double t0 = hw_now_ms();
            write_value(key, data->values[i]);
            hw_report_slow("SET", key, t0);
        }
        return 0;
    }

    // Unsupported ioctls on fake fds
    errno = ENOTTY;
    return -1;
}

// ─────────────────────────────────────────────────────────
// close()
// ─────────────────────────────────────────────────────────

int close(int fd) {
    init_real_funcs();
    free_fake_fd(fd);
    return real_close(fd);
}