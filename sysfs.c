#include "vfs.h"
#include <stddef.h>

extern char g_pc_name_active[32];

static int copy_text(UINT64 off, void *buf, UINT32 sz, const char *text, int len) {
    if (!buf || sz == 0) return 0;
    if (off >= (UINT64)len) return 0;
    UINT32 to_copy = (UINT32)(len - (int)off);
    if (to_copy > sz) to_copy = sz;
    __builtin_memcpy(buf, text + off, to_copy);
    return (int)to_copy;
}

static int sys_osrelease_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "6.6.0-velo\n";
    return copy_text(off, buf, sz, t, 11);
}

static int sys_ostype_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "VeloOS\n";
    return copy_text(off, buf, sz, t, 6);
}

static int sys_version_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "#1 SMP PREEMPT 2026\n";
    return copy_text(off, buf, sz, t, 20);
}

static int sys_hostname_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    char text[48];
    int len = 0;
    const char *hn = g_pc_name_active[0] ? g_pc_name_active : "velo-workstation";
    while (*hn && len < 40) text[len++] = *hn++;
    text[len++] = '\n'; text[len] = '\0';
    return copy_text(off, buf, sz, text, len);
}

static int sys_mac_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "52:54:00:12:34:56\n";
    return copy_text(off, buf, sz, t, 18);
}

static int sys_operstate_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "up\n";
    return copy_text(off, buf, sz, t, 3);
}

extern UINTN gop_width;
extern UINTN gop_height;

static int sys_fb_vsize_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    char text[64];
    int len = 0;
    
    // Breite formatieren
    UINT64 w = gop_width;
    char num[16]; int np = 0;
    if (w == 0) num[np++] = '0';
    while (w > 0) { num[np++] = '0' + (char)(w % 10); w /= 10; }
    for (int k = np - 1; k >= 0; k--) text[len++] = num[k];
    
    text[len++] = ',';
    
    // Höhe formatieren
    UINT64 h = gop_height;
    np = 0;
    if (h == 0) num[np++] = '0';
    while (h > 0) { num[np++] = '0' + (char)(h % 10); h /= 10; }
    for (int k = np - 1; k >= 0; k--) text[len++] = num[k];
    
    text[len++] = '\n';
    text[len] = '\0';
    
    return copy_text(off, buf, sz, text, len);
}

static int sys_block_sda_size_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "2097152\n"; // 1 GB in Sektoren
    return copy_text(off, buf, sz, t, 8);
}

static int sys_block_nvme_size_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "4194304\n"; // 2 GB in Sektoren
    return copy_text(off, buf, sz, t, 8);
}

static int sys_cpu_online_read(vfs_node_t *node, UINT64 off, void *buf, UINT32 sz) {
    (void)node;
    const char *t = "1\n";
    return copy_text(off, buf, sz, t, 2);
}

static vfs_fs_ops_t g_sys_osrel_ops   = { .read = sys_osrelease_read };
static vfs_fs_ops_t g_sys_ostype_ops  = { .read = sys_ostype_read };
static vfs_fs_ops_t g_sys_version_ops = { .read = sys_version_read };
static vfs_fs_ops_t g_sys_host_ops    = { .read = sys_hostname_read };
static vfs_fs_ops_t g_sys_mac_ops     = { .read = sys_mac_read };
static vfs_fs_ops_t g_sys_oper_ops    = { .read = sys_operstate_read };
static vfs_fs_ops_t g_sys_fb_ops      = { .read = sys_fb_vsize_read };
static vfs_fs_ops_t g_sys_sda_ops     = { .read = sys_block_sda_size_read };
static vfs_fs_ops_t g_sys_nvme_ops    = { .read = sys_block_nvme_size_read };
static vfs_fs_ops_t g_sys_cpu_ops     = { .read = sys_cpu_online_read };

void vfs_sysfs_init(void) {
    vfs_mkdir("/sys");
    vfs_mkdir("/sys/kernel");
    vfs_create_sys_node("/sys/kernel/osrelease", &g_sys_osrel_ops, NULL);
    vfs_create_sys_node("/sys/kernel/ostype",    &g_sys_ostype_ops, NULL);
    vfs_create_sys_node("/sys/kernel/version",   &g_sys_version_ops, NULL);
    vfs_create_sys_node("/sys/kernel/hostname",  &g_sys_host_ops, NULL);

    vfs_mkdir("/sys/class");
    vfs_mkdir("/sys/class/net");
    vfs_mkdir("/sys/class/net/eth0");
    vfs_create_sys_node("/sys/class/net/eth0/address",   &g_sys_mac_ops, NULL);
    vfs_create_sys_node("/sys/class/net/eth0/operstate", &g_sys_oper_ops, NULL);

    vfs_mkdir("/sys/class/graphics");
    vfs_mkdir("/sys/class/graphics/fb0");
    vfs_create_sys_node("/sys/class/graphics/fb0/virtual_size", &g_sys_fb_ops, NULL);

    vfs_mkdir("/sys/block");
    vfs_mkdir("/sys/block/sda");
    vfs_create_sys_node("/sys/block/sda/size", &g_sys_sda_ops, NULL);

    vfs_mkdir("/sys/block/nvme0n1");
    vfs_create_sys_node("/sys/block/nvme0n1/size", &g_sys_nvme_ops, NULL);

    vfs_mkdir("/sys/devices");
    vfs_mkdir("/sys/devices/system");
    vfs_mkdir("/sys/devices/system/cpu");
    vfs_mkdir("/sys/devices/system/cpu/cpu0");
    vfs_create_sys_node("/sys/devices/system/cpu/cpu0/online", &g_sys_cpu_ops, NULL);
}
