#ifndef EXT4_H
#define EXT4_H

#include <stdint.h>
#include "vfs.h"

#define EXT4_SUPER_MAGIC 0xEF53

/* Inode IDs */
#define EXT4_ROOT_INO    2

/* Dateitypen im Verzeichniseintrag */
#define EXT4_FT_REG_FILE 1
#define EXT4_FT_DIR      2

#define EXT4_INODE_EXTENTS_FLAG 0x00080000

typedef struct __attribute__((packed)) {
    UINT32 s_inodes_count;
    UINT32 s_blocks_count_lo;
    UINT32 s_r_blocks_count_lo;
    UINT32 s_free_blocks_count_lo;
    UINT32 s_free_inodes_count;
    UINT32 s_first_data_block;
    UINT32 s_log_block_size;
    UINT32 s_log_cluster_size;
    UINT32 s_blocks_per_group;
    UINT32 s_clusters_per_group;
    UINT32 s_inodes_per_group;
    UINT32 s_mtime;
    UINT32 s_wtime;
    UINT16 s_mnt_count;
    UINT16 s_max_mnt_count;
    UINT16 s_magic;
    UINT16 s_state;
    UINT16 s_errors;
    UINT16 s_minor_rev_level;
    UINT32 s_lastcheck;
    UINT32 s_checkinterval;
    UINT32 s_creator_os;
    UINT32 s_rev_level;
    UINT16 s_def_resuid;
    UINT16 s_def_resgid;
    /* DYNAMIC_REV spezifische Felder */
    UINT32 s_first_ino;
    UINT16 s_inode_size;
    UINT16 s_block_group_nr;
    UINT32 s_feature_compat;
    UINT32 s_feature_incompat;
    UINT32 s_feature_ro_compat;
    UINT8  s_uuid[16];
    char   s_volume_name[16];
    char   s_last_mounted[64];
    UINT32 s_algorithm_usage_bitmap;
    UINT8  s_prealloc_blocks;
    UINT8  s_prealloc_dir_blocks;
    UINT16 s_reserved_gdt_blocks;
    UINT8  s_journal_uuid[16];
    UINT32 s_journal_inum;
    UINT32 s_journal_dev;
    UINT32 s_last_orphan;
    UINT32 s_hash_seed[4];
    UINT8  s_def_hash_version;
    UINT8  s_jnl_backup_type;
    UINT16 s_desc_size;
    UINT32 s_default_mount_opts;
    UINT32 s_first_meta_bg;
    UINT32 s_mkfs_time;
    UINT32 s_jnl_blocks[17];
    UINT32 s_blocks_count_hi;
    UINT32 s_r_blocks_count_hi;
    UINT32 s_free_blocks_count_hi;
    UINT16 s_min_extra_isize;
    UINT16 s_want_extra_isize;
    UINT32 s_flags;
    UINT16 s_raid_stride;
    UINT16 s_mmp_interval;
    UINT64 s_mmp_block;
    UINT32 s_raid_stripe_width;
    UINT8  s_log_groups_per_flex;
    UINT8  s_checksum_type;
    UINT16 s_reserved_pad;
    UINT64 s_kbytes_written;
} ext4_super_block_t;

typedef struct __attribute__((packed)) {
    UINT32 bg_block_bitmap_lo;
    UINT32 bg_inode_bitmap_lo;
    UINT32 bg_inode_table_lo;
    UINT16 bg_free_blocks_count_lo;
    UINT16 bg_free_inodes_count_lo;
    UINT16 bg_used_dirs_count_lo;
    UINT16 bg_flags;
    UINT32 bg_exclude_bitmap_lo;
    UINT16 bg_block_bitmap_csum_lo;
    UINT16 bg_inode_bitmap_csum_lo;
    UINT16 bg_itable_unused_lo;
    UINT16 bg_checksum;
    /* 64-bit Felder (wenn desc_size >= 64) */
    UINT32 bg_block_bitmap_hi;
    UINT32 bg_inode_bitmap_hi;
    UINT32 bg_inode_table_hi;
    UINT16 bg_free_blocks_count_hi;
    UINT16 bg_free_inodes_count_hi;
    UINT16 bg_used_dirs_count_hi;
    UINT16 bg_itable_unused_hi;
    UINT32 bg_exclude_bitmap_hi;
    UINT16 bg_block_bitmap_csum_hi;
    UINT16 bg_inode_bitmap_csum_hi;
    UINT32 bg_reserved;
} ext4_group_desc_t;

typedef struct __attribute__((packed)) {
    UINT16 i_mode;
    UINT16 i_uid;
    UINT32 i_size_lo;
    UINT32 i_atime;
    UINT32 i_ctime;
    UINT32 i_mtime;
    UINT32 i_dtime;
    UINT16 i_gid;
    UINT16 i_links_count;
    UINT32 i_blocks_lo;
    UINT32 i_flags;
    UINT32 i_osd1;
    UINT32 i_block[15]; /* 60 Bytes: Entweder direkte/indirekte Blöcke oder Extent Tree Header */
    UINT32 i_generation;
    UINT32 i_file_acl_lo;
    UINT32 i_size_high;
    UINT32 i_obso_faddr;
    UINT16 i_osd2[12];
    UINT16 i_extra_isize;
    UINT16 i_checksum_hi;
    UINT32 i_ctime_extra;
    UINT32 i_mtime_extra;
    UINT32 i_atime_extra;
    UINT32 i_crtime;
    UINT32 i_crtime_extra;
    UINT32 i_version_hi;
} ext4_inode_t;

/* Ext4 Extent Structures */
typedef struct __attribute__((packed)) {
    UINT16 eh_magic;      /* 0xF30A */
    UINT16 eh_entries;
    UINT16 eh_max;
    UINT16 eh_depth;
    UINT32 eh_generation;
} ext4_extent_header_t;

typedef struct __attribute__((packed)) {
    UINT32 ee_block;      /* Erster logischer Block */
    UINT16 ee_len;        /* Anzahl der Blöcke */
    UINT16 ee_start_hi;   /* Physischer Block (High 16 bits) */
    UINT32 ee_start_lo;   /* Physischer Block (Low 32 bits) */
} ext4_extent_t;

typedef struct __attribute__((packed)) {
    UINT32 ei_block;      /* Bis zu welchem Block dieser Index gilt */
    UINT32 ei_leaf_lo;    /* Untergeordneter Knoten / Blatt */
    UINT16 ei_leaf_hi;
    UINT16 ei_unused;
} ext4_extent_idx_t;

typedef struct __attribute__((packed)) {
    UINT32 inode;
    UINT16 rec_len;
    UINT8  name_len;
    UINT8  file_type;
    char   name[255];
} ext4_dir_entry_2_t;

/* VFS Interface Treiber */
extern vfs_fs_ops_t g_ext4_fs_ops;

#endif /* EXT4_H */