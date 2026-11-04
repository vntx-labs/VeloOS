#include "vfs.h"
#include <stddef.h>

extern UINTN gop_width;
extern UINTN gop_height;

extern void klog(const char *s);
extern int  poll_keyboard_ascii(void);

extern void* ahci_get_boot_port(void);
extern void* ahci_get_primary_port(void);
extern int read_sata_sector(void *port, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf);
extern int write_sata_sector(void *port, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf);

extern int   nvme_get_device_count(void);
extern void* nvme_get_device(int index);
extern int nvme_read_sector(void *dev, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf);
extern int nvme_write_sector(void *dev, UINT32 start_lba_low, UINT32 start_lba_high, UINT32 sector_count, void *buf);

/* =========================================================================
 * /dev/null, /dev/zero, /dev/full, /dev/random, /dev/urandom
 * ========================================================================= */
static int dev_null_write(vfs_node_t *node, UINT64 off, const void *buf, UINT32 sz) {
    (void)node; (void)off; (void)buf;
    return (int)sz;
}

static int dev_null_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node; (void)off; (void)buf; (void)sz;
    return 0;
}

static int dev_zero_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node; (void)off;
    if (buf && sz) __builtin_memset(buf, 0, sz);
    return (int)sz;
}

static int dev_full_write(vfs_node_t *node, UINT64 off, const void *buf, UINT32 sz) {
    (void)node; (void)off; (void)buf; (void)sz;
    return -1; /* ENOSPC */
}

static int dev_full_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    return dev_zero_read(node, off, buf, sz);
}

static UINT32 g_prng = 0xC0FFEEu;
static int dev_random_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node; (void)off;
    UINT8 *out = (UINT8 *)buf;
    if (!out) return 0;
    for (UINT32 i = 0; i < sz; i++) {
        g_prng = g_prng * 1664525u + 1013904223u;
        out[i] = (UINT8)(g_prng >> 16);
    }
    return (int)sz;
}

/* =========================================================================
 * /dev/console, /dev/tty, /dev/stdin, /dev/stdout, /dev/stderr, /dev/kmsg
 * ========================================================================= */
static int dev_console_write(vfs_node_t *node, UINT64 off, const void *buf, UINT32 sz) {
    (void)node; (void)off;
    if (!buf || sz == 0) return 0;
    const char *s = (const char*)buf;
    char tmp[128];
    UINT32 rem = sz;
    UINT32 pos = 0;
    while (rem > 0) {
        UINT32 chunk = rem < sizeof(tmp) - 1 ? rem : (UINT32)(sizeof(tmp) - 1);
        __builtin_memcpy(tmp, s + pos, chunk);
        tmp[chunk] = '\0';
        klog(tmp);
        pos += chunk;
        rem -= chunk;
    }
    return (int)sz;
}

static int dev_console_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node; (void)off;
    if (!buf || sz == 0) return 0;
    char *out = (char*)buf;
    int ch = poll_keyboard_ascii();
    if (ch > 0) {
        out[0] = (char)ch;
        return 1;
    }
    return 0;
}

static int dev_stdout_write(vfs_node_t *node, UINT64 off, const void *buf, UINT32 sz) {
    (void)node; (void)off;
    if (!buf || sz == 0) return 0;
    dev_console_write(node, off, buf, sz);

    /* Ausgaben an Shell-Pipeline weitergeben */
    char cur[8192];
    int n = vfs_read_file("/tmp/stdout.dat", cur, sizeof(cur) - sz - 1);
    if (n < 0) n = 0;
    if ((size_t)n + sz < sizeof(cur) - 1) {
        __builtin_memcpy(cur + n, buf, sz);
        cur[n + sz] = '\0';
        vfs_write_file("/tmp/stdout.dat", cur, (UINT32)(n + sz));
    }
    return (int)sz;
}

static int dev_kmsg_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *banner = "<6>[VeloOS] Linux VFS & Everything-is-a-file Kernel aktiv.\n";
    int len = 0; while (banner[len]) len++;
    if (off >= (UINT64)len) return 0;
    int to_copy = len - (int)off;
    if (to_copy > (int)sz) to_copy = (int)sz;
    __builtin_memcpy(buf, banner + off, (UINT32)to_copy);
    return to_copy;
}

static int dev_fb0_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    char text[64];
    int len = 0;
    const char *p = "framebuffer ";
    while (*p) text[len++] = *p++;
    UINTN w = gop_width, h = gop_height;
    char num[16]; int np;
    np = 0; if (w == 0) num[np++] = '0'; while (w > 0) { num[np++] = '0' + (char)(w % 10); w /= 10; }
    while (np--) text[len++] = num[np];
    text[len++] = 'x';
    np = 0; if (h == 0) num[np++] = '0'; while (h > 0) { num[np++] = '0' + (char)(h % 10); h /= 10; }
    while (np--) text[len++] = num[np];
    const char *suf = "x32\n"; while (*suf) text[len++] = *suf++;
    text[len] = '\0';
    if (off >= (UINT64)len) return 0;
    int to_copy = len - (int)off;
    if (to_copy > (int)sz) to_copy = (int)sz;
    __builtin_memcpy(buf, text + off, (UINT32)to_copy);
    return to_copy;
}

/* =========================================================================
 * BLOCK-DEVICES: /dev/sda, /dev/sda1, /dev/nvme0n1
 * ========================================================================= */
static int dev_sda_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    void *port = ahci_get_boot_port();
    if (!port) port = ahci_get_primary_port();
    if (!port || !buf || sz == 0) return -1;

    static UINT8 sec_buf[512] __attribute__((aligned(4096)));
    UINT32 bytes_read = 0;
    UINT8 *out = (UINT8*)buf;

    while (bytes_read < sz) {
        UINT64 cur_off = off + bytes_read;
        UINT32 lba = (UINT32)(cur_off / 512);
        UINT32 sec_off = (UINT32)(cur_off % 512);

        if (!read_sata_sector(port, lba, 0, 1, sec_buf)) break;

        UINT32 chunk = 512 - sec_off;
        if (chunk > (sz - bytes_read)) chunk = sz - bytes_read;
        __builtin_memcpy(out + bytes_read, sec_buf + sec_off, chunk);
        bytes_read += chunk;
    }
    return (int)bytes_read;
}

static int dev_sda_write(vfs_node_t *node, UINT64 off, const void *buf, UINT32 sz) {
    (void)node;
    void *port = ahci_get_boot_port();
    if (!port) port = ahci_get_primary_port();
    if (!port || !buf || sz == 0) return -1;

    static UINT8 sec_buf[512] __attribute__((aligned(4096)));
    UINT32 bytes_written = 0;
    const UINT8 *in = (const UINT8*)buf;

    while (bytes_written < sz) {
        UINT64 cur_off = off + bytes_written;
        UINT32 lba = (UINT32)(cur_off / 512);
        UINT32 sec_off = (UINT32)(cur_off % 512);

        UINT32 chunk = 512 - sec_off;
        if (chunk > (sz - bytes_written)) chunk = sz - bytes_written;

        if (sec_off > 0 || chunk < 512) {
            read_sata_sector(port, lba, 0, 1, sec_buf);
        }
        __builtin_memcpy(sec_buf + sec_off, in + bytes_written, chunk);
        if (!write_sata_sector(port, lba, 0, 1, sec_buf)) break;
        bytes_written += chunk;
    }
    return (int)bytes_written;
}

static int dev_sda1_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    return dev_sda_read(node, off + (2048ULL * 512ULL), buf, sz);
}

static int dev_sda1_write(vfs_node_t *node, UINT64 off, const void *buf, UINT32 sz) {
    return dev_sda_write(node, off + (2048ULL * 512ULL), buf, sz);
}

static int dev_nvme_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    if (nvme_get_device_count() <= 0) return -1;
    void *dev = nvme_get_device(0);
    if (!dev || !buf || sz == 0) return -1;

    static UINT8 sec_buf[512] __attribute__((aligned(4096)));
    UINT32 bytes_read = 0;
    UINT8 *out = (UINT8*)buf;

    while (bytes_read < sz) {
        UINT64 cur_off = off + bytes_read;
        UINT32 lba = (UINT32)(cur_off / 512);
        UINT32 sec_off = (UINT32)(cur_off % 512);

        if (!nvme_read_sector(dev, lba, 0, 1, sec_buf)) break;

        UINT32 chunk = 512 - sec_off;
        if (chunk > (sz - bytes_read)) chunk = sz - bytes_read;
        __builtin_memcpy(out + bytes_read, sec_buf + sec_off, chunk);
        bytes_read += chunk;
    }
    return (int)bytes_read;
}

static int dev_nvme_write(vfs_node_t *node, UINT64 off, const void *buf, UINT32 sz) {
    (void)node;
    if (nvme_get_device_count() <= 0) return -1;
    void *dev = nvme_get_device(0);
    if (!dev || !buf || sz == 0) return -1;

    static UINT8 sec_buf[512] __attribute__((aligned(4096)));
    UINT32 bytes_written = 0;
    const UINT8 *in = (const UINT8*)buf;

    while (bytes_written < sz) {
        UINT64 cur_off = off + bytes_written;
        UINT32 lba = (UINT32)(cur_off / 512);
        UINT32 sec_off = (UINT32)(cur_off % 512);

        UINT32 chunk = 512 - sec_off;
        if (chunk > (sz - bytes_written)) chunk = sz - bytes_written;

        if (sec_off > 0 || chunk < 512) {
            nvme_read_sector(dev, lba, 0, 1, sec_buf);
        }
        __builtin_memcpy(sec_buf + sec_off, in + bytes_written, chunk);
        if (!nvme_write_sector(dev, lba, 0, 1, sec_buf)) break;
        bytes_written += chunk;
    }
    return (int)bytes_written;
}

/* =========================================================================
 * VFS OPERATIONS STRUKTUREN
 * ========================================================================= */
static vfs_fs_ops_t g_dev_null_ops    = { .read = dev_null_read,    .write = dev_null_write };
static vfs_fs_ops_t g_dev_zero_ops    = { .read = dev_zero_read,    .write = dev_null_write };
static vfs_fs_ops_t g_dev_full_ops    = { .read = dev_full_read,    .write = dev_full_write };
static vfs_fs_ops_t g_dev_random_ops  = { .read = dev_random_read };
static vfs_fs_ops_t g_dev_console_ops = { .read = dev_console_read, .write = dev_console_write };
static vfs_fs_ops_t g_dev_tty_ops     = { .read = dev_console_read, .write = dev_console_write };
static vfs_fs_ops_t g_dev_stdin_ops   = { .read = dev_console_read };
static vfs_fs_ops_t g_dev_stdout_ops  = { .write = dev_stdout_write };
static vfs_fs_ops_t g_dev_stderr_ops  = { .write = dev_stdout_write };
static vfs_fs_ops_t g_dev_kmsg_ops    = { .read = dev_kmsg_read,    .write = dev_console_write };
static vfs_fs_ops_t g_dev_fb0_ops     = { .read = dev_fb0_read };
static vfs_fs_ops_t g_dev_sda_ops     = { .read = dev_sda_read,     .write = dev_sda_write };
static vfs_fs_ops_t g_dev_sda1_ops    = { .read = dev_sda1_read,    .write = dev_sda1_write };
static vfs_fs_ops_t g_dev_nvme_ops    = { .read = dev_nvme_read,    .write = dev_nvme_write };

void vfs_devfs_init(void) {
    vfs_mkdir("/dev");

    vfs_create_device_node("/dev/null",    VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_null_ops, NULL);
    vfs_create_device_node("/dev/zero",    VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_zero_ops, NULL);
    vfs_create_device_node("/dev/full",    VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_full_ops, NULL);
    vfs_create_device_node("/dev/random",  VFS_TYPE_CHARDEV, S_IFCHR | 0444, &g_dev_random_ops, NULL);
    vfs_create_device_node("/dev/urandom", VFS_TYPE_CHARDEV, S_IFCHR | 0444, &g_dev_random_ops, NULL);

    vfs_create_device_node("/dev/console", VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_console_ops, NULL);
    vfs_create_device_node("/dev/tty",     VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_tty_ops, NULL);
    vfs_create_device_node("/dev/stdin",   VFS_TYPE_CHARDEV, S_IFCHR | 0444, &g_dev_stdin_ops, NULL);
    vfs_create_device_node("/dev/stdout",  VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_stdout_ops, NULL);
    vfs_create_device_node("/dev/stderr",  VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_stderr_ops, NULL);
    vfs_create_device_node("/dev/kmsg",    VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_kmsg_ops, NULL);
    vfs_create_device_node("/dev/fb0",     VFS_TYPE_CHARDEV, S_IFCHR | 0444, &g_dev_fb0_ops, NULL);

    char tty_name[16] = "/dev/ttyX";
    for (int t = 1; t <= 8; t++) {
        tty_name[8] = (char)('0' + t);
        vfs_create_device_node(tty_name, VFS_TYPE_CHARDEV, S_IFCHR | 0666, &g_dev_tty_ops, NULL);
    }

    vfs_create_device_node("/dev/sda",     VFS_TYPE_BLOCKDEV, S_IFBLK | 0660, &g_dev_sda_ops, NULL);
    vfs_create_device_node("/dev/sda1",    VFS_TYPE_BLOCKDEV, S_IFBLK | 0660, &g_dev_sda1_ops, NULL);
    vfs_create_device_node("/dev/nvme0n1", VFS_TYPE_BLOCKDEV, S_IFBLK | 0660, &g_dev_nvme_ops, NULL);
}
