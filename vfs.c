#include "vfs.h"
#include <stddef.h>

#define MAX_VFS_NODES 512
static vfs_node_t g_node_pool[MAX_VFS_NODES];
static int g_node_pool_idx = 0;

static vfs_node_t *g_vfs_root = NULL;

#define OVERLAY_STORE_PATH "/etc/velo-overlay.db"
#define OVERLAY_STORE_CAPACITY (256 * 1024)
#define OVERLAY_STORE_HEADER_SIZE 20
#define OVERLAY_STORE_VERSION 1

static UINT8 g_overlay_store_buffer[OVERLAY_STORE_CAPACITY];
static int g_overlay_store_ready = 0;
static int g_overlay_store_busy = 0;

static int vfs_overlay_persist(void);
static int vfs_overlay_path_is_persistent(const char *path);

extern char g_user_name_active[32];
extern char g_pc_name_active[32];

vfs_node_t* vfs_alloc_node(const char *name, UINT32 flags, vfs_node_t *parent) {
    if (g_node_pool_idx >= MAX_VFS_NODES) return NULL;
    vfs_node_t *n = &g_node_pool[g_node_pool_idx++];
    __builtin_memset(n, 0, sizeof(vfs_node_t));

    int i = 0;
    while (name && name[i] && i < 63) { n->name[i] = name[i]; i++; }
    n->name[i] = '\0';

    n->flags = flags;
    n->mode = (flags == VFS_TYPE_DIR) ? (S_IFDIR | 0755) :
              (flags == VFS_TYPE_CHARDEV) ? (S_IFCHR | 0666) :
              (flags == VFS_TYPE_BLOCKDEV) ? (S_IFBLK | 0660) :
              (S_IFREG | 0644);
    n->parent = parent;

    if (parent) {
        n->next_sibling = parent->children;
        parent->children = n;
        n->ops = parent->ops;
        n->device = parent->device;
    }
    return n;
}

static inline int kstrcmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return -1;
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

static inline int kstrcasecmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);
    while (*s1 && *s2) {
        char c1 = *s1, c2 = *s2;
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return (int)(unsigned char)c1 - (int)(unsigned char)c2;
        s1++; s2++;
    }
    return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

static inline int kstrncasecmp(const char *s1, const char *s2, size_t n) {
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);
    while (n && *s1 && *s2) {
        char c1 = *s1, c2 = *s2;
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return (int)(unsigned char)c1 - (int)(unsigned char)c2;
        s1++; s2++; n--;
    }
    if (n == 0) return 0;
    return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

static UINT32 kstrlen_u32(const char *s) {
    UINT32 n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

void vfs_build_home_path(const char *username, char *out, size_t out_len) {
    if (!out || out_len < 2) return;
    const char *u = (username && username[0]) ? username : g_user_name_active;
    if (!u || !u[0]) u = "admin";
    int valid = u && u[0] && !(u[0] == '.' && (!u[1] || (u[1] == '.' && !u[2])));
    for (size_t n = 0; valid && u[n]; n++) {
        char c = u[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) {
            valid = 0;
        }
    }
    if (!valid) {
        u = "admin";
        valid = 1;
    }
    if (kstrcmp(u, "root") == 0) {
        __builtin_strncpy(out, "/root", out_len);
        out[out_len - 1] = '\0';
        return;
    }
    /* Niemals stillschweigend /home/user — immer /home/<username> */
    size_t i = 0;
    const char *pfx = "/home/";
    while (*pfx && i < out_len - 1) out[i++] = *pfx++;
    while (*u && i < out_len - 1) out[i++] = *u++;
    out[i] = '\0';
}

static void home_subdir(char *dst, size_t dst_len, const char *sub) {
    char home[96];
    vfs_build_home_path(NULL, home, sizeof(home));
    size_t i = 0;
    while (home[i] && i < dst_len - 1) { dst[i] = home[i]; i++; }
    if (sub) {
        while (*sub && i < dst_len - 1) dst[i++] = *sub++;
    }
    dst[i] = '\0';
}

static void vfs_write_default_file(const char *path, const void *data, UINT32 size) {
    if (vfs_resolve_path(path)) return;
    int written = vfs_write_file(path, data, size);
    if (written != (int)size) {
        extern void klog(const char *s);
        klog("[-] VFS: Standarddatei konnte nicht angelegt werden: ");
        klog(path);
        klog("\n");
    }
}

static void canonicalize_linux_path(const char *src, char *dst, size_t dst_len) {
    if (!src || !dst || dst_len < 2) {
        if (dst && dst_len > 0) dst[0] = '\0';
        return;
    }

    const char *p = src;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') {
        p += 2;
    }
    while (*p == '/' || *p == '\\') p++;

    char clean[256];
    int len = 0;
    while (p[len] && len < 254) {
        clean[len] = (p[len] == '\\') ? '/' : p[len];
        len++;
    }
    clean[len] = '\0';

    /* Legacy-Aliase → aktuelles Home (nie hardcodiertes /home/user) */
    if (kstrcasecmp(clean, "Users") == 0 || kstrcasecmp(clean, "Users/") == 0 ||
        kstrcasecmp(clean, "home/user") == 0 || kstrcasecmp(clean, "home/user/") == 0) {
        vfs_build_home_path(NULL, dst, dst_len);
        return;
    }
    if (kstrncasecmp(clean, "home/user/", 10) == 0) {
        char home[96];
        vfs_build_home_path(NULL, home, sizeof(home));
        size_t hi = 0;
        while (home[hi] && hi < dst_len - 1) { dst[hi] = home[hi]; hi++; }
        const char *sub = clean + 9; // starts with '/'
        while (*sub && hi < dst_len - 1) dst[hi++] = *sub++;
        dst[hi] = '\0';
        return;
    }
    if (kstrcasecmp(clean, "Desktop") == 0) {
        home_subdir(dst, dst_len, "/Desktop");
        return;
    }
    if (kstrcasecmp(clean, "Documents") == 0) {
        home_subdir(dst, dst_len, "/Documents");
        return;
    }
    if (kstrcasecmp(clean, "Downloads") == 0) {
        home_subdir(dst, dst_len, "/Downloads");
        return;
    }
    if (kstrcasecmp(clean, "Pictures") == 0) {
        home_subdir(dst, dst_len, "/Pictures");
        return;
    }
    if (kstrcasecmp(clean, "Programs") == 0 || kstrcasecmp(clean, "BIN") == 0) {
        __builtin_strncpy(dst, "/bin", dst_len);
        return;
    }
    if (kstrcasecmp(clean, "CONFIG.DAT") == 0 || kstrcasecmp(clean, "VeloOS/System32/CONFIG.DAT") == 0) {
        __builtin_strncpy(dst, "/etc/velo.conf", dst_len);
        return;
    }
    if (kstrcasecmp(clean, "VeloOS/System32/STDOUT.DAT") == 0 || kstrcasecmp(clean, "STDOUT.DAT") == 0) {
        __builtin_strncpy(dst, "/tmp/stdout.dat", dst_len);
        return;
    }
    if (kstrcasecmp(clean, "VeloOS/System32/CMDLINE.DAT") == 0 || kstrcasecmp(clean, "CMDLINE.DAT") == 0) {
        __builtin_strncpy(dst, "/tmp/cmdline.dat", dst_len);
        return;
    }

    if (clean[0] == '\0') {
        dst[0] = '/';
        dst[1] = '\0';
        return;
    }

    dst[0] = '/';
    int d = 1;
    for (int s = 0; clean[s] && d < (int)dst_len - 1; s++) {
        dst[d++] = clean[s];
    }
    dst[d] = '\0';
}

void vfs_init(void) {
    g_node_pool_idx = 0;
    __builtin_memset(g_node_pool, 0, sizeof(g_node_pool));
    g_vfs_root = vfs_alloc_node("", VFS_TYPE_DIR, NULL);
}

int vfs_mount(const char *mountpoint, void *device, vfs_fs_ops_t *ops) {
    if (!ops || !ops->mount) return 0;

    if (!mountpoint || mountpoint[0] == '\0' || (mountpoint[0] == '/' && mountpoint[1] == '\0')) {
        g_vfs_root->device = device;
        g_vfs_root->ops = ops;
        return ops->mount(device, g_vfs_root);
    }

    vfs_node_t *target = vfs_resolve_path(mountpoint);
    if (!target) return 0;

    target->device = device;
    target->ops = ops;
    return ops->mount(device, target);
}

vfs_node_t* vfs_resolve_path(const char *path) {
    if (!path || !g_vfs_root) return NULL;

    char canon[256];
    canonicalize_linux_path(path, canon, sizeof(canon));

    if (canon[0] == '/' && canon[1] == '\0') {
        return g_vfs_root;
    }

    vfs_node_t *cur = g_vfs_root;
    const char *p = canon + 1;

    char token[64];
    while (*p) {
        int tlen = 0;
        while (*p && *p != '/' && tlen < 63) {
            token[tlen++] = *p++;
        }
        token[tlen] = '\0';
        while (*p == '/') p++;
        if (tlen == 0) continue;

        /* . und .. */
        if (token[0] == '.' && token[1] == '\0') continue;
        if (token[0] == '.' && token[1] == '.' && token[2] == '\0') {
            if (cur->parent) cur = cur->parent;
            continue;
        }

        vfs_node_t *found = NULL;
        for (vfs_node_t *child = cur->children; child; child = child->next_sibling) {
            if (kstrcasecmp(child->name, token) == 0) {
                found = child;
                break;
            }
        }

        if (!found && cur->ops && cur->ops->lookup) {
            found = cur->ops->lookup(cur, token);
        }

        if (!found) return NULL;
        cur = found;
    }

    return cur;
}

#define MAX_MEM_FILES 48
typedef struct {
    UINT8 data[131072];
    UINT32 size;
    int in_use;
} MemFile;

static MemFile g_memfs[MAX_MEM_FILES];
static vfs_fs_ops_t g_overlay_ops;

static MemFile* memfs_alloc(void) {
    for (int i = 0; i < MAX_MEM_FILES; i++) {
        if (!g_memfs[i].in_use) {
            g_memfs[i].in_use = 1;
            g_memfs[i].size = 0;
            return &g_memfs[i];
        }
    }
    return NULL;
}

static int overlay_read(vfs_node_t *node, UINT64 offset, void *buffer, UINT32 size) {
    if (!node || !buffer || !node->priv_data) return -1;
    MemFile *file = (MemFile*)node->priv_data;
    if (offset >= file->size) return 0;
    UINT32 count = file->size - (UINT32)offset;
    if (count > size) count = size;
    __builtin_memcpy(buffer, file->data + offset, count);
    return (int)count;
}

static int overlay_write(vfs_node_t *node, UINT64 offset, const void *buffer, UINT32 size) {
    if (!node || (!buffer && size) || !node->priv_data || offset > sizeof(((MemFile*)0)->data)) return -1;
    MemFile *file = (MemFile*)node->priv_data;
    UINT32 count = size;
    if (count > sizeof(file->data) - (UINT32)offset) count = sizeof(file->data) - (UINT32)offset;
    if (offset > file->size) {
        __builtin_memset(file->data + file->size, 0, (UINT32)offset - file->size);
    }
    if (count) __builtin_memcpy(file->data + offset, buffer, count);
    if (offset + count > file->size) file->size = (UINT32)(offset + count);
    node->size = file->size;
    return (int)count;
}

static int overlay_create(vfs_node_t *parent, const char *name, UINT32 mode, vfs_node_t **out_node) {
    (void)mode;
    if (!parent || !name || !name[0] || !out_node) return 0;
    MemFile *file = memfs_alloc();
    if (!file) return 0;
    vfs_node_t *node = vfs_alloc_node(name, VFS_TYPE_FILE, parent);
    if (!node) {
        file->in_use = 0;
        return 0;
    }
    node->ops = &g_overlay_ops;
    node->device = NULL;
    node->mode = S_IFREG | 0644;
    node->priv_data = file;
    *out_node = node;
    return 1;
}

static int overlay_mkdir(vfs_node_t *parent, const char *name) {
    if (!parent || !name || !name[0]) return 0;
    vfs_node_t *node = vfs_alloc_node(name, VFS_TYPE_DIR, parent);
    if (!node) return 0;
    node->ops = &g_overlay_ops;
    node->device = NULL;
    node->mode = S_IFDIR | 0755;
    return 1;
}

static vfs_node_t* overlay_lookup(vfs_node_t *parent, const char *name) {
    if (!parent || !name) return NULL;
    for (vfs_node_t *child = parent->children; child; child = child->next_sibling) {
        if (kstrcasecmp(child->name, name) == 0) return child;
    }
    return NULL;
}

static int overlay_readdir(vfs_node_t *dir, UINT32 index, VeloDirEntry *entry) {
    if (!dir || !entry) return 0;
    vfs_node_t *child = dir->children;
    while (child && index--) child = child->next_sibling;
    if (!child) return 0;
    __builtin_memset(entry, 0, sizeof(*entry));
    __builtin_strncpy(entry->name, child->name, sizeof(entry->name) - 1);
    entry->is_dir = (UINT8)vfs_node_is_dir(child->flags);
    entry->size = (UINT32)child->size;
    entry->inode = child->inode;
    entry->attr = (UINT8)child->flags;
    return 1;
}

static vfs_fs_ops_t g_overlay_ops = {
    .read = overlay_read,
    .write = overlay_write,
    .create = overlay_create,
    .mkdir = overlay_mkdir,
    .readdir = overlay_readdir,
    .lookup = overlay_lookup
};

static void vfs_detach_node(vfs_node_t *node) {
    if (!node || !node->parent) return;
    vfs_node_t **link = &node->parent->children;
    while (*link && *link != node) link = &(*link)->next_sibling;
    if (*link) *link = node->next_sibling;
    if (node->priv_data) {
        ((MemFile*)node->priv_data)->in_use = 0;
        ((MemFile*)node->priv_data)->size = 0;
    }
}

static vfs_node_t* vfs_create_overlay_file(vfs_node_t *parent, const char *name) {
    vfs_node_t *node = NULL;
    if (parent->ops && parent->ops->create) {
        if (parent->ops->create(parent, name, S_IFREG, &node) && node) return node;
        return NULL;
    }
    if (!overlay_create(parent, name, S_IFREG, &node)) return NULL;
    return node;
}

int vfs_read_file(const char *path, void *buffer, UINT32 max_size) {
    if (!buffer && max_size) return -1;
    vfs_node_t *node = vfs_resolve_path(path);
    if (!node || vfs_node_is_dir(node->flags) || !node->ops || !node->ops->read) return -1;
    return node->ops->read(node, 0, buffer, max_size);
}

int vfs_write_file(const char *path, const void *buffer, UINT32 size) {
    if (!path || (!buffer && size)) return -1;
    char canon[256];
    canonicalize_linux_path(path, canon, sizeof(canon));
    vfs_node_t *node = vfs_resolve_path(path);
    if (!node) {
        char creation_path[256];
        __builtin_strncpy(creation_path, canon, sizeof(creation_path) - 1);
        creation_path[sizeof(creation_path) - 1] = '\0';
        char *last_slash = NULL;
        for (char *p = creation_path; *p; p++) if (*p == '/') last_slash = p;
        if (!last_slash || !last_slash[1]) return -1;
        char name[64];
        __builtin_strncpy(name, last_slash + 1, sizeof(name) - 1);
        name[sizeof(name) - 1] = '\0';
        *last_slash = '\0';
        vfs_node_t *parent = vfs_resolve_path(last_slash == creation_path ? "/" : creation_path);
        if (!parent || !vfs_node_is_dir(parent->flags)) return -1;
        node = vfs_create_overlay_file(parent, name);
        if (!node) return -1;
    }
    if (vfs_node_is_dir(node->flags) || !node->ops || !node->ops->write) return -1;
    if (node->ops == &g_overlay_ops && node->priv_data) {
        MemFile *file = (MemFile*)node->priv_data;
        file->size = 0;
        node->size = 0;
    }
    int written = node->ops->write(node, 0, buffer, size);
    if (written == (int)size && node->ops == &g_overlay_ops &&
        !g_overlay_store_busy && vfs_overlay_path_is_persistent(canon) &&
        !vfs_overlay_persist()) {
        return -1;
    }
    return written;
}

int vfs_delete_file(const char *path) {
    vfs_node_t *node = vfs_resolve_path(path);
    if (!node || !node->parent) return 0;
    if (node->ops == &g_overlay_ops && node->priv_data) {
        char canon[256];
        canonicalize_linux_path(path, canon, sizeof(canon));
        vfs_detach_node(node);
        if (!g_overlay_store_busy && vfs_overlay_path_is_persistent(canon) &&
            !vfs_overlay_persist()) return 0;
        return 1;
    }
    if (!node->parent->ops || !node->parent->ops->unlink) return 0;
    if (!node->parent->ops->unlink(node->parent, node->name)) return 0;
    vfs_detach_node(node);
    return 1;
}

int vfs_mkdir(const char *path) {
    char canon[256];
    canonicalize_linux_path(path, canon, sizeof(canon));
    char persistent_path[256];
    __builtin_strncpy(persistent_path, canon, sizeof(persistent_path) - 1);
    persistent_path[sizeof(persistent_path) - 1] = '\0';

    char *last_slash = NULL;
    for (char *c = canon; *c; c++) if (*c == '/') last_slash = c;
    if (!last_slash) return 0;

    *last_slash = '\0';
    const char *parent_path = (last_slash == canon) ? "/" : canon;
    const char *name = last_slash + 1;
    if (!name[0]) return 0;

    vfs_node_t *parent = vfs_resolve_path(parent_path);
    if (!parent || !vfs_node_is_dir(parent->flags)) return 0;

    for (vfs_node_t *c = parent->children; c; c = c->next_sibling) {
        if (kstrcasecmp(c->name, name) == 0) return 1;
    }

    if (parent->ops && parent->ops->lookup) {
        vfs_node_t *existing = parent->ops->lookup(parent, name);
        if (existing) return 1;
    }

    int created = parent->ops && parent->ops->mkdir
        ? parent->ops->mkdir(parent, name)
        : overlay_mkdir(parent, name);
    if (!created) return 0;
    if (!g_overlay_store_busy && vfs_overlay_path_is_persistent(persistent_path) &&
        !vfs_overlay_persist()) {
        vfs_node_t *created = vfs_resolve_path(persistent_path);
        if (created && created->ops == &g_overlay_ops) vfs_detach_node(created);
        return 0;
    }
    return 1;
}

static UINT32 overlay_read_u32(const UINT8 *p) {
    return (UINT32)p[0] | ((UINT32)p[1] << 8) |
           ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static void overlay_write_u32(UINT8 *p, UINT32 value) {
    p[0] = (UINT8)value;
    p[1] = (UINT8)(value >> 8);
    p[2] = (UINT8)(value >> 16);
    p[3] = (UINT8)(value >> 24);
}

static UINT32 overlay_checksum(const UINT8 *data, UINT32 size) {
    UINT32 hash = 2166136261u;
    for (UINT32 i = 0; i < size; i++) {
        hash ^= data[i];
        hash *= 16777619u;
    }
    return hash;
}

static int vfs_overlay_path_is_persistent(const char *path) {
    static const char *prefixes[] = {
        "/home/", "/root/", "/etc/", "/var/", "/opt/", "/usr/local/"
    };
    if (!path) return 0;
    for (UINT32 i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        UINT32 length = kstrlen_u32(prefixes[i]);
        if (kstrncasecmp(path, prefixes[i], length) == 0) return 1;
    }
    return 0;
}

static int overlay_store_has_path(const UINT8 *store, UINT32 payload_size,
                                  UINT32 record_count, const char *path) {
    UINT32 offset = 0;
    for (UINT32 i = 0; i < record_count; i++) {
        if (payload_size - offset < 7) return 0;
        const UINT8 *record = store + OVERLAY_STORE_HEADER_SIZE + offset;
        UINT32 path_length = (UINT32)record[1] | ((UINT32)record[2] << 8);
        UINT32 data_length = overlay_read_u32(record + 3);
        UINT32 available = payload_size - offset - 7;
        if (!path_length || path_length >= 256 || path_length > available ||
            data_length > available - path_length) return 0;
        char record_path[256];
        __builtin_memcpy(record_path, record + 7, path_length);
        record_path[path_length] = '\0';
        if (kstrcasecmp(record_path, path) == 0) return 1;
        offset += 7 + path_length + data_length;
    }
    return 0;
}

static int overlay_is_legacy_home_alias(const char *path, const char *canonical_path) {
    static const char legacy_home[] = "/home/user";
    if (!path || !canonical_path ||
        kstrncasecmp(path, legacy_home, sizeof(legacy_home) - 1) != 0 ||
        (path[sizeof(legacy_home) - 1] &&
         path[sizeof(legacy_home) - 1] != '/')) return 0;

    char home[96];
    char expected[256];
    vfs_build_home_path(NULL, home, sizeof(home));
    UINT32 home_length = kstrlen_u32(home);
    const char *suffix = path + sizeof(legacy_home) - 1;
    UINT32 suffix_length = kstrlen_u32(suffix);
    if (home_length + suffix_length >= sizeof(expected)) return 0;
    __builtin_memcpy(expected, home, home_length);
    __builtin_memcpy(expected + home_length, suffix, suffix_length + 1);
    return kstrcmp(expected, canonical_path) == 0;
}

static int overlay_store_append_node(vfs_node_t *node, const char *path,
                                     UINT32 *offset, UINT32 *record_count,
                                     UINT32 depth) {
    if (!node || !path || !offset || !record_count || depth > 32) return 0;
    if (node->ops == &g_overlay_ops && vfs_overlay_path_is_persistent(path)) {
        UINT32 path_length = kstrlen_u32(path);
        UINT32 data_length = 0;
        UINT8 record_type = 0;
        MemFile *file = NULL;
        if (vfs_node_is_dir(node->flags)) {
            record_type = 2;
        } else if (node->flags == VFS_TYPE_FILE && node->priv_data) {
            record_type = 1;
            file = (MemFile*)node->priv_data;
            data_length = file->size;
        }
        if (record_type) {
            UINT32 record_size = 7 + path_length + data_length;
            if (path_length >= 256 ||
                record_size > OVERLAY_STORE_CAPACITY - OVERLAY_STORE_HEADER_SIZE - *offset) {
                return 0;
            }
            UINT8 *record = g_overlay_store_buffer + OVERLAY_STORE_HEADER_SIZE + *offset;
            record[0] = record_type;
            record[1] = (UINT8)path_length;
            record[2] = (UINT8)(path_length >> 8);
            overlay_write_u32(record + 3, data_length);
            __builtin_memcpy(record + 7, path, path_length);
            if (data_length) {
                __builtin_memcpy(record + 7 + path_length, file->data, data_length);
            }
            *offset += record_size;
            (*record_count)++;
        }
    }

    for (vfs_node_t *child = node->children; child; child = child->next_sibling) {
        char child_path[256];
        UINT32 path_length = kstrlen_u32(path);
        if (path_length + 1 + kstrlen_u32(child->name) >= sizeof(child_path)) return 0;
        __builtin_memcpy(child_path, path, path_length);
        if (path_length == 0 || child_path[path_length - 1] != '/') {
            child_path[path_length++] = '/';
        }
        UINT32 name_length = kstrlen_u32(child->name);
        __builtin_memcpy(child_path + path_length, child->name, name_length + 1);
        if (!overlay_store_append_node(child, child_path, offset, record_count,
                                       depth + 1)) return 0;
    }
    return 1;
}

static int vfs_overlay_persist(void) {
    if (!g_overlay_store_ready) return 0;
    if (g_overlay_store_busy) return 0;

    __builtin_memset(g_overlay_store_buffer, 0, OVERLAY_STORE_HEADER_SIZE);
    UINT32 payload_size = 0;
    UINT32 record_count = 0;
    if (!g_vfs_root ||
        !overlay_store_append_node(g_vfs_root, "", &payload_size, &record_count, 0)) {
        return 0;
    }

    g_overlay_store_buffer[0] = 'V';
    g_overlay_store_buffer[1] = 'L';
    g_overlay_store_buffer[2] = 'O';
    g_overlay_store_buffer[3] = 'V';
    overlay_write_u32(g_overlay_store_buffer + 4, OVERLAY_STORE_VERSION);
    overlay_write_u32(g_overlay_store_buffer + 8, payload_size);
    overlay_write_u32(g_overlay_store_buffer + 12, record_count);
    overlay_write_u32(g_overlay_store_buffer + 16,
                      overlay_checksum(g_overlay_store_buffer + OVERLAY_STORE_HEADER_SIZE,
                                       payload_size));

    g_overlay_store_busy = 1;
    int written = vfs_write_file(OVERLAY_STORE_PATH, g_overlay_store_buffer,
                                 OVERLAY_STORE_HEADER_SIZE + payload_size);
    g_overlay_store_busy = 0;
    return written == (int)(OVERLAY_STORE_HEADER_SIZE + payload_size);
}

int vfs_overlay_restore(void) {
    if (g_overlay_store_ready) return 1;
    int bytes = vfs_read_file(OVERLAY_STORE_PATH, g_overlay_store_buffer,
                              OVERLAY_STORE_CAPACITY);
    if (bytes < 0) return 0;
    if (bytes == 0) return 0;
    if (bytes == OVERLAY_STORE_CAPACITY) {
        int is_blank = 1;
        for (int i = 0; i < bytes; i++) {
            if (g_overlay_store_buffer[i] != 0) {
                is_blank = 0;
                break;
            }
        }
        if (is_blank) {
            g_overlay_store_ready = 1;
            return 1;
        }
    }
    if (bytes < (int)OVERLAY_STORE_HEADER_SIZE ||
        g_overlay_store_buffer[0] != 'V' || g_overlay_store_buffer[1] != 'L' ||
        g_overlay_store_buffer[2] != 'O' || g_overlay_store_buffer[3] != 'V' ||
        overlay_read_u32(g_overlay_store_buffer + 4) != OVERLAY_STORE_VERSION) {
        return -1;
    }

    UINT32 payload_size = overlay_read_u32(g_overlay_store_buffer + 8);
    UINT32 record_count = overlay_read_u32(g_overlay_store_buffer + 12);
    if (payload_size > OVERLAY_STORE_CAPACITY - OVERLAY_STORE_HEADER_SIZE ||
        payload_size + OVERLAY_STORE_HEADER_SIZE > (UINT32)bytes ||
        overlay_checksum(g_overlay_store_buffer + OVERLAY_STORE_HEADER_SIZE, payload_size) !=
            overlay_read_u32(g_overlay_store_buffer + 16)) {
        return -1;
    }

    g_overlay_store_ready = 1;
    g_overlay_store_busy = 1;
    UINT32 offset = 0;
    for (UINT32 i = 0; i < record_count; i++) {
        if (payload_size - offset < 7) goto invalid_store;
        const UINT8 *record = g_overlay_store_buffer + OVERLAY_STORE_HEADER_SIZE + offset;
        UINT8 type = record[0];
        UINT32 path_length = (UINT32)record[1] | ((UINT32)record[2] << 8);
        UINT32 data_length = overlay_read_u32(record + 3);
        if (path_length == 0 || path_length >= 256 ||
            (type != 1 && type != 2) || (type == 2 && data_length != 0)) {
            goto invalid_store;
        }
        UINT32 available = payload_size - offset - 7;
        if (path_length > available || data_length > available - path_length) {
            goto invalid_store;
        }
        UINT32 record_size = 7 + path_length + data_length;
        char path[256];
        for (UINT32 p = 0; p < path_length; p++) {
            if (record[7 + p] == '\0') goto invalid_store;
        }
        __builtin_memcpy(path, record + 7, path_length);
        path[path_length] = '\0';
        char canonical_path[256];
        canonicalize_linux_path(path, canonical_path, sizeof(canonical_path));
        int legacy_home_alias = kstrcmp(path, canonical_path) != 0 &&
            overlay_is_legacy_home_alias(path, canonical_path);
        if (path[0] != '/' ||
            (kstrcmp(path, canonical_path) != 0 && !legacy_home_alias) ||
            kstrcasecmp(path, OVERLAY_STORE_PATH) == 0 ||
            !vfs_overlay_path_is_persistent(path)) goto invalid_store;
        if (legacy_home_alias &&
            overlay_store_has_path(g_overlay_store_buffer + OVERLAY_STORE_HEADER_SIZE,
                                   payload_size, record_count, canonical_path)) {
            offset += record_size;
            continue;
        }
        if (type == 2) {
            if (!vfs_mkdir(canonical_path)) goto invalid_store;
        } else if (vfs_write_file(canonical_path, record + 7 + path_length, data_length) !=
                   (int)data_length) {
            goto invalid_store;
        }
        offset += record_size;
    }
    if (offset != payload_size) goto invalid_store;
    g_overlay_store_busy = 0;
    return 1;

invalid_store:
    g_overlay_store_busy = 0;
    g_overlay_store_ready = 0;
    return -1;
}

int vfs_list_dir(const char *path, VeloDirEntry *out_entries, int max_entries) {
    vfs_node_t *dir = vfs_resolve_path(path);
    if (!dir || !vfs_node_is_dir(dir->flags) || !out_entries || max_entries <= 0) return -1;

    int count = 0;

    for (vfs_node_t *c = dir->children; c && count < max_entries; c = c->next_sibling) {
        VeloDirEntry *de = &out_entries[count++];
        int p = 0; while (c->name[p] && p < 63) { de->name[p] = c->name[p]; p++; } de->name[p] = '\0';
        de->is_dir = vfs_node_is_dir(c->flags) ? 1 : 0;
        de->size = (UINT32)c->size;
        de->inode = c->inode;
        de->attr = (UINT8)c->flags;
    }

    if (dir->ops && dir->ops->readdir) {
        UINT32 idx = 0;
        while (count < max_entries) {
            VeloDirEntry entry;
            __builtin_memset(&entry, 0, sizeof(VeloDirEntry));
            if (!dir->ops->readdir(dir, idx++, &entry)) break;

            int exists = 0;
            for (int k = 0; k < count; k++) {
                if (kstrcmp(out_entries[k].name, entry.name) == 0) { exists = 1; break; }
            }
            if (!exists) out_entries[count++] = entry;
        }
    }
    return count;
}

UINT64 vfs_get_free_bytes(const char *path) {
    vfs_node_t *node = vfs_resolve_path(path);
    if (!node || !node->ops || !node->ops->get_free_bytes) return 0;
    return node->ops->get_free_bytes(node->device);
}

void vfs_init_everything_is_a_file(void) {
    vfs_mkdir("/dev");
    vfs_mkdir("/proc");
    vfs_mkdir("/sys");
    vfs_mkdir("/tmp");
    vfs_devfs_init();
    vfs_procfs_init();
    vfs_sysfs_init();
}

/*
 * Direkte Erstellung von Pseudo-Nodes in /dev, /proc, /sys
 */
static vfs_node_t* vfs_create_special_node(const char *path, UINT32 type, UINT32 mode, vfs_fs_ops_t *ops, void *priv_data) {
    if (!path || !path[0]) return NULL;

    char canon[256];
    canonicalize_linux_path(path, canon, sizeof(canon));

    char *last_slash = NULL;
    for (char *c = canon; *c; c++) if (*c == '/') last_slash = c;
    if (!last_slash) return NULL;

    *last_slash = '\0';
    const char *parent_path = (last_slash == canon) ? "/" : canon;
    const char *name = last_slash + 1;
    if (!name[0]) return NULL;

    vfs_node_t *parent = vfs_resolve_path(parent_path);
    if (!parent) {
        vfs_mkdir(parent_path);
        parent = vfs_resolve_path(parent_path);
    }
    if (!parent || !vfs_node_is_dir(parent->flags)) return NULL;

    for (vfs_node_t *c = parent->children; c; c = c->next_sibling) {
        if (kstrcasecmp(c->name, name) == 0) {
            c->flags = type;
            c->mode = mode;
            if (ops) c->ops = ops;
            if (priv_data) c->priv_data = priv_data;
            return c;
        }
    }

    vfs_node_t *node = vfs_alloc_node(name, type, parent);
    if (!node) return NULL;
    node->flags = type;
    node->mode = mode;
    node->ops = ops;
    node->priv_data = priv_data;
    return node;
}

vfs_node_t* vfs_create_device_node(const char *path, UINT32 type, UINT32 mode, vfs_fs_ops_t *ops, void *priv_data) {
    return vfs_create_special_node(path, type, mode, ops, priv_data);
}

vfs_node_t* vfs_create_proc_node(const char *path, vfs_fs_ops_t *ops, void *priv_data) {
    return vfs_create_special_node(path, VFS_TYPE_FILE, S_IFREG | 0444, ops, priv_data);
}

vfs_node_t* vfs_create_sys_node(const char *path, vfs_fs_ops_t *ops, void *priv_data) {
    return vfs_create_special_node(path, VFS_TYPE_FILE, S_IFREG | 0444, ops, priv_data);
}

/*
 * FHS + Home unter /home/<username> (niemals festes /home/user).
 * Everything-is-a-file wird immer mit initialisiert.
 */
void vfs_setup_fhs_tree(const char *active_username) {
    const char *fhs_dirs[] = {
        "/bin", "/sbin", "/etc", "/dev", "/proc", "/sys", "/tmp", "/usr", "/var",
        "/home", "/root", "/boot", "/usr/bin", "/usr/share", "/var/log", "/var/run",
        "/mnt", "/opt", "/media"
    };
    int count = (int)(sizeof(fhs_dirs) / sizeof(fhs_dirs[0]));

    for (int i = 0; i < count; i++) {
        vfs_mkdir(fhs_dirs[i]);
    }

    const char *user = (active_username && active_username[0]) ? active_username : g_user_name_active;
    if (!user || !user[0]) user = "admin";

    char home[128];
    vfs_build_home_path(user, home, sizeof(home));
    vfs_mkdir(home);

    const char *sub[] = { "/Desktop", "/Documents", "/Downloads", "/Pictures" };
    for (int s = 0; s < 4; s++) {
        char sdir[160];
        int sp = 0;
        while (home[sp]) { sdir[sp] = home[sp]; sp++; }
        const char *sb = sub[s];
        while (*sb && sp < 159) sdir[sp++] = *sb++;
        sdir[sp] = '\0';
        vfs_mkdir(sdir);
    }

    /* Willkommensdatei auf dem Desktop des echten Benutzers */
    char welcome_file[160];
    int wfp = 0;
    while (home[wfp] && wfp < 130) { welcome_file[wfp] = home[wfp]; wfp++; }
    const char *wsub = "/Desktop/Willkommen.txt";
    while (*wsub && wfp < 159) welcome_file[wfp++] = *wsub++;
    welcome_file[wfp] = '\0';

    char welcome_msg[256];
    int wmp = 0;
    const char *wm1 = "Willkommen bei VeloOS, ";
    while (*wm1) welcome_msg[wmp++] = *wm1++;
    const char *wu = user;
    while (*wu && wmp < 200) welcome_msg[wmp++] = *wu++;
    const char *wm2 = "!\nDas System basiert auf ext4 und dem VFS ('Everything is a file').\n";
    while (*wm2 && wmp < 250) welcome_msg[wmp++] = *wm2++;
    welcome_msg[wmp] = '\0';
    vfs_write_default_file(welcome_file, welcome_msg, (UINT32)wmp);

    /* /root Standardordner falls Home == /root */
    if (kstrcmp(home, "/root") == 0) {
        vfs_mkdir("/root/Desktop");
        vfs_mkdir("/root/Documents");
    }

    static UINT8 kbuf[65536];
    int k_bytes = vfs_read_file("/KERNEL.ELF", kbuf, sizeof(kbuf));
    if (k_bytes > 0) {
        vfs_write_file("/boot/KERNEL.ELF", kbuf, (UINT32)k_bytes);
        vfs_write_file("/boot/BOOTX64.EFI", kbuf, 4096);
    }

    char hostname_line[48];
    int hp = 0;
    const char *hn = (g_pc_name_active[0]) ? g_pc_name_active : "velo-workstation";
    while (hn[hp] && hp < 40) { hostname_line[hp] = hn[hp]; hp++; }
    hostname_line[hp++] = '\n';
    hostname_line[hp] = '\0';
    vfs_write_default_file("/etc/hostname", hostname_line, (UINT32)hp);

    const char *os_release = "NAME=\"VeloOS\"\nVERSION=\"1.0\"\nID=velo\nPRETTY_NAME=\"VeloOS 1.0 (x86_64)\"\n";
    vfs_write_default_file("/etc/os-release", os_release, kstrlen_u32(os_release));

    /* Everything is a file — immer aktiv */
    vfs_init_everything_is_a_file();
}
