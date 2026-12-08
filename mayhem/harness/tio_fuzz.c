/*
 * File-input (AFL) harness for tio's startup path: the same calls main() makes before it touches a
 * tty device -- options_parse() -> config_file_parse() -> options_parse_final() -- and nothing after
 * it (tty_configure/tty_connect would honour the config's `exec`/`script` keys).
 *
 * tio reports every invalid option or config value with exit(EXIT_FAILURE), so this is a
 * one-input-per-process file-input target (Mayhemfile `afl: true`), not a libFuzzer harness.
 *
 *   TIO_FUZZ_CONFIG (tio_config): line 1 of the input is the target name given on the command line
 *     (`tio <target>`); the rest is written to $XDG_CONFIG_HOME/tio/config in a fresh scratch dir.
 *     Reaches the [include] preprocessor, the GKeyFile parse, every per-key option parser and the
 *     `pattern`/%mN device substitution (match_and_replace).
 *   TIO_FUZZ_CLI (tio_cli): the input is split on NUL/newline into argv[1..]; no config file is
 *     visible (HOME and XDG_CONFIG_HOME point at an empty scratch dir), so only the command-line
 *     parsers run. Ends with options_print(), which prints every parsed value.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ftw.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "options.h"
#include "configfile.h"

#define MAX_ARGS 64

static char scratch[4096];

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

static char *read_input(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL)
    {
        perror(path);
        exit(2);
    }
    size_t cap = 4096, n = 0, r;
    char *buf = malloc(cap + 1);
    while ((r = fread(buf + n, 1, cap - n, f)) > 0)
    {
        n += r;
        if (n == cap)
        {
            cap *= 2;
            buf = realloc(buf, cap + 1);
        }
    }
    fclose(f);
    buf[n] = '\0';
    *len = n;
    return buf;
}

static void make_scratch(void)
{
    const char *tmp = getenv("TMPDIR");
    if (tmp == NULL || *tmp == '\0')
    {
        tmp = "/tmp";
    }
    snprintf(scratch, sizeof(scratch), "%s/tio-fuzz-XXXXXX", tmp);
    if (mkdtemp(scratch) == NULL)
    {
        perror("mkdtemp");
        exit(2);
    }
    atexit(scratch_cleanup);

    /* Only the scratch dir may hold a config; the environment's own must never be read. */
    setenv("XDG_CONFIG_HOME", scratch, 1);
    setenv("HOME", scratch, 1);
    unsetenv("NO_COLOR");
    unsetenv("TERM");
}

int main(int argc, char *argv[])
{
    if (argc != 2)
    {
        fprintf(stderr, "usage: %s <input-file>\n", argv[0]);
        return 2;
    }

    size_t len;
    char *data = read_input(argv[1], &len);
    make_scratch();

    static char *targv[MAX_ARGS + 1];
    int targc = 0;
    targv[targc++] = "tio";

#if defined(TIO_FUZZ_CONFIG)
    /* Line 1: the target name; the rest: the config file. */
    char *nl = memchr(data, '\n', len);
    size_t name_len = nl ? (size_t)(nl - data) : len;
    char *target = strndup(data, name_len);
    const char *cfg = nl ? nl + 1 : data + len;
    size_t cfg_len = len - (size_t)(cfg - data);

    static char dir[4200], path[4300];
    snprintf(dir, sizeof(dir), "%s/tio", scratch);
    mkdir(dir, 0700);
    snprintf(path, sizeof(path), "%s/config", dir);
    FILE *f = fopen(path, "wb");
    if (f == NULL || fwrite(cfg, 1, cfg_len, f) != cfg_len || fclose(f) != 0)
    {
        perror(path);
        return 2;
    }
    targv[targc++] = target;
#elif defined(TIO_FUZZ_CLI)
    /* Split on NUL or newline; every piece (including empty ones) is one argument. */
    size_t start = 0;
    for (size_t i = 0; i <= len && targc < MAX_ARGS; i++)
    {
        if (i == len || data[i] == '\0' || data[i] == '\n')
        {
            if (i == len && start == len)
            {
                break;
            }
            targv[targc++] = strndup(data + start, i - start);
            start = i + 1;
        }
    }
#else
#error "define TIO_FUZZ_CONFIG or TIO_FUZZ_CLI"
#endif
    targv[targc] = NULL;

    /* main(): 1st pass, config file, 2nd pass. */
    options_parse(targc, targv);
    if (option.complete_profiles)
    {
        config_file_show_profiles();
        return 0;
    }
    config_file_parse();
    options_parse_final(targc, targv);

    options_print();
    printf("Target: %s\nConfig profile: %s\nConfig device: %s\n", option.target ? option.target : "",
           config.active_group ? config.active_group : "", config.device ? config.device : "");
    return 0;
}
