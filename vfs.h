#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include <stddef.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
#endif

#define VFS_TYPE_FILE       0x01
#define VFS_TYPE_DIR        0x02
#define VFS_TYPE_CHARDEV    0x03
#define VFS_TYPE_BLOCKDEV   0x04

static inline int vfs_node_is_dir(UINT32 flags) {
    return flags == VFS_TYPE_DIR;
}
static inline int vfs_node_is_readable(UINT32 flags) {
    return flags == VFS_TYPE_FILE || flags == VFS_TYPE_CHARDEV || flags == VFS_TYPE_BLOCKDEV;
}

#define S_IFMT   0xF000
#define S_IFDIR  0x4000
#define S_IFREG  0x8000
#define S_IFCHR  0x2000
#define S_IFBLK  0x6000

#ifndef _VELO_DIR_ENTRY_DEFINED
#define _VELO_DIR_ENTRY_DEFINED
typedef struct {
    char   name[64];
    UINT32 size;
    UINT16 date;
    UINT16 time;
    UINT8  is_dir;
    UINT8  attr;
    UINT32 inode;
} VeloDirEntry;
#endif

struct vfs_node;

typedef struct vfs_fs_ops {
    int (*mount)(void *device, struct vfs_node *root_out);
    int (*read)(struct vfs_node *node, UINT64 offset, void *buffer, UINT32 size);
    int (*write)(struct vfs_node *node, UINT64 offset, const void *buffer, UINT32 size);
    int (*create)(struct vfs_node *parent, const char *name, UINT32 mode, struct vfs_node **out_node);
    int (*mkdir)(struct vfs_node *parent, const char *name);
    int (*unlink)(struct vfs_node *parent, const char *name);
    int (*readdir)(struct vfs_node *dir, UINT32 index, VeloDirEntry *entry);
    struct vfs_node* (*lookup)(struct vfs_node *parent, const char *name);
    UINT64 (*get_free_bytes)(void *device);
} vfs_fs_ops_t;

typedef struct vfs_node {
    char name[64];
    UINT32 flags;           // VFS_TYPE_*
    UINT32 inode;
    UINT64 size;
    UINT32 mode;
    UINT32 uid;
    UINT32 gid;
    void *device;
    vfs_fs_ops_t *ops;

    /* Baumstruktur im VFS-Cache */
    struct vfs_node *parent;
    struct vfs_node *children;
    struct vfs_node *next_sibling;

    /* Für gerätespezifische Handler (z.B. /dev/tty, /proc/meminfo) */
    void *priv_data;
} vfs_node_t;

/* Öffentliche VFS-Funktionen */
void        vfs_init(void);
int         vfs_mount(const char *mountpoint, void *device, vfs_fs_ops_t *ops);
vfs_node_t* vfs_resolve_path(const char *path);
vfs_node_t* vfs_alloc_node(const char *name, UINT32 flags, vfs_node_t *parent);

int    vfs_read_file(const char *path, void *buffer, UINT32 max_size);
int    vfs_write_file(const char *path, const void *buffer, UINT32 size);
int    vfs_delete_file(const char *path);
int    vfs_mkdir(const char *path);
int    vfs_list_dir(const char *path, VeloDirEntry *out_entries, int max_entries);
UINT64 vfs_get_free_bytes(const char *path);

/* Registrierung virtueller Pseudo-Dateisysteme */
void vfs_setup_fhs_tree(const char *active_username);
int         vfs_overlay_restore(void);
void        vfs_devfs_init(void);
void vfs_procfs_init(void);
void vfs_sysfs_init(void);
/* Everything-is-a-file ab Sekunde 1: /dev /proc /sys */
void vfs_init_everything_is_a_file(void);
/* Baut /home/<user> (oder /root) in out */
void vfs_build_home_path(const char *username, char *out, size_t out_len);

/* Direkte Erstellung von Pseudo-Nodes in /dev, /proc, /sys */
vfs_node_t* vfs_create_device_node(const char *path, UINT32 type, UINT32 mode, vfs_fs_ops_t *ops, void *priv_data);
vfs_node_t* vfs_create_proc_node(const char *path, vfs_fs_ops_t *ops, void *priv_data);
vfs_node_t* vfs_create_sys_node(const char *path, vfs_fs_ops_t *ops, void *priv_data);

#endif /* VFS_H */