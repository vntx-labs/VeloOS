#include "vfs.h"
#include <stddef.h>

extern char g_cpu_brand[49];
extern UINT64 g_total_ram_mb;
extern char g_user_name_active[32];
extern char g_pc_name_active[32];

static int copy_text(UINT64 off, void *buf, UINT32 sz, const char *text, int len) {
    if (!buf || sz == 0) return 0;
    if (off >= (UINT64)len) return 0;
    UINT32 to_copy = (UINT32)(len - (int)off);
    if (to_copy > sz) to_copy = sz;
    __builtin_memcpy(buf, text + off, to_copy);
    return (int)to_copy;
}

static int proc_cpuinfo_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    char text[384];
    int len = 0;
    const char *p1 = "processor\t: 0\nvendor_id\t: AuthenticAMD\ncpu family\t: 6\nmodel name\t: ";
    while (*p1) text[len++] = *p1++;
    const char *cb = g_cpu_brand;
    while (*cb && len < 240) text[len++] = *cb++;
    const char *p2 = "\ncpu MHz\t\t: 3000.000\ncache size\t: 16384 KB\nflags\t\t: fpu vme de pse tsc msr pae mce cx8 apic sep mtrr pge mca cmov pat pse36 clflush mmx fxsr sse sse2 ht syscall nx lm\n\n";
    while (*p2 && len < 380) text[len++] = *p2++;
    text[len] = '\0';
    return copy_text(off, buf, sz, text, len);
}

static int proc_meminfo_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    char text[256];
    int len = 0;

    UINT64 kb_total = g_total_ram_mb * 1024ULL;
    UINT64 kb_free = (kb_total > 256 * 1024ULL) ? (kb_total - (128ULL * 1024ULL)) : (kb_total / 2);
    UINT64 kb_avail = kb_free;

    const char *m1 = "MemTotal:       "; while (*m1) text[len++] = *m1++;
    char num[32]; int np = 0;
    if (kb_total == 0) num[np++] = '0';
    while (kb_total > 0) { num[np++] = '0' + (char)(kb_total % 10); kb_total /= 10; }
    for (int k = np - 1; k >= 0; k--) text[len++] = num[k];
    const char *m1_end = " kB\nMemFree:        "; while (*m1_end) text[len++] = *m1_end++;

    np = 0;
    if (kb_free == 0) num[np++] = '0';
    while (kb_free > 0) { num[np++] = '0' + (char)(kb_free % 10); kb_free /= 10; }
    for (int k = np - 1; k >= 0; k--) text[len++] = num[k];
    const char *m2_end = " kB\nMemAvailable:   "; while (*m2_end) text[len++] = *m2_end++;

    np = 0;
    if (kb_avail == 0) num[np++] = '0';
    while (kb_avail > 0) { num[np++] = '0' + (char)(kb_avail % 10); kb_avail /= 10; }
    for (int k = np - 1; k >= 0; k--) text[len++] = num[k];
    const char *m3_end = " kB\nBuffers:           16384 kB\nCached:            65536 kB\n";
    while (*m3_end) text[len++] = *m3_end++;
    text[len] = '\0';

    return copy_text(off, buf, sz, text, len);
}

static int proc_version_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "VeloOS version 14.0.0-velo (root@velo-workstation) (gcc version 13.2.0) #1 SMP PREEMPT 2026\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_uptime_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "120.45 118.20\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_mounts_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t =
        "/dev/sda1 / ext4 rw,relatime 0 0\n"
        "devfs /dev devfs rw,nosuid 0 0\n"
        "proc /proc proc rw,nosuid,nodev,noexec 0 0\n"
        "sysfs /sys sysfs rw,nosuid,nodev,noexec 0 0\n"
        "tmpfs /tmp tmpfs rw,nosuid,nodev 0 0\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_cmdline_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "BOOT_IMAGE=/boot/KERNEL.ELF root=/dev/sda1 quiet ro\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_filesystems_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "nodev\tsysfs\nnodev\tproc\nnodev\tdevfs\nnodev\ttmpfs\n\text4\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_loadavg_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "0.04 0.03 0.01 1/16 42\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_hostname_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    char text[48];
    int len = 0;
    const char *hn = g_pc_name_active[0] ? g_pc_name_active : "velo-workstation";
    while (*hn && len < 40) text[len++] = *hn++;
    text[len++] = '\n'; text[len] = '\0';
    return copy_text(off, buf, sz, text, len);
}

static int proc_self_cwd_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    char home[96];
    vfs_build_home_path(g_user_name_active, home, sizeof(home));
    int len = 0; while (home[len]) len++;
    home[len++] = '\n'; home[len] = '\0';
    return copy_text(off, buf, sz, home, len);
}

static int proc_self_exe_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "/bin/sh\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_self_status_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t =
        "Name:\tsh\n"
        "State:\tR (running)\n"
        "Tgid:\t1\n"
        "Pid:\t1\n"
        "PPid:\t0\n"
        "Uid:\t1000\t1000\t1000\t1000\n"
        "Gid:\t1000\t1000\t1000\t1000\n"
        "FDSize:\t64\n"
        "Threads:\t1\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static int proc_net_dev_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t =
        "Inter-|   Receive                                                |  Transmit\n"
        " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"
        "    lo:       0       0    0    0    0     0          0         0        0       0    0    0    0     0       0          0\n"
        "  eth0:    1024      12    0    0    0     0          0         0     2048      16    0    0    0     0       0          0\n";
    int len = 0; while (t[len]) len++;
    return copy_text(off, buf, sz, t, len);
}

static vfs_fs_ops_t g_proc_cpu_ops      = { .read = proc_cpuinfo_read };
static vfs_fs_ops_t g_proc_mem_ops      = { .read = proc_meminfo_read };
static vfs_fs_ops_t g_proc_ver_ops      = { .read = proc_version_read };
static vfs_fs_ops_t g_proc_uptime_ops   = { .read = proc_uptime_read };
static vfs_fs_ops_t g_proc_mounts_ops   = { .read = proc_mounts_read };
static vfs_fs_ops_t g_proc_cmdline_ops  = { .read = proc_cmdline_read };
static vfs_fs_ops_t g_proc_filesys_ops  = { .read = proc_filesystems_read };
static vfs_fs_ops_t g_proc_loadavg_ops  = { .read = proc_loadavg_read };
static vfs_fs_ops_t g_proc_host_ops     = { .read = proc_hostname_read };
static vfs_fs_ops_t g_proc_cwd_ops      = { .read = proc_self_cwd_read };
static vfs_fs_ops_t g_proc_exe_ops      = { .read = proc_self_exe_read };
static vfs_fs_ops_t g_proc_status_ops   = { .read = proc_self_status_read };
static vfs_fs_ops_t g_proc_net_ops      = { .read = proc_net_dev_read };

void vfs_procfs_init(void) {
    vfs_mkdir("/proc");
    vfs_create_proc_node("/proc/cpuinfo",     &g_proc_cpu_ops, NULL);
    vfs_create_proc_node("/proc/meminfo",     &g_proc_mem_ops, NULL);
    vfs_create_proc_node("/proc/version",     &g_proc_ver_ops, NULL);
    vfs_create_proc_node("/proc/uptime",      &g_proc_uptime_ops, NULL);
    vfs_create_proc_node("/proc/mounts",      &g_proc_mounts_ops, NULL);
    vfs_create_proc_node("/proc/cmdline",     &g_proc_cmdline_ops, NULL);
    vfs_create_proc_node("/proc/filesystems", &g_proc_filesys_ops, NULL);
    vfs_create_proc_node("/proc/loadavg",     &g_proc_loadavg_ops, NULL);

    vfs_mkdir("/proc/sys");
    vfs_mkdir("/proc/sys/kernel");
    vfs_create_proc_node("/proc/sys/kernel/hostname", &g_proc_host_ops, NULL);
    vfs_create_proc_node("/proc/sys/kernel/ostype",   &g_proc_ver_ops, NULL);

    vfs_mkdir("/proc/self");
    vfs_create_proc_node("/proc/self/cwd",     &g_proc_cwd_ops, NULL);
    vfs_create_proc_node("/proc/self/exe",     &g_proc_exe_ops, NULL);
    vfs_create_proc_node("/proc/self/cmdline", &g_proc_exe_ops, NULL);
    vfs_create_proc_node("/proc/self/status",  &g_proc_status_ops, NULL);

    vfs_mkdir("/proc/net");
    vfs_create_proc_node("/proc/net/dev",      &g_proc_net_ops, NULL);
}
