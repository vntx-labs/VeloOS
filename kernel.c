#include <stddef.h>
#include <stdint.h>
#include <velo/bootinfo.h>
#include <velo/tty.h>
#include <velo/config.h>
#include <velo/password.h>
#include <velo/datetime.h>
#include "klib.h"
#include "gfx.h"
#include "keyboard.h"
#include "mouse.h"      // <-- DIESE ZEILE HINZUFÜGEN
#include "font.h"
#include "ahci.h"
#include "nvme.h"
#include "vfs.h"
#include "ext4.h"
#include "net.h"
#include "syscall.h"
#include "sched.h"
#include "pmm_vmm.h"
#include "loader.h"
#include "rescue.h"
#include "rtc.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

/* Forward Declarations */
void enable_user_paging(void);
void init_ring3_and_syscalls(void);
void kernel_main(BootInfo *boot_info);

/* =========================================================================
 * SERIAL COM1 (0x3F8) LOGGER FÜR QEMU -serial stdio
 * ========================================================================= */
static inline void outb_p(unsigned short port, unsigned char val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline unsigned char inb_p(unsigned short port) {
    unsigned char ret;
    __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static void serial_init(void) {
    outb_p(0x3F8 + 1, 0x00);    // Disable interrupts
    outb_p(0x3F8 + 3, 0x80);    // Enable DLAB
    outb_p(0x3F8 + 0, 0x01);    // 115200 Baud
    outb_p(0x3F8 + 1, 0x00);
    outb_p(0x3F8 + 3, 0x03);    // 8N1
    outb_p(0x3F8 + 2, 0xC7);    // FIFO ein
    outb_p(0x3F8 + 4, 0x0B);    // RTS/DSR
}

void klog(const char *s) {
    if (!s) return;
    while (*s) {
        while ((inb_p(0x3F8 + 5) & 0x20) == 0) {
            __asm__ volatile("pause");
        }
        outb_p(0x3F8, (unsigned char)*s++);
    }
}

void klog_hex(UINT64 val) {
    char buf[19];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 15; i >= 0; i--) {
        int nib = (val >> (i * 4)) & 0xF;
        buf[17 - i] = (nib < 10) ? ('0' + nib) : ('A' + nib - 10);
    }
    buf[18] = '\0';
    klog(buf);
}

void klog_dec(UINT64 val) {
    char buf[32];
    int p = 0;
    if (val == 0) buf[p++] = '0';
    while (val > 0) {
        buf[p++] = '0' + (char)(val % 10);
        val /= 10;
    }
    for (int i = p - 1; i >= 0; i--) {
        while ((inb_p(0x3F8 + 5) & 0x20) == 0) __asm__ volatile("pause");
        outb_p(0x3F8, (unsigned char)buf[i]);
    }
}

/* =========================================================================
 * LINKER EINSTIEGSPUNKT (_start_kernel)
 * ========================================================================= */
__attribute__((section(".text.entry"), used))
void _start_kernel(BootInfo *boot_info) {
    serial_init();
    klog("\n=======================================================\n");
    klog("[+] VeloOS x86_64 Kernel erfolgreich betreten!\n");
    klog("=======================================================\n");
    kernel_main(boot_info);
}

/* Globale Framebuffer-Zustände */
UINTN gop_width = 1024;
UINTN gop_height = 768;
UINTN gop_stride = 1024;
VOID* framebuffer_base = NULL;
UINTN framebuffer_size = 0;

UINT64 g_total_ram_mb = 0;
char g_cpu_brand[49] = "x86_64 Generic Processor";
char g_user_name_active[32] = "admin";
char g_pc_name_active[32] = "velo-workstation";

int g_current_tty = VELO_DESKTOP_TTY;
int g_desktop_alive = 1;
static int g_sysrq_armed = 0;
static volatile int g_desktop_restart_requested = 0;
static SystemConfig g_system_config;
static int g_system_config_valid = 0;
static int g_tty_authenticated[VELO_TTY_COUNT + 1];

extern Task g_tasks[MAX_TASKS];

typedef struct {
    int  active;
    char user[32];
} KernelSession;

static KernelSession g_sessions[9];

void kernel_session_start(int session_id, const char *username) {
    if (session_id < 1 || session_id > 8) return;
    g_sessions[session_id].active = 1;
    strncpy(g_sessions[session_id].user, (username && username[0]) ? username : "admin", 31);
}

void kernel_session_end(int session_id) {
    if (session_id < 1 || session_id > 8) return;
    g_sessions[session_id].active = 0;
    g_sessions[session_id].user[0] = '\0';
}

int kernel_session_is_active(int session_id) {
    if (session_id < 1 || session_id > 8) return 0;
    return g_sessions[session_id].active;
}

static int kernel_string_equal(const char *left, const char *right) {
    if (!left || !right) return 0;
    while (*left && *right && *left == *right) {
        left++;
        right++;
    }
    return *left == '\0' && *right == '\0';
}

void kernel_set_system_config(const SystemConfig *config) {
    if (!config) return;
    memcpy(&g_system_config, config, sizeof(g_system_config));
    g_system_config_valid = 1;
    strncpy(g_user_name_active, config->username, sizeof(g_user_name_active) - 1);
    g_user_name_active[sizeof(g_user_name_active) - 1] = '\0';
    strncpy(g_pc_name_active, config->pcname, sizeof(g_pc_name_active) - 1);
    g_pc_name_active[sizeof(g_pc_name_active) - 1] = '\0';
}

int kernel_get_datetime(VeloDateTime *out, int utc) {
    uint32_t timezone_idx = g_system_config_valid
        ? g_system_config.timezone_idx : 0;
    uint32_t dst_auto = g_system_config_valid
        ? g_system_config.dst_auto : 0;
    return rtc_get_datetime(out, timezone_idx, dst_auto, utc);
}

void kernel_load_system_config(void) {
    SystemConfig config;
    memset(&config, 0, sizeof(config));
    int bytes = vfs_read_file("/etc/velo.conf", &config, sizeof(config));
    config.username[sizeof(config.username) - 1] = '\0';
    config.password[sizeof(config.password) - 1] = '\0';
    config.pcname[sizeof(config.pcname) - 1] = '\0';
    config.password_hash[sizeof(config.password_hash) - 1] = '\0';
    if (bytes < 124 || memcmp(config.magic, "VELO_CFG", 8) != 0 ||
        config.setup_completed != 1 || !config.username[0]) {
        return;
    }

    if (!config.password_hash[0]) {
        velo_password_hash(config.username, config.password, config.password_hash);
        memset(config.password, 0, sizeof(config.password));
        if (vfs_write_file("/etc/velo.conf", &config, sizeof(config)) !=
            (int)sizeof(config)) {
            klog("[-] Benutzerkonto: Passwort-Hash konnte nicht persistent aktualisiert werden.\n");
        } else {
            klog("[+] Benutzerkonto: Klartextkennwort migriert und sicher gehasht.\n");
        }
    } else if (config.password[0]) {
        memset(config.password, 0, sizeof(config.password));
        if (vfs_write_file("/etc/velo.conf", &config, sizeof(config)) !=
            (int)sizeof(config)) {
            klog("[-] Benutzerkonto: Klartextfeld konnte nicht aus velo.conf entfernt werden.\n");
        }
    }

    kernel_set_system_config(&config);
    if (config.lang <= 1) keyboard_set_layout((int)config.lang);
}

int kernel_authenticate_user(const char *username, const char *password) {
    if (!g_system_config_valid || !username || !password ||
        !kernel_string_equal(username, g_system_config.username) ||
        !velo_password_verify(g_system_config.username, password,
                              g_system_config.password_hash)) {
        return 0;
    }
    if (g_current_tty >= 1 && g_current_tty <= VELO_TTY_COUNT)
        g_tty_authenticated[g_current_tty] = 1;
    return 1;
}

int kernel_tty_is_authenticated(int tty_id) {
    return tty_id >= 1 && tty_id <= VELO_TTY_COUNT
        ? g_tty_authenticated[tty_id] : 0;
}

void kernel_tty_logout(int tty_id) {
    if (tty_id >= 1 && tty_id <= VELO_TTY_COUNT)
        g_tty_authenticated[tty_id] = 0;
}

static void kernel_load_hostname(void) {
    char hostname[48];
    memset(hostname, 0, sizeof(hostname));
    int bytes = vfs_read_file("/etc/hostname", hostname, sizeof(hostname) - 1);
    if (bytes <= 0) return;
    hostname[bytes < (int)sizeof(hostname) ? bytes : (int)sizeof(hostname) - 1] = '\0';
    for (int i = 0; hostname[i]; i++) {
        if (hostname[i] == '\n' || hostname[i] == '\r') {
            hostname[i] = '\0';
            break;
        }
    }
    if (hostname[0]) {
        strncpy(g_pc_name_active, hostname, sizeof(g_pc_name_active) - 1);
        g_pc_name_active[sizeof(g_pc_name_active) - 1] = '\0';
    }
}

/* =========================================================================
 * LOW-LEVEL GRAFIK ADAPTER FÜR GFX-SUBSYSTEM
 * ========================================================================= */
void put_pixel(UINTN x, UINTN y, UINT32 color) {
    gfx_put_pixel((int)x, (int)y, color);
}

void clear_screen_graphics(UINT32 color) {
    gfx_clear(color);
}

void swap_buffers(void) {
    gfx_swap();
}

void kernel_blit_surface(const UINT32 *src, int src_stride, int dst_x, int dst_y, int w, int h) {
    gfx_blit_surface(src, src_stride, dst_x, dst_y, w, h);
}

static void enable_sse(void) {
    UINT32 eax, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1));
    if (!(edx & (1 << 24)) || !(edx & (1 << 25))) return;

    UINT64 cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 2);
    cr0 |= (1ULL << 1);
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0));

    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9);
    cr4 |= (1ULL << 10);
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));
}

static void detect_cpu_brand_string(void) {
    UINT32 regs[4];
    char *p = g_cpu_brand;
    for (UINT32 leaf = 0x80000002; leaf <= 0x80000004; leaf++) {
        __asm__ volatile("cpuid" : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3]) : "a"(leaf));
        memcpy(p, regs, 16);
        p += 16;
    }
    *p = '\0';
}

/* =========================================================================
 * WORKER THREADS (COMPOSITOR, NETWORK & TTY SUPERVISOR)
 * ========================================================================= */
int kernel_switch_tty(int tty_id) {
    if (tty_id < 1 || tty_id > VELO_TTY_COUNT) return -1;
    if (tty_id == g_current_tty) return 0;
    gfx_set_active_tty(tty_id);
    g_current_tty = tty_id;
    g_emergency_mode = tty_id != VELO_DESKTOP_TTY;
    if (!kernel_session_is_active(tty_id))
        kernel_session_start(tty_id, g_user_name_active);
    return 0;
}

static void kernel_close_window_hook(GfxSurface *surface) {
    if (surface) task_kill_user(surface->owner_task);
}

static void kernel_handle_sysrq(char command) {
    if (command == 't' || command == 'T') {
        klog("[SysRq] Task-Status:\n");
        sched_sysrq_dump_tasks(0);
    } else if (command == 'w' || command == 'W') {
        klog("[SysRq] Schlafende Tasks:\n");
        sched_sysrq_dump_tasks(1);
    } else if (command == 'm' || command == 'M') {
        klog("[SysRq] Freier physischer Speicher: ");
        klog_dec(pmm_get_free_memory_bytes());
        klog(" Bytes\n");
    } else {
        klog("[SysRq] Unbekannter Befehl; unterstuetzt: t, w, m.\n");
    }
}

static void task_compositor_worker(void) {
    while (1) {
        if (!g_emergency_mode) {
            mouse_update();
            MouseState *m = mouse_get_state();
            gfx_handle_mouse(m->x, m->y, m->left_button | (m->right_button << 1));

            char key = poll_keyboard_ascii();
            int switch_tty = 0;
            if (g_sysrq_armed && !keyboard_is_alt()) g_sysrq_armed = 0;
            if (keyboard_is_alt() && key == KEY_SYSRQ) {
                g_sysrq_armed = 1;
            } else if (g_sysrq_armed && key != 0) {
                kernel_handle_sysrq(key);
                g_sysrq_armed = 0;
            } else if (keyboard_is_ctrl() && keyboard_is_alt() && key == '\b') {
                klog("[TTY 1] Desktop-Neustart angefordert (Strg+Alt+Backspace).\n");
                g_desktop_restart_requested = 1;
            } else if (keyboard_is_alt() && key >= '1' && key <= '8') {
                switch_tty = key - '0';
            }

            if (switch_tty) {
                kernel_switch_tty(switch_tty);
            } else if (key == KEY_SUPER && g_current_tty == VELO_DESKTOP_TTY &&
                       kernel_tty_is_authenticated(VELO_DESKTOP_TTY)) {
                gfx_toggle_start_menu();
            } else if (key != 0) {
                int focused = gfx_get_active_surface();
                if (focused >= 0) {
                    UserEvent ev;
                    ev.type = VELO_EV_KEY;
                    ev.x = m->x;
                    ev.y = m->y;
                    ev.key = key;
                    ev.scroll_x = 0;
                    ev.scroll_y = 0;
                    gfx_push_event(focused, &ev);
                }
            }

            gfx_compositor_tick();
            gfx_present_frame();
        }
        task_sleep(1);
    }
}

static void task_network_worker(void) {
    while (1) {
        net_poll();
        task_sleep(20);
    }
}

__attribute__((unused)) static const char* task_state_str(int s) {
    switch (s) {
        case TASK_READY:    return "READY   ";
        case TASK_RUNNING:  return "RUNNING ";
        case TASK_SLEEPING: return "SLEEPING";
        case TASK_DEAD:     return "DEAD    ";
        default:            return "UNUSED  ";
    }
}

static void task_tty_supervisor(void) {
    UINT32 missing_desktop_checks = 0;
    while (1) {
        int desktop_running =
            task_find_app_on_tty("/bin/DESKTOP.BIN", VELO_DESKTOP_TTY) >= 0;
        if (desktop_running) {
            missing_desktop_checks = 0;
        } else if (missing_desktop_checks < 30) {
            missing_desktop_checks++;
        }

        if (g_desktop_restart_requested ||
            (!desktop_running && missing_desktop_checks >= 30)) {
            g_desktop_restart_requested = 0;
            missing_desktop_checks = 0;
            task_kill_tty_user_tasks(VELO_DESKTOP_TTY);
            kernel_tty_logout(VELO_DESKTOP_TTY);
            kernel_session_end(VELO_DESKTOP_TTY);
            gfx_reset_session();
            gfx_set_active_tty(VELO_DESKTOP_TTY);
            int desktop_pid = task_spawn_app_on_tty("/bin/WM.BIN", VELO_DESKTOP_TTY);
            if (desktop_pid < 0) {
                desktop_pid = task_spawn_app_on_tty("/bin/DESKTOP.BIN", VELO_DESKTOP_TTY);
            }
            if (desktop_pid < 0) {
                klog("[-] TTY 1: Desktop-Neustart fehlgeschlagen.\n");
            } else {
                kernel_session_start(VELO_DESKTOP_TTY, g_user_name_active);
                klog("[+] TTY 1: Desktop-Sitzung gestartet (PID ");
                klog_dec((UINT64)desktop_pid);
                klog(").\n");
            }
        }
        task_sleep(100);
    }
}

/* =========================================================================
 * KERNEL MAIN INITIALISIERUNG
 * ========================================================================= */
void kernel_main(BootInfo *boot_info) {
    if (!boot_info || boot_info->magic != BOOT_MAGIC) {
        klog("[-] FEHLER: Ungueltige BootInfo Magic!\n");
        while (1) { __asm__ volatile("hlt"); }
    }

    klog("[+] BootInfo validiert. Aktiviere SSE/FPU...\n");
    enable_sse();

    // 1. Framebuffer-Konfiguration aus UEFI GOP übernehmen
    framebuffer_base = (VOID*)(UINTN)boot_info->framebuffer_base;
    framebuffer_size = (UINTN)boot_info->framebuffer_size;
    gop_width = (UINTN)boot_info->width;
    gop_height = (UINTN)boot_info->height;
    gop_stride = (UINTN)boot_info->pixels_per_scanline;

    g_total_ram_mb = boot_info->total_ram_mb;
    detect_cpu_brand_string();

    klog("[+] CPU: ");
    klog(g_cpu_brand);
    klog("\n[+] RAM verfuegbar: ");
    klog_dec(g_total_ram_mb);
    klog(" MB\n");

    klog("[+] Framebuffer: ");
    klog_dec(gop_width);
    klog("x");
    klog_dec(gop_height);
    klog(" an ");
    klog_hex((UINT64)framebuffer_base);
    klog("\n");

    // 2. Speicherverwaltung (PMM/VMM)
    klog("[+] Initialisiere PMM & VMM...\n");
    pmm_init((void*)(UINTN)boot_info->mmap_addr, 
             (UINTN)boot_info->mmap_size, 
             (UINTN)boot_info->mmap_desc_size,
             (UINT64)boot_info->framebuffer_base,
             (UINT64)boot_info->framebuffer_size);

    // 3. Das VFS ist vor Treibern und Userland die Dateisystem-Basis.
    klog("[+] Initialisiere Virtual File System (VFS)...\n");
    vfs_init();

    // 4. Storage initialisieren und das Root-Dateisystem einhängen.
    klog("[+] Initialisiere AHCI, NVMe, Netzwerk & Eingabegeräte...\n");
    init_ahci(0);
    init_nvme();
    void *primary_drive = ahci_get_primary_port();
    int ext4_mounted = 0;
    if (primary_drive) {
        klog("[+] Mounte ext4 Root-Partition auf /...\n");
        ext4_mounted = vfs_mount("/", primary_drive, &g_ext4_fs_ops);
        if (ext4_mounted) {
            klog("[+] ext4 erfolgreich auf / eingehangt!\n");
        } else {
            klog("[-] WARNUNG: ext4 Mount fehlgeschlagen!\n");
        }
    }

    kernel_load_system_config();

    int overlay_restore = vfs_overlay_restore();
    if (overlay_restore > 0) {
        klog("[+] Persistente Datei- und Ordnerdaten wiederhergestellt.\n");
    } else if (overlay_restore == 0) {
        klog("[!] Kein persistenter VFS-Speicher gefunden; neue Dateien bleiben temporaer.\n");
    } else {
        klog("[-] Persistenter VFS-Speicher ist beschaedigt; Daten wurden nicht geladen.\n");
    }

    // Everything-is-a-file RADIKAL VON SEKUNDE 1 (nach ext4 Mount, damit /bin etc. auf ext4 liegen)
    klog("[+] Everything-is-a-file von Sekunde 1: /dev /proc /sys /tmp...\n");
    vfs_setup_fhs_tree(g_user_name_active);
    kernel_load_hostname();
    vfs_init_everything_is_a_file();

    // Dynamischer Loader initialisieren
    klog("[+] Initialisiere dynamischen Loader...\n");
    loader_init();

    // 5. Speicherort & VFS initialisieren
    klog("[+] Erstelle Linux FHS-Verzeichnisbaum...\n");
    vfs_setup_fhs_tree(g_user_name_active);

    // Syscalls, Ring-3 und Hardware-Treiber
    init_ring3_and_syscalls();
    net_init();
    init_keyboard();
    if (g_system_config_valid && g_system_config.lang <= 1)
        keyboard_set_layout((int)g_system_config.lang);
    mouse_init();

    // 6. Grafik-HAL initialisieren
    klog("[+] Initialisiere Grafik-Subsystem (HAL)...\n");
    gfx_init(framebuffer_base, gop_width, gop_height, gop_stride);
    gfx_set_close_hook(kernel_close_window_hook);

    // Boot-Intro abspielen
    klog("[+] Starte Boot-Intro...\n");
    gfx_play_boot_intro();
    klog("[+] Boot-Intro abgeschlossen!\n");

    // 8. Preemptiven Scheduler initialisieren
    klog("[+] Initialisiere Scheduler (GDT, TSS, IDT)...\n");
    sched_init();

    // 9. Ring-3-Paging explizit freischalten
    klog("[+] Aktiviere User-Paging fuer Ring 3...\n");
    enable_user_paging();

    // 10. Worker-Tasks registrieren: Compositor, Netzwerk & TTY
    task_create("Compositor", task_compositor_worker);
    task_create("NetworkServices", task_network_worker);
    task_create("TTYSupervisor", task_tty_supervisor);
    rescue_console_start();

    g_desktop_alive = 1;
    gfx_set_active_tty(VELO_DESKTOP_TTY);
    kernel_session_start(VELO_DESKTOP_TTY, g_user_name_active);

    // 11. Startkaskade: Window-Manager starten und bei Fehlern auf Userland-Shells ausweichen
    klog("[+] Starte Display-Server & Window-Manager (/bin/WM.BIN)...\n");
    int wm_pid = task_spawn_app_on_tty("/bin/WM.BIN", VELO_DESKTOP_TTY);

    if (wm_pid < 0) {
        klog("[-] /bin/WM.BIN konnte nicht gestartet werden; starte Desktop direkt.\n");
        wm_pid = task_spawn_app_on_tty("/bin/DESKTOP.BIN", VELO_DESKTOP_TTY);
    }

    if (wm_pid < 0) {
        klog("[-] /bin/DESKTOP.BIN konnte nicht gestartet werden; starte Shell.\n");
        wm_pid = task_spawn_app_on_tty("/bin/SH.BIN", VELO_DESKTOP_TTY);
    }

    if (wm_pid < 0) {
        klog("[-] KRITISCHER FEHLER: Window-Manager, Desktop und Shell konnten nicht gestartet werden.\n");
        klog("[!] Aktiviere Kernel-Initramfs Notfall-Konsole...\n");
        rescue_init();
    } else {
        klog("[+] Userland-Sitzung laeuft mit PID ");
        klog_dec(wm_pid);
        klog("!\n");
    }

    // 12. Scheduler aktivieren & Preemption starten
    klog("[+] Starte Preemption. System laeuft!\n\n");
    sched_start();

    // Idle-Schleife (für Task 0)
    while (1) {
        __asm__ volatile("hlt");
    }
}