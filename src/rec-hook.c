/*
 * libavin_mods.so - loaded into DJI's glasses service by wtfos-modloader.
 *
 * The service starts and stops a recording by writing a 16 byte command to the RTOS.
 * When that arrives the RTOS looks at AVIN_RUNNING: 1 records AV-in, 0 records the
 * (absent) digital feed, which gives an empty file. avin-guard keeps the byte at 0,
 * so raise it just for these two commands.
 *
 * Unless avin-guard is alive and holds LOCK_FILE this is a plain write().
 */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "avin-mods.h"

#define CMD_DEVICE "/dev/dmi_media_control"
#define CMD_MAGIC  0x6169646du
#define CMD_START  102
#define CMD_STOP   103

static ssize_t raw_write(int fd, const void *buf, size_t len)
{
    return syscall(__NR_write, fd, buf, len);
}

static int is_command_device(int fd)
{
    char link[32] = "/proc/self/fd/", target[sizeof CMD_DEVICE + 1], digits[12];
    int i = 0, n = (int)strlen(link);
    ssize_t len;

    if (fd < 0) return 0;
    do digits[i++] = (char)('0' + fd % 10); while (fd /= 10);
    while (i) link[n++] = digits[--i];
    link[n] = 0;
    len = readlink(link, target, sizeof target);
    return len == (ssize_t)sizeof CMD_DEVICE - 1 && !memcmp(target, CMD_DEVICE, (size_t)len);
}

static int detection_is_frozen(void)
{
    int fd = open(LOCK_FILE, O_RDONLY | O_CLOEXEC), frozen;
    if (fd < 0) return 0;
    frozen = flock(fd, LOCK_SH | LOCK_NB) < 0 && errno == EWOULDBLOCK;
    close(fd);
    return frozen;
}

static volatile uint8_t *map_status(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    void *p;
    if (fd < 0) return NULL;
    p = mmap64(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off64_t)(SHARED_STATUS & ~4095u));
    close(fd);
    return p == MAP_FAILED ? NULL : (volatile uint8_t *)p;
}

__attribute__((visibility("default")))
ssize_t write(int fd, const void *buf, size_t len)
{
    uint32_t cmd[2];
    volatile uint8_t *page, *running;
    ssize_t ret;
    int err;

    if (len != 16 || !buf) return raw_write(fd, buf, len);
    memcpy(cmd, buf, sizeof cmd);
    if (cmd[0] != CMD_MAGIC || (cmd[1] != CMD_START && cmd[1] != CMD_STOP) ||
        !is_command_device(fd) || !detection_is_frozen() || !(page = map_status()))
        return raw_write(fd, buf, len);

    running = page + (SHARED_STATUS & 4095) + AVIN_RUNNING;
    if (*running) { /* already up: nothing to do, and not ours to lower */
        munmap((void *)page, 4096);
        return raw_write(fd, buf, len);
    }
    *running = 1;
    ret = raw_write(fd, buf, len);
    err = errno;
    usleep(PULSE_US);
    *running = 0;
    munmap((void *)page, 4096);
    errno = err;
    return ret;
}
