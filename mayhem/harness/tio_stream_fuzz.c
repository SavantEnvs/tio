/*
 * File-input (AFL) harness for the bytes a serial peer sends to tio: the device -> stdout path of
 * tty_connect() (output modes, hexN formatting, timestamps, input character mapping, log writing
 * with ANSI-escape stripping).
 *
 * tio's own main() runs unchanged (main.c is compiled with -Dmain=tio_main). The harness gives it a
 * real pseudo-terminal as the serial device and another one as stdin (so tio runs in its normal
 * interactive mode; nothing is ever typed), and `tio --no-reconnect <device pty>` with an option set
 * picked by the first input byte. A writer thread waits until tio has put the device into raw mode
 * (tty_connect flushes the device before that, so earlier bytes would be lost), writes the rest of the
 * input to the pty master, waits until tio has read all of it, then hangs up the master: tio's read
 * fails, tty_connect returns and tio exits. No timers are involved; every wait is on tio's progress.
 *
 * Option byte (input[0]):
 *   bits 0-1  output mode: normal, hex, hex16, hex8
 *   bit  2    --timestamp (format from bit 6: 24hour / iso8601)
 *   bit  3    -m INLCRNL,ICRNL,IGNCR,IFFESCC
 *   bit  4    --log --log-strip into the scratch dir
 *   bit  5    -m ICRCRNL,INLCR,IMSB2LSB (added to bit 3's set when both are set)
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <ftw.h>
#include <pthread.h>
#include <pty.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

int tio_main(int argc, char *argv[]);

static char scratch[4096];
static int dev_master = -1, dev_slave = -1;
static const unsigned char *payload;
static size_t payload_len;

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
    (void)sb; (void)flag; (void)ftw;
    return remove(path);
}

static void scratch_cleanup(void)
{
    if (scratch[0] != '\0')
    {
        nftw(scratch, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
}

static void *writer(void *arg)
{
    (void)arg;
    struct termios t;

    /* tio clears c_lflag (raw mode) right after flushing the device in tty_connect(). */
    for (;;)
    {
        if (tcgetattr(dev_slave, &t) == 0 && t.c_lflag == 0)
        {
            break;
        }
        sched_yield();
    }

    size_t off = 0;
    while (off < payload_len)
    {
        ssize_t n = write(dev_master, payload + off, payload_len - off);
        if (n < 0)
        {
            if (errno == EINTR || errno == EAGAIN)
            {
                sched_yield();
                continue;
            }
            break;
        }
        off += (size_t)n;
    }

    /* Wait until tio has consumed every byte, then hang up the "device". */
    int pending = 0;
    for (int quiet = 0; quiet < 64;)
    {
        if (ioctl(dev_slave, FIONREAD, &pending) != 0)
        {
            break;
        }
        quiet = pending == 0 ? quiet + 1 : 0;
        sched_yield();
    }
    close(dev_master);
    return NULL;
}

int main(int argc, char *argv[])
{
    if (argc != 2)
    {
        fprintf(stderr, "usage: %s <input-file>\n", argv[0]);
        return 2;
    }

    FILE *f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        perror(argv[1]);
        return 2;
    }
    size_t cap = 4096, len = 0, r;
    unsigned char *data = malloc(cap);
    while ((r = fread(data + len, 1, cap - len, f)) > 0)
    {
        len += r;
        if (len == cap)
        {
            cap *= 2;
            data = realloc(data, cap);
        }
    }
    fclose(f);
    if (len == 0)
    {
        return 0;
    }
    unsigned char sel = data[0];
    payload = data + 1;
    payload_len = len - 1;

    const char *tmp = getenv("TMPDIR");
    snprintf(scratch, sizeof(scratch), "%s/tio-fuzz-XXXXXX", (tmp && *tmp) ? tmp : "/tmp");
    if (mkdtemp(scratch) == NULL)
    {
        perror("mkdtemp");
        return 2;
    }
    atexit(scratch_cleanup);
    /* No config file may be read; no colour or terminal-dependent output. */
    setenv("XDG_CONFIG_HOME", scratch, 1);
    setenv("HOME", scratch, 1);
    unsetenv("NO_COLOR");
    unsetenv("TERM");

    static char dev_path[256];
    int in_master, in_slave;
    if (openpty(&dev_master, &dev_slave, dev_path, NULL, NULL) != 0 ||
        openpty(&in_master, &in_slave, NULL, NULL, NULL) != 0)
    {
        perror("openpty");
        return 2;
    }
    if (dup2(in_slave, STDIN_FILENO) < 0)
    {
        perror("dup2");
        return 2;
    }

    static const char *out_modes[] = { "normal", "hex", "hex16", "hex8" };
    static char log_path[4200];
    snprintf(log_path, sizeof(log_path), "%s/tio.log", scratch);

    static char *targv[32];
    int targc = 0;
    targv[targc++] = "tio";
    targv[targc++] = "--no-reconnect";
    targv[targc++] = "--output-mode";
    targv[targc++] = (char *)out_modes[sel & 3];
    if (sel & 4)
    {
        targv[targc++] = "--timestamp";
        targv[targc++] = "--timestamp-format";
        targv[targc++] = (sel & 0x40) ? "iso8601" : "24hour";
    }
    if (sel & 8)
    {
        targv[targc++] = "-m";
        targv[targc++] = (sel & 0x20) ? "INLCRNL,ICRNL,IGNCR,IFFESCC,ICRCRNL,INLCR,IMSB2LSB" : "INLCRNL,ICRNL,IGNCR,IFFESCC";
    }
    else if (sel & 0x20)
    {
        targv[targc++] = "-m";
        targv[targc++] = "ICRCRNL,INLCR,IMSB2LSB";
    }
    if (sel & 0x10)
    {
        targv[targc++] = "--log";
        targv[targc++] = "--log-strip";
        targv[targc++] = "--log-file";
        targv[targc++] = log_path;
    }
    targv[targc++] = dev_path;
    targv[targc] = NULL;

    pthread_t th;
    if (pthread_create(&th, NULL, writer, NULL) != 0)
    {
        perror("pthread_create");
        return 2;
    }

    return tio_main(targc, targv);
}
