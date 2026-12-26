#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>

typedef FILE *(*fopen_fn)(const char *, const char *);
typedef int (*statvfs_fn)(const char *, struct statvfs *);
static fopen_fn real_fopen;
static statvfs_fn real_statvfs;
static const char *mounts_file;
static const char *stats_file;

static void init_real(void) {
    if (!real_fopen) real_fopen = (fopen_fn)dlsym(RTLD_NEXT, "fopen");
    if (!real_statvfs) real_statvfs = (statvfs_fn)dlsym(RTLD_NEXT, "statvfs");
    mounts_file = getenv("RT_STORAGE_MOUNTS_FILE");
    stats_file = getenv("RT_STORAGE_STATVFS_FILE");
}

FILE *fopen(const char *path, const char *mode) {
    init_real();
    if (mounts_file && strcmp(path, "/proc/mounts") == 0) return real_fopen(mounts_file, mode);
    return real_fopen(path, mode);
}

#ifdef __GLIBC__
FILE *fopen64(const char *path, const char *mode) {
    fopen_fn real_fopen64 = (fopen_fn)dlsym(RTLD_NEXT, "fopen64");
    const char *fixture = getenv("RT_STORAGE_MOUNTS_FILE");
    return real_fopen64(fixture && strcmp(path, "/proc/mounts") == 0 ? fixture : path, mode);
}
#endif

int statvfs(const char *path, struct statvfs *buf) {
    init_real();
    if (!stats_file || !buf) return real_statvfs(path, buf);
    FILE *f = real_fopen(stats_file, "r");
    if (!f) return real_statvfs(path, buf);
    char line[8192];
    int rc = -1;
    while (fgets(line, sizeof(line), f) != NULL) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        char *save = NULL;
        char *mount = strtok_r(line, "\t", &save);
        char *blocks_s = strtok_r(NULL, "\t", &save);
        char *bavail_s = strtok_r(NULL, "\t", &save);
        char *bfree_s = strtok_r(NULL, "\t", &save);
        char *frsize_s = strtok_r(NULL, "\t", &save);
        char *bsize_s = strtok_r(NULL, "\t", &save);
        char *flags_s = strtok_r(NULL, "\t", &save);
        if (!mount || !blocks_s || !bavail_s || !bfree_s || !frsize_s || !bsize_s || !flags_s || strcmp(mount, path) != 0)
            continue;
        memset(buf, 0, sizeof(*buf));
        buf->f_blocks = strtoull(blocks_s, NULL, 10);
        buf->f_bavail = strtoull(bavail_s, NULL, 10);
        buf->f_bfree = strtoull(bfree_s, NULL, 10);
        buf->f_frsize = strtoull(frsize_s, NULL, 10);
        buf->f_bsize = strtoull(bsize_s, NULL, 10);
        buf->f_flag = strtoull(flags_s, NULL, 10);
        rc = 0;
        break;
    }
    fclose(f);
    if (rc != 0) errno = ENOENT;
    return rc;
}
