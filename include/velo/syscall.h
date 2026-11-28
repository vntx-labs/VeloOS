#ifndef _VELO_USER_SYSCALL_H
#define _VELO_USER_SYSCALL_H

#include <stdint.h>
#include <velo/datetime.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
#endif

/* =========================================================================
 * VELOOS STANDARD SYSCALL NUMMERN
 * ========================================================================= */
#define SYS_EXIT                1
#define SYS_CREATE_WINDOW       2
#define SYS_CLEAR_WINDOW        3
#define SYS_DRAW_RECT           4
#define SYS_DRAW_TEXT           5
#define SYS_GET_EVENT           6
#define SYS_MARK_DIRTY          7
#define SYS_HEAP_ALLOC          8
#define SYS_READ_FILE           9
#define SYS_WRITE_FILE          10
#define SYS_LIST_FILES          11
#define SYS_EXEC_APP            12
#define SYS_DRAW_RECT_COL       13
#define SYS_DRAW_GRADIENT       14
#define SYS_DRAW_TEXT_COL       15
#define SYS_GET_WIN_SIZE        16
#define SYS_GET_SYSINFO         17
#define SYS_GET_DRIVE_INFO      18
#define SYS_SOCKET_OPEN         19
#define SYS_SOCKET_SEND         20
#define SYS_SOCKET_RECV         21
#define SYS_SOCKET_CLOSE        22
#define SYS_HTTP_GET            23
#define SYS_HTTP_ASYNC_START    24
#define SYS_HTTP_ASYNC_POLL     25
#define SYS_DNS_RESOLVE         26
#define SYS_TASK_SLEEP          27
#define SYS_TASK_YIELD          28
#define SYS_DELETE_FILE         29
#define SYS_COPY_FILE           30
#define SYS_MOVE_FILE           31
#define SYS_MKDIR               32
#define SYS_RENAME_FILE         33
#define SYS_DRAW_ICON           34
#define SYS_DRAW_BUTTON         35
#define SYS_DRAW_STORAGE_BAR    36
#define SYS_DRAW_COMMAND_BAR    37
#define SYS_DRAW_SIDEBAR_ITM    38
#define SYS_DRAW_NAV_BTN        39
#define SYS_DRAW_ADDR_BAR       40
#define SYS_DRAW_SEARCHBOX      41
#define SYS_DRAW_DIALOG         42
#define SYS_SET_CURSOR          43
#define SYS_FLUSH_GUI_MAP       44
#define SYS_KILL_TASK           45
#define SYS_SYSTEM_REBOOT       46
#define SYS_SYSTEM_SHUTDOWN     47
#define SYS_GET_TASKS           48
#define SYS_CLONE_DISK          49
#define SYS_FINALIZE_SETUP      54
#define SYS_EXEC_APP_TTY        55
#define SYS_SET_TTY             56
#define SYS_GET_CURRENT_TTY     57
#define SYS_AUTHENTICATE        58
#define SYS_DRAW_TEXT_SCALE     59
#define SYS_DESKTOP_READY       60
#define SYS_GET_DATETIME        61
#define SYS_DRAW_TEXT_PSF       62

/* Display & Compositor */
#define SYS_SWAP_BUFFERS        50
#define SYS_POLL_MOUSE          51
#define SYS_POLL_KEYBOARD       52
#define SYS_WM_DISPATCH_EVENT   53

/* POSIX File Descriptor Erweiterungen */
#define SYS_open                100
#define SYS_close               101
#define SYS_lseek               102
#define SYS_stat                103
#define SYS_uname               104
#define SYS_getpid              105

/* POSIX Standard-Aliase */
#define SYS_exit                SYS_EXIT
#define SYS_read                SYS_READ_FILE
#define SYS_write               SYS_WRITE_FILE
#define SYS_execve              SYS_EXEC_APP
#define SYS_nanosleep           SYS_TASK_SLEEP
#define SYS_unlink              SYS_DELETE_FILE
#define SYS_mkdir               SYS_MKDIR

/* Dynamic loading syscalls */
#define SYS_DYNAMIC_LOAD        106
#define SYS_DYNAMIC_UNLOAD      107
#define SYS_DYNAMIC_SYMBOL      108

/* Event Typen */
#define VELO_EV_CLICK       1
#define VELO_EV_KEY         2
#define VELO_EV_SCROLL      3
#define VELO_EV_RESIZE      4
#define VELO_EV_RCLICK      5
#define VELO_EV_MOUSEUP     6
#define VELO_EV_MOUSEDOWN   7
#define VELO_EV_MOUSEMOVE   8

/* =========================================================================
 * NAVIGATIONSTASTEN & STRG-SHORTCUTS
 * ========================================================================= */
 #define KEY_SUPER       ((char)0x80)
 #define KEY_F1          ((char)0x81)
 #define KEY_F2          ((char)0x89)
 #define KEY_F3          ((char)0x8A)
 #define KEY_F4          ((char)0x8B)
 #define KEY_F5          ((char)0x8C)
 #define KEY_F6          ((char)0x8D)
 #define KEY_F7          ((char)0x8E)
 #define KEY_F8          ((char)0x8F)
 #define KEY_F2          ((char)0x89)
 #define KEY_F3          ((char)0x8A)
 #define KEY_F4          ((char)0x8B)
 #define KEY_F5          ((char)0x8C)
 #define KEY_F6          ((char)0x8D)
 #define KEY_F7          ((char)0x8E)
 #define KEY_F8          ((char)0x8F)
 #define KEY_ESC         ((char)0x1B)
 #define KEY_UP          ((char)0x82)
 #define KEY_DOWN        ((char)0x83)
 #define KEY_LEFT        ((char)0x84)
 #define KEY_RIGHT       ((char)0x85)
 #define KEY_HOME        ((char)0x86)
 #define KEY_END         ((char)0x87)
 #define KEY_DELETE      ((char)0x88)

 #define VELO_CHAR_EURO  0x9F
 static inline int velo_is_printable_char(int c) {
     unsigned char ch = (unsigned char)c;
     return (ch >= 0x20 && ch <= 0x7E) || ch >= 0xA0 ||
            ch == VELO_CHAR_EURO;
 }
 
 /* Strg-Tastaturkombinationen (ASCII 1 bis 26) */
 #define KEY_CTRL_A      ((char)0x01)
 #define KEY_CTRL_B      ((char)0x02)
 #define KEY_CTRL_C      ((char)0x03)
 #define KEY_CTRL_F      ((char)0x06)
 #define KEY_CTRL_N      ((char)0x0E)
 #define KEY_CTRL_O      ((char)0x0F)
 #define KEY_CTRL_S      ((char)0x13)
 #define KEY_CTRL_V      ((char)0x16)
 #define KEY_CTRL_X      ((char)0x18)
 #define KEY_CTRL_Y      ((char)0x19)
 #define KEY_CTRL_Z      ((char)0x1A)
 
 /* Icon-Typen (synchron mit icons.h) */
 #ifndef VELO_ICON_PC
 #define VELO_ICON_PC      1
 #define VELO_ICON_FOLDER  2
 #define VELO_ICON_DOC     3
 #define VELO_ICON_UNKNOWN 4
 #define VELO_ICON_APP     5
 #endif

/* HTTP Status-Codes für den Browser */
#define HTTP_STATUS_IDLE    0
#define HTTP_STATUS_PENDING 1
#define HTTP_STATUS_READY   2
#define HTTP_STATUS_ERROR   3

/* =========================================================================
 * VFS- & DATEI-STRUKTUREN
 * ========================================================================= */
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

typedef struct {
    int type;
    int x;
    int y;
    char key;
    int scroll_x;
    int scroll_y;
} UserEvent;

typedef UserEvent velo_event_t;

typedef struct {
    char cpu_brand[49];
    char user_name[32];
    char pc_name[32];
    char home_dir[64];
    UINT64 total_ram_mb;
} VeloSysInfo;

typedef struct {
    char model[41];
    char label[8];
    UINT64 total_bytes;
    UINT64 free_bytes;
    int is_removable;
} VeloDriveInfo;

typedef struct {
    int pid;
    int state;
    char name[32];
    UINT32 cpu_ticks;
    int is_user;
} VeloTaskInfo;

typedef struct {
    int type;
    int x, y, w, h;
    UINT32 color;
    char text[64];
} VeloDrawCommand;

struct stat {
    UINT64 st_dev;
    UINT64 st_ino;
    UINT32 st_mode;
    UINT32 st_nlink;
    UINT32 st_uid;
    UINT32 st_gid;
    UINT64 st_rdev;
    INT64  st_size;
    INT64  st_blksize;
    INT64  st_blocks;
    INT64  st_atime;
    INT64  st_mtime;
    INT64  st_ctime;
};

struct utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

/* =========================================================================
 * INLINE SYSCALL HELFER (FÜR LIBC & APPS)
 * ========================================================================= */
static inline UINT64 velo_syscall(UINT64 num, UINT64 a1, UINT64 a2, UINT64 a3, UINT64 a4) {
    UINT64 ret;
    __asm__ volatile(
        "movq %1, %%rax\n\t"
        "movq %2, %%rdi\n\t"
        "movq %3, %%rsi\n\t"
        "movq %4, %%rdx\n\t"
        "movq %5, %%r10\n\t"
        "int $0x80\n\t"
        "movq %%rax, %0\n\t"
        : "=r"(ret)
        : "r"(num), "r"(a1), "r"(a2), "r"(a3), "r"(a4)
        : "rax", "rdi", "rsi", "rdx", "r10", "rcx", "r11", "memory"
    );
    return ret;
}

static inline int velo_read_file(const char *path, void *buf, UINT32 max_len) {
    return (int)velo_syscall(SYS_READ_FILE, (UINT64)path, (UINT64)buf, (UINT64)max_len, 0);
}

static inline int velo_write_file(const char *path, const void *buf, UINT32 len) {
    return (int)velo_syscall(SYS_WRITE_FILE, (UINT64)path, (UINT64)buf, (UINT64)len, 0);
}

static inline int velo_delete_file(const char *path) {
    return (int)velo_syscall(SYS_DELETE_FILE, (UINT64)path, 0, 0, 0);
}

static inline int velo_mkdir(const char *path) {
    return (int)velo_syscall(SYS_MKDIR, (UINT64)path, 0, 0, 0);
}

static inline int velo_finalize_setup(const void *cfg, UINT32 cfg_size) {
    return (int)velo_syscall(SYS_FINALIZE_SETUP, (UINT64)cfg, (UINT64)cfg_size, 0, 0);
}

static inline int velo_list_dir(const char *path, VeloDirEntry *entries, int max_entries) {
    return (int)velo_syscall(SYS_LIST_FILES, (UINT64)path, (UINT64)entries, (UINT64)max_entries, 0);
}

static inline int velo_http_async_start(const char *url) {
    return (int)velo_syscall(SYS_HTTP_ASYNC_START, (UINT64)url, 0, 0, 0);
}

static inline int velo_http_async_poll(char *out_buf, int max_len, int *out_status, int *out_bytes) {
    return (int)velo_syscall(SYS_HTTP_ASYNC_POLL, (UINT64)out_buf, (UINT64)max_len, (UINT64)out_status, (UINT64)out_bytes);
}

/* =========================================================================
 * EXPLORER- & SYSTEM-HELFERFUNKTIONEN (INLINE)
 * ========================================================================= */
/* Index 0 ist das Quell-/Systemlaufwerk; 1 bis 4 sind geeignete Installationsziele. */
 static inline int velo_get_drive_info(int idx, VeloDriveInfo *info) {
    return (int)velo_syscall(SYS_GET_DRIVE_INFO, (UINT64)idx, (UINT64)info, 0, 0);
}

static inline int velo_create_file(const char *path) {
    char empty = '\0';
    return (int)velo_syscall(SYS_WRITE_FILE, (UINT64)path, (UINT64)&empty, 0, 0);
}

static inline int velo_rename_file(const char *old_p, const char *new_p) {
    return (int)velo_syscall(SYS_RENAME_FILE, (UINT64)old_p, (UINT64)new_p, 0, 0);
}

static inline int velo_copy_file(const char *src, const char *dst) {
    return (int)velo_syscall(SYS_COPY_FILE, (UINT64)src, (UINT64)dst, 0, 0);
}

static inline int velo_move_file(const char *src, const char *dst) {
    return (int)velo_syscall(SYS_MOVE_FILE, (UINT64)src, (UINT64)dst, 0, 0);
}

static inline int velo_exec(const char *path) {
    return (int)velo_syscall(SYS_EXEC_APP, (UINT64)path, 0, 0, 0);
}

static inline int velo_exec_on_tty(const char *path, int tty_id) {
    return (int)velo_syscall(SYS_EXEC_APP_TTY, (UINT64)path, (UINT64)tty_id, 0, 0);
}

static inline int velo_set_tty(int tty_id) {
    return (int)velo_syscall(SYS_SET_TTY, (UINT64)tty_id, 0, 0, 0);
}

static inline int velo_get_current_tty(void) {
    return (int)velo_syscall(SYS_GET_CURRENT_TTY, 0, 0, 0, 0);
}

static inline int velo_get_sysinfo(VeloSysInfo *info) {
    return (int)velo_syscall(SYS_GET_SYSINFO, (UINT64)info, 0, 0, 0);
}

static inline int velo_get_datetime(VeloDateTime *time) {
    return (int)velo_syscall(SYS_GET_DATETIME, (UINT64)time, 0, 0, 0);
}

static inline int velo_get_datetime_utc(VeloDateTime *time) {
    return (int)velo_syscall(SYS_GET_DATETIME, (UINT64)time, 1, 0, 0);
}

static inline int velo_kill_task(int pid) {
    return (int)velo_syscall(SYS_KILL_TASK, (UINT64)pid, 0, 0, 0);
}

static inline int velo_get_tasks(VeloTaskInfo *tasks, int max_cnt) {
    return (int)velo_syscall(SYS_GET_TASKS, (UINT64)tasks, (UINT64)max_cnt, 0, 0);
}


static inline void velo_reboot(void) {
    velo_syscall(SYS_SYSTEM_REBOOT, 0, 0, 0, 0);
}

static inline void velo_shutdown(void) {
    velo_syscall(SYS_SYSTEM_SHUTDOWN, 0, 0, 0, 0);
}

static inline void velo_poweroff(void) {
    velo_syscall(SYS_SYSTEM_SHUTDOWN, 0, 0, 0, 0);
}

#endif /* _VELO_USER_SYSCALL_H */