/*
 * avin-guard - keeps the DJI Goggles AV-in (ADV7280 analog decoder) stable.
 *
 * Background (DJI firmware 10.00.16.84, "wm150" mode), see docs/INTERNALS.md:
 *
 *  - AV-in is run by the RTOS core, not by Linux. Its ThreadGNDAvInDetectApp
 *    polls the decoder every 100ms. A single unlocked poll makes it rewrite the
 *    decoder's video standard, and a weak signal misread as another standard for
 *    400ms makes it tear down and restart the whole pipeline (black screen / DJI
 *    logo for several seconds).
 *  - That thread only runs while the shared byte AVIN_RUNNING is 1. Clearing it
 *    freezes the thread and leaves the video pipeline itself running.
 *  - The same byte decides if, and what, the DVR records. The service refuses to
 *    record while it is 0, so we make the service see "1". The RTOS looks at it when
 *    the record command arrives; libavin_mods.so (rec-hook.c) takes care of that.
 *
 * Everything here only touches RAM: a reboot restores stock behaviour. Nothing is
 * written unless the bytes already there match what we expect.
 */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "avin-mods.h"

#define REG_TABLE     0x1020f428u /* RTOS: ADV7280 stream-on register table   */
/*
 * RTOS: AV-in pipeline is up. This is cached memory of the other core: changes show
 * up here late, sometimes after AVIN_RUNNING (uncached) has already changed.
 */
#define AVIN_ENABLED  0x10e2af14u

#define SERVICE       "dji_gls_wm150_original"

#define POLL_US       5000    /* while waiting to freeze: must beat a 100ms poll */
#define IDLE_US       20000   /* otherwise                                       */
#define ENABLED_LAG_MS 10000  /* AVIN_ENABLED must have caught up by then         */
#define PULSE_MAX_MS  150     /* the hook raises the byte for PULSE_US, allow it */
#define SERVICE_MS    2000    /* how often to look for a (restarted) service     */

/* telling 50Hz from 60Hz mode, see time_to_freeze() */
#define SWITCH_MS     3000    /* a drop shorter than this is DJI switching mode  */
#define SETTLE_MS     3000    /* 50Hz mode has been stable for this long         */
#define PAL_GIVE_UP_MS 20000  /* no PAL camera showed up, keep the 60Hz mode     */

enum mode { MODE_AUTO, MODE_NTSC, MODE_PAL };

struct reg { uint32_t map, addr, value; };

#define MAIN 0x21
/* The stock table, up to and including the entries we replace. */
static const struct reg stock[] = {
    {MAIN, 0x0f, 0x00}, {MAIN, 0x00, 0x00}, {MAIN, 0x0e, 0x80}, {MAIN, 0x9c, 0x00},
    {MAIN, 0x9c, 0xff}, {MAIN, 0x0e, 0x00}, {MAIN, 0x03, 0x4e}, {MAIN, 0x04, 0x57},
    {MAIN, 0x13, 0x00}, {MAIN, 0x17, 0x41}, {MAIN, 0x1d, 0xc0}, {MAIN, 0x52, 0xcd},
    {MAIN, 0x80, 0x51}, {MAIN, 0x81, 0x51}, {MAIN, 0x82, 0x68}, {MAIN, 0xfd, 0x84},
};
#define STOCK_LEN   (sizeof(stock) / sizeof(stock[0]))
/*
 * The table cannot grow: other live RTOS data starts two entries after its end.
 * DJI writes these four registers with the same values right before the table is
 * applied, so the entries are redundant and can carry our settings instead.
 */
#define FIRST_SLOT  11
#define SLOTS       4

static volatile sig_atomic_t stop;
static void on_signal(int s) { (void)s; stop = 1; }

static void say(const char *fmt, ...)
{
    va_list ap;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    printf("[avin-mods] %ld.%03ld ", (long)t.tv_sec, t.tv_nsec / 1000000);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static volatile void *map_phys(uint32_t addr)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    void *p;
    if (fd < 0) return NULL;
    p = mmap64(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off64_t)(addr & ~4095u));
    close(fd);
    return p == MAP_FAILED ? NULL : (volatile uint8_t *)p + (addr & 4095);
}

/* ---- decoder registers ------------------------------------------------- */

static int same(const volatile struct reg *a, const struct reg *b)
{
    return a->map == b->map && a->addr == b->addr && a->value == b->value;
}

static int patch_table(enum mode mode, int standard, int free_run_off)
{
    volatile struct reg *t = map_phys(REG_TABLE);
    struct reg want[SLOTS];
    size_t i, n = 0;

    if (!t) { say("cannot map the decoder table: %s", strerror(errno)); return -1; }

    for (i = 0; i < STOCK_LEN; i++) {
        int slot = i >= FIRST_SLOT && i < FIRST_SLOT + SLOTS;
        /* a slot may already hold our own value if the service was restarted */
        if (!same(&t[i], &stock[i]) && !(slot && t[i].map == MAIN && t[i].addr < 0x52)) {
            say("decoder table does not match this firmware (entry %u), leaving it alone", (unsigned)i);
            return -1;
        }
    }

    if (standard >= 0) {
        want[n++] = (struct reg){MAIN, 0x07, 0x00};              /* autodetection off */
        want[n++] = (struct reg){MAIN, 0x02, (uint32_t)standard};/* video standard    */
    } else if (mode == MODE_PAL) {
        /* DJI's thread has to see the camera's standard to switch to 50Hz. Let it
           choose between PAL and NTSC only, not the 6 others noise can look like. */
        want[n++] = (struct reg){MAIN, 0x07, 0x03};
    }
    if (free_run_off) want[n++] = (struct reg){MAIN, 0x0c, 0x00}; /* snow, not blue  */
    /*
     * Lock count. DJI's thread checks the lock once, ~0.5s after stream-on, before
     * it can be frozen. If it sees a lock it turns autodetection back on; if not it
     * forces NTSC. So for NTSC report a lock only after 100000 lines (~6s).
     * Blue-screen mode follows the same lock, so there it must stay at the default.
     */
    if (mode == MODE_NTSC && free_run_off) want[n++] = (struct reg){MAIN, 0x51, 0x3f};
    while (n < SLOTS) { want[n] = stock[FIRST_SLOT + n]; n++; }

    for (i = 0; i < SLOTS; i++) {
        volatile struct reg *e = &t[FIRST_SLOT + i];
        e->value = want[i].value;
        e->addr = want[i].addr;
        e->map = want[i].map;
        say("decoder table[%u] = reg 0x%02x <- 0x%02x", (unsigned)(FIRST_SLOT + i),
            (unsigned)want[i].addr, (unsigned)want[i].value);
    }
    return 0;
}

/* ---- recording --------------------------------------------------------- */

/*
 * gs_lv_transcode_record(), reading AVIN_RUNNING from shared memory:
 *   movs r1,#0x3b ; mov r0,sl ; bl gs_shram_get8
 * The bl becomes "movs r0,#1 ; nop".
 */
#define GATE_OFF 0xdc7c
static const uint8_t gate_stock[] = {0x3b, 0x21, 0x50, 0x46, 0x2d, 0xf0, 0xfc, 0xfa};
static const uint8_t gate_patch[] = {0x3b, 0x21, 0x50, 0x46, 0x01, 0x20, 0x00, 0xbf};

struct service { int pid; uint32_t base; int hooked; };

static int is_service(int pid)
{
    char path[32], name[sizeof SERVICE + 1] = "";
    int fd;
    ssize_t n;
    snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
    if ((fd = open(path, O_RDONLY)) < 0) return 0;
    n = read(fd, name, sizeof name - 1);
    close(fd);
    return n > 0 && !strcmp(name, SERVICE);
}

static int find_service(struct service *s)
{
    DIR *d;
    struct dirent *e;
    char path[32], line[512];
    FILE *f;

    /* the hook is loaded and the program mapped before it is worth caching */
    if (s->pid && s->base && is_service(s->pid)) return 1;
    memset(s, 0, sizeof *s);
    if (!(d = opendir("/proc"))) return 0;
    while (!s->pid && (e = readdir(d)))
        if (isdigit((unsigned char)e->d_name[0]) && is_service(atoi(e->d_name))) s->pid = atoi(e->d_name);
    closedir(d);
    if (!s->pid) return 0;

    snprintf(path, sizeof path, "/proc/%d/maps", s->pid);
    if (!(f = fopen(path, "r"))) return 0;
    while (fgets(line, sizeof line, f)) {
        unsigned lo, off;
        char perm[8];
        if (strstr(line, HOOK_LIB)) s->hooked = 1;
        if (!s->base && strstr(line, SERVICE) && sscanf(line, "%x-%*x %7s %x", &lo, perm, &off) == 3 &&
            off == 0 && strchr(perm, 'x')) s->base = lo;
    }
    fclose(f);
    return s->base != 0;
}

/*
 * Let the service record although AVIN_RUNNING is 0, or restore its check. Only with
 * the hook loaded: without it the RTOS would be told to record the wrong source.
 * GATE_PROBE changes nothing. Returns 1 if recording works, or can work, while frozen.
 */
enum gate { GATE_PROBE, GATE_CLOSE, GATE_OPEN };

static int record_gate(enum gate want)
{
    static struct service s;
    static int told;
    uint8_t cur[sizeof gate_stock];
    const uint8_t *to = want == GATE_OPEN ? gate_patch : gate_stock;
    char path[32];
    const char *problem = NULL;
    int fd;

    if (!find_service(&s)) return 0; /* not up yet, or being restarted */

    snprintf(path, sizeof path, "/proc/%d/mem", s.pid);
    if ((fd = open(path, O_RDWR)) < 0) return 0;
    if (pread64(fd, cur, sizeof cur, s.base + GATE_OFF) != (ssize_t)sizeof cur ||
        (memcmp(cur, gate_stock, sizeof cur) && memcmp(cur, gate_patch, sizeof cur)))
        problem = "the glasses service does not match this firmware";
    else if (!s.hooked)
        problem = HOOK_LIB " is not loaded in the glasses service";

    if (problem) {
        if (told != s.pid) say("%s, cannot record while detection is frozen", problem);
        told = s.pid;
    }
    if ((!problem && want == GATE_OPEN) || (want == GATE_CLOSE && !memcmp(cur, gate_patch, sizeof cur))) {
        if (memcmp(cur, to, sizeof cur)) {
            if (pwrite64(fd, to + 4, 4, s.base + GATE_OFF + 4) == 4)
                say("recording %s in service %d", want == GATE_OPEN ? "enabled" : "check restored", s.pid);
            else {
                say("cannot patch the service: %s", strerror(errno));
                problem = "";
            }
        }
    }
    close(fd);
    return !problem;
}

/* ---- main loop --------------------------------------------------------- */

/*
 * The pipeline starts in 60Hz mode; DJI's thread switches mode by restarting it. Once
 * frozen it stays in whatever mode it is in, so that has to be the right one.
 *
 * NTSC: freeze right away. Recording worked in this mode before this daemon existed,
 *       so if freezing would break it, don't.
 * PAL:  wait for DJI's thread to see a PAL camera and switch, then for that to settle.
 *       Without one, freeze after PAL_GIVE_UP_MS, as older versions of this mod did.
 */
enum rate { RATE_UNKNOWN, RATE_60HZ, RATE_50HZ };

static int time_to_freeze(enum mode mode, int can_record, enum rate rate, long long up_ms)
{
    if (mode == MODE_NTSC) return can_record && rate == RATE_60HZ;
    return up_ms >= (rate == RATE_50HZ ? SETTLE_MS : PAL_GIVE_UP_MS);
}

static int guard(enum mode mode)
{
    volatile uint8_t *enabled = map_phys(AVIN_ENABLED);
    volatile uint8_t *status = map_phys(SHARED_STATUS);
    long long up_at = 0, down_at = 0, service_at = 0;
    int lock = open(LOCK_FILE, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    int was_running = 0, frozen = 0, seen_enabled = 0, can_record = 0, ret = 0;
    enum rate rate = RATE_60HZ;

    if (!enabled || !status) { say("cannot map the AV-in state: %s", strerror(errno)); return 1; }
    if (lock < 0) { say("cannot create %s: %s", LOCK_FILE, strerror(errno)); return 1; }
    if (*enabled) {
        say("AV-in is already on, settings apply once it is turned off and on again");
        was_running = status[AVIN_RUNNING];
        up_at = now_ms();
        if (was_running) rate = RATE_UNKNOWN; /* else it is still starting up */
    }

    while (!stop) {
        long long now = now_ms();
        int running = status[AVIN_RUNNING];

        if (*enabled > 1 || running > 1) {
            say("unexpected AV-in state, this is not a supported firmware");
            ret = 1;
            break;
        }

        if (frozen && *enabled) seen_enabled = 1;
        if (frozen && !*enabled && (seen_enabled || now - up_at > ENABLED_LAG_MS)) {
            say("AV-in stopped");
            flock(lock, LOCK_UN);
            record_gate(GATE_CLOSE);
            frozen = 0;
            down_at = 0;
        }
        if (now >= service_at) { /* the service may be restarted at any time */
            can_record = record_gate(frozen ? GATE_OPEN : GATE_PROBE);
            service_at = now + SERVICE_MS;
        }

        if (running && !was_running) {
            up_at = now;
            if (!frozen) {
                if (!down_at || now - down_at >= SWITCH_MS) rate = RATE_60HZ;
                else if (rate != RATE_UNKNOWN) rate = rate == RATE_60HZ ? RATE_50HZ : RATE_60HZ;
                say("AV-in started (%s)", rate == RATE_60HZ ? "60Hz" : rate == RATE_50HZ ? "50Hz" : "unknown mode");
            }
        }
        if (!running && was_running && !frozen) down_at = now;
        was_running = running;

        if (running && (frozen ? now - up_at > PULSE_MAX_MS
                               : time_to_freeze(mode, can_record, rate, now - up_at))) {
            if (!frozen && flock(lock, LOCK_EX)) say("cannot lock: %s", strerror(errno));
            status[AVIN_RUNNING] = 0;
            was_running = 0;
            say("signal detection frozen%s", frozen ? " again" : "");
            if (!frozen) seen_enabled = 0;
            frozen = 1;
            can_record = record_gate(GATE_OPEN);
        }
        usleep(*enabled && !frozen ? POLL_US : IDLE_US);
    }

    /* hand control back to DJI's code */
    if (frozen && (*enabled || !seen_enabled)) status[AVIN_RUNNING] = 1;
    record_gate(GATE_CLOSE);
    close(lock);
    return ret;
}

int main(int argc, char **argv)
{
    enum mode mode = MODE_AUTO;
    int standard = -1, free_run_off = 0, i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--ntsc")) { mode = MODE_NTSC; standard = 0x50; }
        else if (!strcmp(argv[i], "--pal")) mode = MODE_PAL;
        else if (!strncmp(argv[i], "--standard=", 11)) standard = (int)strtol(argv[i] + 11, NULL, 0) & 0xff;
        else if (!strcmp(argv[i], "--no-free-run")) free_run_off = 1;
        else {
            fprintf(stderr, "usage: avin-guard [--ntsc | --pal] [--standard=0xNN] [--no-free-run]\n");
            return 2;
        }
    }

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    if (patch_table(mode, standard, free_run_off)) return 1;
    if (mode != MODE_AUTO) return guard(mode);
    while (!stop) sleep(1); /* stay "started", so that dinit can restart us on a config change */
    return 0;
}
