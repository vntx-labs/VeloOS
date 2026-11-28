#include "ext4.h"
#include "vfs.h"
#include "ahci.h"
#include "ramdisk.h"
#include "klib.h"
#include <stddef.h>

extern void klog(const char *s);
extern void klog_hex(UINT64 val);

typedef struct {
    int in_use;
    void *device;
    UINT32 lba_offset;
    ext4_super_block_t sb;
    UINT32 block_size;
    UINT32 sectors_per_block;
    UINT32 group_desc_count;
    UINT32 desc_size;
} ext4_mount_info_t;

static ext4_mount_info_t g_ext4_mounts[4];

static UINT8 g_ext4_dma_buf[4096] __attribute__((aligned(4096)));
static UINT8 g_ext4_inode_buf[4096] __attribute__((aligned(4096)));
static UINT8 g_ext4_dir_buf[4096] __attribute__((aligned(4096)));

static int ext4_read_sectors(void *device, UINT32 lba_low, UINT32 lba_high, UINT32 count, void *buf) {
    if (device && device == ramdisk_get_device()) {
        return ramdisk_read_sector(device, lba_low, lba_high, count, buf);
    }
    return read_sata_sector(device, lba_low, lba_high, count, buf);
}

static int ext4_write_sectors(void *device, UINT32 lba_low, UINT32 lba_high, UINT32 count, void *buf) {
    if (device && device == ramdisk_get_device()) {
        return ramdisk_write_sector(device, lba_low, lba_high, count, buf);
    }
    return write_sata_sector(device, lba_low, lba_high, count, buf);
}

static int read_disk_blocks(ext4_mount_info_t *fs, UINT64 block_num, UINT32 count, void *buf) {
    UINT64 lba = fs->lba_offset + (block_num * fs->sectors_per_block);
    UINT32 total_sectors = count * fs->sectors_per_block;
    return ext4_read_sectors(fs->device, (UINT32)(lba & 0xFFFFFFFF), (UINT32)(lba >> 32), total_sectors, buf);
}

static int write_disk_blocks(ext4_mount_info_t *fs, UINT64 block_num, UINT32 count, const void *buf) {
    UINT64 lba = fs->lba_offset + (block_num * fs->sectors_per_block);
    UINT32 total_sectors = count * fs->sectors_per_block;
    return ext4_write_sectors(fs->device, (UINT32)(lba & 0xFFFFFFFF), (UINT32)(lba >> 32), total_sectors, (void*)buf);
}

static int ext4_read_group_desc(ext4_mount_info_t *fs, UINT32 group_idx, ext4_group_desc_t *out_desc) {
    UINT64 desc_block = (fs->block_size == 1024) ? 2 : 1;
    UINT32 offset_in_bytes = group_idx * fs->desc_size;
    UINT64 target_block = desc_block + (offset_in_bytes / fs->block_size);
    UINT32 block_offset = offset_in_bytes % fs->block_size;

    if (!read_disk_blocks(fs, target_block, 1, g_ext4_dma_buf)) return 0;
    memcpy(out_desc, g_ext4_dma_buf + block_offset, fs->desc_size);
    return 1;
}

static int ext4_read_inode(ext4_mount_info_t *fs, UINT32 inode_nr, ext4_inode_t *out_inode) {
    if (inode_nr == 0) return 0;
    UINT32 group = (inode_nr - 1) / fs->sb.s_inodes_per_group;
    UINT32 index = (inode_nr - 1) % fs->sb.s_inodes_per_group;

    ext4_group_desc_t gd;
    if (!ext4_read_group_desc(fs, group, &gd)) return 0;

    UINT64 itable_block = gd.bg_inode_table_lo;
    if (fs->desc_size >= 64) {
        itable_block |= ((UINT64)gd.bg_inode_table_hi << 32);
    }

    UINT32 inode_size = fs->sb.s_inode_size;
    UINT64 block = itable_block + ((index * inode_size) / fs->block_size);
    UINT32 offset = (index * inode_size) % fs->block_size;

    if (!read_disk_blocks(fs, block, 1, g_ext4_inode_buf)) return 0;
    memcpy(out_inode, g_ext4_inode_buf + offset, sizeof(ext4_inode_t));
    return 1;
}

static int ext4_write_inode(ext4_mount_info_t *fs, UINT32 inode_nr, const ext4_inode_t *in_inode) {
    if (inode_nr == 0) return 0;
    UINT32 group = (inode_nr - 1) / fs->sb.s_inodes_per_group;
    UINT32 index = (inode_nr - 1) % fs->sb.s_inodes_per_group;

    ext4_group_desc_t gd;
    if (!ext4_read_group_desc(fs, group, &gd)) return 0;

    UINT64 itable_block = gd.bg_inode_table_lo;
    if (fs->desc_size >= 64) {
        itable_block |= ((UINT64)gd.bg_inode_table_hi << 32);
    }

    UINT32 inode_size = fs->sb.s_inode_size;
    UINT64 block = itable_block + ((index * inode_size) / fs->block_size);
    UINT32 offset = (index * inode_size) % fs->block_size;

    if (!read_disk_blocks(fs, block, 1, g_ext4_inode_buf)) return 0;
    memcpy(g_ext4_inode_buf + offset, in_inode, sizeof(ext4_inode_t));
    return write_disk_blocks(fs, block, 1, g_ext4_inode_buf);
}

static UINT64 ext4_find_extent_block(ext4_mount_info_t *fs, ext4_extent_header_t *hdr, UINT32 target_block) {
    if (hdr->eh_magic != 0xF30A) return 0;

    if (hdr->eh_depth == 0) {
        ext4_extent_t *ext = (ext4_extent_t*)(hdr + 1);
        for (int i = 0; i < hdr->eh_entries; i++) {
            if (target_block >= ext[i].ee_block && target_block < (ext[i].ee_block + ext[i].ee_len)) {
                UINT64 pblock = ((UINT64)ext[i].ee_start_hi << 32) | ext[i].ee_start_lo;
                return pblock + (target_block - ext[i].ee_block);
            }
        }
        return 0;
    } else {
        ext4_extent_idx_t *idx = (ext4_extent_idx_t*)(hdr + 1);
        for (int i = 0; i < hdr->eh_entries; i++) {
            if (i == hdr->eh_entries - 1 || target_block < idx[i + 1].ei_block) {
                UINT64 child_block = ((UINT64)idx[i].ei_leaf_hi << 32) | idx[i].ei_leaf_lo;
                if (!read_disk_blocks(fs, child_block, 1, g_ext4_dma_buf)) return 0;
                return ext4_find_extent_block(fs, (ext4_extent_header_t*)g_ext4_dma_buf, target_block);
            }
        }
    }
    return 0;
}

static UINT64 ext4_bmap(ext4_mount_info_t *fs, ext4_inode_t *inode, UINT32 logical_block) {
    if (inode->i_flags & EXT4_INODE_EXTENTS_FLAG) {
        ext4_extent_header_t *hdr = (ext4_extent_header_t*)inode->i_block;
        return ext4_find_extent_block(fs, hdr, logical_block);
    }
    if (logical_block < 12) {
        return inode->i_block[logical_block];
    }
    return 0;
}

static int ext4_lookup_dir(ext4_mount_info_t *fs, ext4_inode_t *dir_inode, const char *name, UINT32 *out_ino) {
    UINT64 file_size = ((UINT64)dir_inode->i_size_high << 32) | dir_inode->i_size_lo;
    UINT32 blocks = (file_size + fs->block_size - 1) / fs->block_size;

    for (UINT32 b = 0; b < blocks; b++) {
        UINT64 pblock = ext4_bmap(fs, dir_inode, b);
        if (pblock == 0) continue;

        if (!read_disk_blocks(fs, pblock, 1, g_ext4_dir_buf)) return 0;

        UINT32 offset = 0;
        while (offset < fs->block_size) {
            ext4_dir_entry_2_t *entry = (ext4_dir_entry_2_t*)(g_ext4_dir_buf + offset);
            if (entry->rec_len == 0) break;

            if (entry->inode != 0) {
                int match = 1;
                for (int i = 0; i < entry->name_len; i++) {
                    char c1 = name[i];
                    char c2 = entry->name[i];
                    if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
                    if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
                    if (c1 != c2) { match = 0; break; }
                }
                if (match && name[entry->name_len] == '\0') {
                    if (out_ino) *out_ino = entry->inode;
                    return 1;
                }
            }
            offset += entry->rec_len;
        }
    }
    return 0;
}

static int ext4_vfs_mount(void *device, vfs_node_t *root_out) {
    ext4_mount_info_t tmp_fs;
    memset(&tmp_fs, 0, sizeof(tmp_fs));
    tmp_fs.in_use = 1;
    tmp_fs.device = device;
    tmp_fs.lba_offset = 0;

    if (!ext4_read_sectors(device, 0, 0, 1, g_ext4_dma_buf)) return 0;

    if (g_ext4_dma_buf[510] == 0x55 && g_ext4_dma_buf[511] == 0xAA) {
        if (g_ext4_dma_buf[450] == 0xEE) {
            UINT8 gpt_hdr[512];
            if (ext4_read_sectors(device, 1, 0, 1, gpt_hdr) &&
                memcmp(gpt_hdr, "EFI PART", 8) == 0) {
                UINT64 entries_lba = *(UINT64 *)&gpt_hdr[72];
                UINT32 num_entries = *(UINT32 *)&gpt_hdr[80];
                UINT32 entry_size = *(UINT32 *)&gpt_hdr[84];
                if (entry_size >= 128 && entry_size <= 512) {
                    UINT32 entries_per_sec = 512 / entry_size;
                    if (num_entries > 32) num_entries = 32;
                    for (UINT32 e = 0; e < num_entries && tmp_fs.lba_offset == 0; e++) {
                        UINT64 sec = entries_lba + (e / entries_per_sec);
                        UINT32 off = (e % entries_per_sec) * entry_size;
                        UINT8 gpt_sec[512];
                        if (!ext4_read_sectors(device, (UINT32)sec, (UINT32)(sec >> 32), 1, gpt_sec)) break;
                        UINT64 first_lba = *(UINT64 *)&gpt_sec[off + 32];
                        UINT64 last_lba  = *(UINT64 *)&gpt_sec[off + 40];
                        if (first_lba > 0 && last_lba > first_lba + 4) {
                            UINT8 sb_probe[1024];
                            UINT64 sb_lba = first_lba + 2;
                            if (ext4_read_sectors(device, (UINT32)sb_lba, (UINT32)(sb_lba >> 32), 2, sb_probe)) {
                                ext4_super_block_t *probe = (ext4_super_block_t *)sb_probe;
                                if (probe->s_magic == EXT4_SUPER_MAGIC) {
                                    tmp_fs.lba_offset = (UINT32)first_lba;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        } else {
            for (int p = 0; p < 4; p++) {
                UINT8 *part = &g_ext4_dma_buf[446 + p * 16];
                UINT8 type = part[4];
                UINT32 part_lba = *(UINT32*)&part[8];
                if (type == 0x83 && part_lba > 0) {
                    tmp_fs.lba_offset = part_lba;
                    break;
                }
            }
        }
    }

    if (!ext4_read_sectors(device, tmp_fs.lba_offset + 2, 0, 2, g_ext4_dma_buf)) return 0;
    memcpy(&tmp_fs.sb, g_ext4_dma_buf, sizeof(ext4_super_block_t));

    if (tmp_fs.sb.s_magic != EXT4_SUPER_MAGIC) return 0;
    if (tmp_fs.sb.s_log_block_size > 2) return 0;

    tmp_fs.block_size = 1024U << tmp_fs.sb.s_log_block_size;
    tmp_fs.sectors_per_block = tmp_fs.block_size / 512;
    tmp_fs.desc_size = (tmp_fs.sb.s_feature_incompat & 0x40) ? tmp_fs.sb.s_desc_size : 32;
    if (tmp_fs.desc_size < 32) tmp_fs.desc_size = 32;

    int slot = 0;
    if (root_out && root_out->parent != NULL) {
        slot = -1;
        for (int i = 1; i < 4; i++) {
            if (g_ext4_mounts[i].in_use && g_ext4_mounts[i].device == device) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            for (int i = 1; i < 4; i++) {
                if (!g_ext4_mounts[i].in_use) {
                    slot = i;
                    break;
                }
            }
        }
        if (slot < 0) slot = 1;
    }

    g_ext4_mounts[slot] = tmp_fs;

    root_out->inode = EXT4_ROOT_INO;
    root_out->flags = VFS_TYPE_DIR;
    root_out->device = &g_ext4_mounts[slot];
    root_out->ops = &g_ext4_fs_ops;
    return 1;
}

static int ext4_vfs_read(vfs_node_t *node, UINT64 offset, void *buffer, UINT32 size) {
    if (!node || !buffer || size == 0) return 0;
    ext4_mount_info_t *fs = (ext4_mount_info_t*)node->device;
    if (!fs) fs = &g_ext4_mounts[0];

    ext4_inode_t inode;
    if (!ext4_read_inode(fs, node->inode, &inode)) return -1;

    UINT64 file_size = ((UINT64)inode.i_size_high << 32) | inode.i_size_lo;
    if (offset >= file_size) return 0;

    UINT32 to_read = size;
    if (offset + to_read > file_size) to_read = (UINT32)(file_size - offset);

    UINT8 *out = (UINT8*)buffer;
    UINT32 bytes_read = 0;

    while (bytes_read < to_read) {
        UINT64 cur_offset = offset + bytes_read;
        UINT32 logical_block = cur_offset / fs->block_size;
        UINT32 blk_off = cur_offset % fs->block_size;

        UINT64 pblock = ext4_bmap(fs, &inode, logical_block);
        if (pblock == 0) {
            memset(g_ext4_dma_buf, 0, fs->block_size);
        } else {
            if (!read_disk_blocks(fs, pblock, 1, g_ext4_dma_buf)) break;
        }

        UINT32 chunk = fs->block_size - blk_off;
        if (chunk > (to_read - bytes_read)) chunk = to_read - bytes_read;

        memcpy(out + bytes_read, g_ext4_dma_buf + blk_off, chunk);
        bytes_read += chunk;
    }

    return (int)bytes_read;
}

static int ext4_vfs_write(vfs_node_t *node, UINT64 offset, const void *buffer, UINT32 size) {
    if (!node || (!buffer && size > 0)) return -1;
    ext4_mount_info_t *fs = (ext4_mount_info_t*)node->device;
    if (!fs) fs = &g_ext4_mounts[0];

    ext4_inode_t inode;
    if (!ext4_read_inode(fs, node->inode, &inode)) return -1;

    UINT64 cur_file_sz = ((UINT64)inode.i_size_high << 32) | inode.i_size_lo;
    if (size == 0) {
        if (offset == 0 && cur_file_sz > 0) {
            inode.i_size_lo = 0;
            inode.i_size_high = 0;
            if (!ext4_write_inode(fs, node->inode, &inode)) return -1;
            node->size = 0;
        }
        return 0;
    }

    const UINT8 *in = (const UINT8*)buffer;
    UINT32 bytes_written = 0;

    while (bytes_written < size) {
        UINT64 cur_offset = offset + bytes_written;
        UINT32 logical_block = cur_offset / fs->block_size;
        UINT32 blk_off = cur_offset % fs->block_size;

        UINT64 pblock = ext4_bmap(fs, &inode, logical_block);
        if (pblock == 0) break;

        if (!read_disk_blocks(fs, pblock, 1, g_ext4_dma_buf)) break;

        UINT32 chunk = fs->block_size - blk_off;
        if (chunk > (size - bytes_written)) chunk = size - bytes_written;

        memcpy(g_ext4_dma_buf + blk_off, in + bytes_written, chunk);

        if (!write_disk_blocks(fs, pblock, 1, g_ext4_dma_buf)) break;

        bytes_written += chunk;
    }

    UINT64 new_sz = offset + bytes_written;
    if ((offset == 0 && bytes_written == size && new_sz != cur_file_sz) ||
        new_sz > cur_file_sz) {
        inode.i_size_lo = (UINT32)(new_sz & 0xFFFFFFFF);
        inode.i_size_high = (UINT32)(new_sz >> 32);
        if (!ext4_write_inode(fs, node->inode, &inode)) return -1;
        node->size = new_sz;
    }

    return (int)bytes_written;
}

static int ext4_vfs_unlink(vfs_node_t *parent, const char *name) {
    if (!parent || !name) return 0;
    ext4_mount_info_t *fs = (ext4_mount_info_t*)parent->device;
    if (!fs) fs = &g_ext4_mounts[0];

    ext4_inode_t dir_inode;
    if (!ext4_read_inode(fs, parent->inode, &dir_inode)) return 0;

    UINT64 file_size = ((UINT64)dir_inode.i_size_high << 32) | dir_inode.i_size_lo;
    UINT32 blocks = (file_size + fs->block_size - 1) / fs->block_size;

    for (UINT32 b = 0; b < blocks; b++) {
        UINT64 pblock = ext4_bmap(fs, &dir_inode, b);
        if (pblock == 0) continue;

        if (!read_disk_blocks(fs, pblock, 1, g_ext4_dir_buf)) return 0;

        UINT32 offset = 0;
        while (offset < fs->block_size) {
            ext4_dir_entry_2_t *entry = (ext4_dir_entry_2_t*)(g_ext4_dir_buf + offset);
            if (entry->rec_len == 0) break;

            if (entry->inode != 0) {
                int match = 1;
                for (int i = 0; i < entry->name_len; i++) {
                    char c1 = name[i];
                    char c2 = entry->name[i];
                    if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
                    if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
                    if (c1 != c2) { match = 0; break; }
                }
                if (match && name[entry->name_len] == '\0') {
                    entry->inode = 0;
                    write_disk_blocks(fs, pblock, 1, g_ext4_dir_buf);
                    return 1;
                }
            }
            offset += entry->rec_len;
        }
    }
    return 0;
}

static int ext4_vfs_readdir(vfs_node_t *dir, UINT32 index, VeloDirEntry *entry_out) {
    if (!dir || !entry_out) return 0;
    ext4_mount_info_t *fs = (ext4_mount_info_t*)dir->device;
    if (!fs) fs = &g_ext4_mounts[0];

    ext4_inode_t inode;
    if (!ext4_read_inode(fs, dir->inode, &inode)) return 0;

    UINT64 file_size = ((UINT64)inode.i_size_high << 32) | inode.i_size_lo;
    UINT32 blocks = (file_size + fs->block_size - 1) / fs->block_size;

    UINT32 current_idx = 0;
    for (UINT32 b = 0; b < blocks; b++) {
        UINT64 pblock = ext4_bmap(fs, &inode, b);
        if (pblock == 0) continue;

        if (!read_disk_blocks(fs, pblock, 1, g_ext4_dir_buf)) break;

        UINT32 offset = 0;
        while (offset < fs->block_size) {
            ext4_dir_entry_2_t *entry = (ext4_dir_entry_2_t*)(g_ext4_dir_buf + offset);
            if (entry->rec_len == 0) break;

            if (entry->inode != 0) {
                if (current_idx == index) {
                    int copy_len = entry->name_len < 63 ? entry->name_len : 63;
                    memcpy(entry_out->name, entry->name, copy_len);
                    entry_out->name[copy_len] = '\0';
                    entry_out->inode = entry->inode;

                    ext4_inode_t sub_node;
                    if (ext4_read_inode(fs, entry->inode, &sub_node)) {
                        entry_out->size = sub_node.i_size_lo;
                        entry_out->is_dir = (sub_node.i_mode & S_IFDIR) ? 1 : 0;
                    }
                    return 1;
                }
                current_idx++;
            }
            offset += entry->rec_len;
        }
    }
    return 0;
}

static vfs_node_t* ext4_vfs_lookup(vfs_node_t *parent, const char *name) {
    if (!parent || !name) return NULL;
    ext4_mount_info_t *fs = (ext4_mount_info_t*)parent->device;
    if (!fs) fs = &g_ext4_mounts[0];

    ext4_inode_t pinode;
    if (!ext4_read_inode(fs, parent->inode, &pinode)) return NULL;

    UINT32 child_ino = 0;
    if (!ext4_lookup_dir(fs, &pinode, name, &child_ino)) return NULL;

    ext4_inode_t cinode;
    if (!ext4_read_inode(fs, child_ino, &cinode)) return NULL;

    UINT32 flags = (cinode.i_mode & S_IFDIR) ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    vfs_node_t *node = vfs_alloc_node(name, flags, parent);
    if (!node) return NULL;

    node->inode = child_ino;
    node->size = ((UINT64)cinode.i_size_high << 32) | cinode.i_size_lo;
    node->mode = cinode.i_mode;
    node->device = fs;
    node->ops = &g_ext4_fs_ops;
    return node;
}

static UINT64 ext4_vfs_get_free_bytes(void *device) {
    ext4_mount_info_t *fs = (ext4_mount_info_t*)device;
    if (!fs) fs = &g_ext4_mounts[0];

    UINT64 free_blocks = fs->sb.s_free_blocks_count_lo;
    if (fs->sb.s_feature_incompat & 0x80) {
        free_blocks |= ((UINT64)fs->sb.s_free_blocks_count_hi << 32);
    }
    return free_blocks * (UINT64)fs->block_size;
}

vfs_fs_ops_t g_ext4_fs_ops = {
    .mount = ext4_vfs_mount,
    .read = ext4_vfs_read,
    .write = ext4_vfs_write,
    .create = NULL,
    .mkdir = NULL,
    .unlink = ext4_vfs_unlink,
    .readdir = ext4_vfs_readdir,
    .lookup = ext4_vfs_lookup,
    .get_free_bytes = ext4_vfs_get_free_bytes
};