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
#include "mouse.h"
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
#include "xhci.h"
#include "ehci.h"
#include "ramdisk.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

#define VELO_BOOT_DEVICE_MAGIC 0x56424448U /* "VBDH" */

#define BOOT_MEDIA_UNKNOWN 0
#define BOOT_MEDIA_SATA    1
#define BOOT_MEDIA_NVME    2
#define BOOT_MEDIA_USB     3

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t  media_type;
    uint8_t  pci_bus;
    uint8_t  pci_dev;
    uint8_t  pci_func;
    uint32_t port_or_nsid;
    uint32_t part_number;
    uint64_t part_start_lba;
    uint32_t mbr_signature;
    uint8_t  sig_type;       /* 0=none, 1=MBR-Sig, 2=GPT-DiskGUID, 3=GPT-PartGUID */
    uint8_t  pci_bus_valid;
    uint8_t  reserved[2];
    uint8_t  gpt_guid[16];
} BootDeviceHandoff;

typedef struct __attribute__((packed)) {
    BootInfo info;
    BootDeviceHandoff boot_dev;
} BootHandoffPacket;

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
static inline void outw_p(unsigned short port, unsigned short val) {
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}
static inline unsigned char inb_p(unsigned short port) {
    unsigned char ret;
    __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}
static inline unsigned short inw_p(unsigned short port) {
    unsigned short ret;
    __asm__ volatile("inw %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static void serial_init(void) {
    outb_p(0x3F8 + 1, 0x00);
    outb_p(0x3F8 + 3, 0x80);
    outb_p(0x3F8 + 0, 0x01);
    outb_p(0x3F8 + 1, 0x00);
    outb_p(0x3F8 + 3, 0x03);
    outb_p(0x3F8 + 2, 0xC7);
    outb_p(0x3F8 + 4, 0x0B);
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
 * ACPI FADT/DSDT PARSER & BARE-METAL POWEROFF / REBOOT
 * ========================================================================= */
typedef struct __attribute__((packed)) {
    char     signature[8];
    UINT8    checksum;
    char     oem_id[6];
    UINT8    revision;
    UINT32   rsdt_address;
    UINT32   length;
    UINT64   xsdt_address;
    UINT8    ext_checksum;
    UINT8    reserved[3];
} AcpiRsdp;

typedef struct __attribute__((packed)) {
    char     signature[4];
    UINT32   length;
    UINT8    revision;
    UINT8    checksum;
    char     oem_id[6];
    char     oem_table_id[8];
    UINT32   oem_revision;
    UINT32   creator_id;
    UINT32   creator_revision;
} AcpiSdtHeader;

typedef struct __attribute__((packed)) {
    UINT8    address_space;
    UINT8    bit_width;
    UINT8    bit_offset;
    UINT8    access_size;
    UINT64   address;
} AcpiGas;

static UINT32 g_acpi_smi_cmd = 0;
static UINT8  g_acpi_enable_val = 0;
static UINT32 g_acpi_pm1a_cnt = 0;
static UINT32 g_acpi_pm1b_cnt = 0;
static UINT16 g_acpi_slp_typa = 0;
static UINT16 g_acpi_slp_typb = 0;
static int    g_acpi_s5_valid = 0;

static int     g_acpi_reset_valid = 0;
static AcpiGas g_acpi_reset_reg;
static UINT8   g_acpi_reset_val = 0;

static void acpi_ensure_mapped(UINT64 addr, UINT64 size) {
    if (addr >= 0x100000000ULL && size > 0) {
        (void)vmm_map_mmio_range(addr, size);
    }
}

static int acpi_checksum_ok(const UINT8 *p, UINT32 len) {
    UINT8 sum = 0;
    for (UINT32 i = 0; i < len; i++) sum += p[i];
    return sum == 0;
}

static int acpi_parse_s5_aml(const UINT8 *dsdt, UINT32 len) {
    if (!dsdt || len < 44) return 0;
    for (UINT32 i = 36; i + 10 < len; i++) {
        if (dsdt[i] == '_' && dsdt[i+1] == 'S' && dsdt[i+2] == '5' && dsdt[i+3] == '_') {
            int ok_prefix = (i >= 1 && (dsdt[i-1] == 0x08 || dsdt[i-1] == 0x5C));
            if (!ok_prefix || dsdt[i+4] != 0x12) continue;

            UINT32 p = i + 5;
            if (p >= len) continue;
            UINT8 lead = dsdt[p++];
            p += (lead >> 6) & 0x03;
            if (p >= len) continue;
            p++; /* NumElements */

            UINT16 vals[2] = {0, 0};
            int valid = 1;
            for (int e = 0; e < 2; e++) {
                if (p >= len) { valid = 0; break; }
                UINT8 op = dsdt[p++];
                if (op == 0x0A) {
                    if (p >= len) { valid = 0; break; }
                    vals[e] = dsdt[p++];
                } else if (op == 0x0B) {
                    if (p + 2 > len) { valid = 0; break; }
                    vals[e] = (UINT16)dsdt[p] | ((UINT16)dsdt[p+1] << 8);
                    p += 2;
                } else if (op == 0x0C) {
                    if (p + 4 > len) { valid = 0; break; }
                    vals[e] = dsdt[p];
                    p += 4;
                } else if (op == 0x00) {
                    vals[e] = 0;
                } else if (op == 0x01) {
                    vals[e] = 1;
                } else {
                    valid = 0;
                    break;
                }
            }
            if (valid) {
                g_acpi_slp_typa = vals[0];
                g_acpi_slp_typb = vals[1];
                return 1;
            }
        }
    }
    return 0;
}

static void acpi_init(UINT64 rsdp_addr) {
    g_acpi_s5_valid = 0;
    g_acpi_reset_valid = 0;
    if (!rsdp_addr) {
        klog("[!] ACPI: keine RSDP vom Bootloader erhalten.\n");
        return;
    }

    acpi_ensure_mapped(rsdp_addr, 64);
    const AcpiRsdp *rsdp = (const AcpiRsdp *)(UINTN)rsdp_addr;
    if (memcmp(rsdp->signature, "RSD PTR ", 8) != 0 || !acpi_checksum_ok((const UINT8 *)rsdp, 20)) {
        klog("[-] ACPI: ungueltige RSDP.\n");
        return;
    }

    const UINT8 *fadt = NULL;
    if (rsdp->revision >= 2 && rsdp->xsdt_address != 0) {
        acpi_ensure_mapped(rsdp->xsdt_address, 4096);
        const AcpiSdtHeader *xsdt = (const AcpiSdtHeader *)(UINTN)rsdp->xsdt_address;
        if (memcmp(xsdt->signature, "XSDT", 4) == 0 && xsdt->length >= sizeof(AcpiSdtHeader)) {
            acpi_ensure_mapped(rsdp->xsdt_address, xsdt->length);
            UINT32 entries = (xsdt->length - sizeof(AcpiSdtHeader)) / 8;
            const UINT64 *ptrs = (const UINT64 *)(const void *)(xsdt + 1);
            for (UINT32 i = 0; i < entries; i++) {
                acpi_ensure_mapped(ptrs[i], sizeof(AcpiSdtHeader));
                const AcpiSdtHeader *hdr = (const AcpiSdtHeader *)(UINTN)ptrs[i];
                if (memcmp(hdr->signature, "FACP", 4) == 0) {
                    fadt = (const UINT8 *)hdr;
                    break;
                }
            }
        }
    }

    if (!fadt && rsdp->rsdt_address != 0) {
        acpi_ensure_mapped(rsdp->rsdt_address, 4096);
        const AcpiSdtHeader *rsdt = (const AcpiSdtHeader *)(UINTN)rsdp->rsdt_address;
        if (memcmp(rsdt->signature, "RSDT", 4) == 0 && rsdt->length >= sizeof(AcpiSdtHeader)) {
            acpi_ensure_mapped(rsdp->rsdt_address, rsdt->length);
            UINT32 entries = (rsdt->length - sizeof(AcpiSdtHeader)) / 4;
            const UINT32 *ptrs = (const UINT32 *)(const void *)(rsdt + 1);
            for (UINT32 i = 0; i < entries; i++) {
                acpi_ensure_mapped(ptrs[i], sizeof(AcpiSdtHeader));
                const AcpiSdtHeader *hdr = (const AcpiSdtHeader *)(UINTN)ptrs[i];
                if (memcmp(hdr->signature, "FACP", 4) == 0) {
                    fadt = (const UINT8 *)hdr;
                    break;
                }
            }
        }
    }

    if (!fadt) {
        klog("[!] ACPI: FADT nicht gefunden.\n");
        return;
    }

    const AcpiSdtHeader *fadt_hdr = (const AcpiSdtHeader *)fadt;
    acpi_ensure_mapped((UINT64)(UINTN)fadt, fadt_hdr->length);
    if (fadt_hdr->length < 76) return;

    g_acpi_smi_cmd    = *(const UINT32 *)(fadt + 48);
    g_acpi_enable_val = *(const UINT8 *)(fadt + 52);
    g_acpi_pm1a_cnt   = *(const UINT32 *)(fadt + 64);
    g_acpi_pm1b_cnt   = *(const UINT32 *)(fadt + 68);
    UINT32 fadt_flags = *(const UINT32 *)(fadt + 112);

    if (fadt_hdr->length >= 184 && g_acpi_pm1a_cnt == 0) {
        const AcpiGas *xpm1a = (const AcpiGas *)(fadt + 172);
        if (xpm1a->address_space == 1) g_acpi_pm1a_cnt = (UINT32)xpm1a->address;
    }
    if (fadt_hdr->length >= 196 && g_acpi_pm1b_cnt == 0) {
        const AcpiGas *xpm1b = (const AcpiGas *)(fadt + 184);
        if (xpm1b->address_space == 1) g_acpi_pm1b_cnt = (UINT32)xpm1b->address;
    }

    if ((fadt_flags & (1U << 10)) && fadt_hdr->length >= 129) {
        memcpy(&g_acpi_reset_reg, fadt + 116, sizeof(AcpiGas));
        g_acpi_reset_val = *(const UINT8 *)(fadt + 128);
        if (g_acpi_reset_reg.address != 0) {
            g_acpi_reset_valid = 1;
            if (g_acpi_reset_reg.address_space == 0) {
                acpi_ensure_mapped(g_acpi_reset_reg.address, 0x1000);
            }
        }
    }

    UINT64 dsdt_addr = *(const UINT32 *)(fadt + 40);
    if (fadt_hdr->length >= 148) {
        UINT64 xdsdt = *(const UINT64 *)(fadt + 140);
        if (xdsdt != 0) dsdt_addr = xdsdt;
    }

    if (dsdt_addr) {
        acpi_ensure_mapped(dsdt_addr, sizeof(AcpiSdtHeader));
        const AcpiSdtHeader *dsdt = (const AcpiSdtHeader *)(UINTN)dsdt_addr;
        if (memcmp(dsdt->signature, "DSDT", 4) == 0 && dsdt->length >= sizeof(AcpiSdtHeader)) {
            acpi_ensure_mapped(dsdt_addr, dsdt->length);
            if (acpi_parse_s5_aml((const UINT8 *)dsdt, dsdt->length)) {
                g_acpi_s5_valid = 1;
            }
        }
    }

    klog("[+] ACPI bereit: PM1a=");
    klog_hex(g_acpi_pm1a_cnt);
    klog(", S5=");
    klog_dec((UINT64)g_acpi_s5_valid);
    klog(", ResetReg=");
    klog_dec((UINT64)g_acpi_reset_valid);
    klog("\n");
}

void acpi_poweroff(void) {
    __asm__ volatile("cli");
    ahci_shutdown_all();
    nvme_shutdown_all();

    if (g_acpi_pm1a_cnt != 0 && g_acpi_s5_valid) {
        if (g_acpi_smi_cmd != 0 && g_acpi_enable_val != 0 &&
            (inw_p((UINT16)g_acpi_pm1a_cnt) & 1) == 0) {
            outb_p((UINT16)g_acpi_smi_cmd, g_acpi_enable_val);
            for (UINT32 w = 0; w < 100000; w++) {
                if (inw_p((UINT16)g_acpi_pm1a_cnt) & 1) break;
                __asm__ volatile("pause");
            }
        }
        outw_p((UINT16)g_acpi_pm1a_cnt, (UINT16)((g_acpi_slp_typa << 10) | (1U << 13)));
        if (g_acpi_pm1b_cnt != 0) {
            outw_p((UINT16)g_acpi_pm1b_cnt, (UINT16)((g_acpi_slp_typb << 10) | (1U << 13)));
        }
    }

    /* Fallbacks für QEMU / Bochs / VirtualBox */
    outw_p(0x604, 0x2000);
    outw_p(0xB004, 0x2000);
    outw_p(0x4004, 0x3400);

    while (1) { __asm__ volatile("cli; hlt"); }
}

void acpi_reboot(void) {
    __asm__ volatile("cli");
    ahci_shutdown_all();
    nvme_shutdown_all();

    /* 1. ACPI FADT RESET_REG */
    if (g_acpi_reset_valid) {
        if (g_acpi_reset_reg.address_space == 1) {
            outb_p((UINT16)g_acpi_reset_reg.address, g_acpi_reset_val);
        } else if (g_acpi_reset_reg.address_space == 0) {
            *(volatile UINT8 *)(UINTN)g_acpi_reset_reg.address = g_acpi_reset_val;
        }
        for (UINT32 w = 0; w < 500000; w++) __asm__ volatile("pause");
    }

    /* 2. PCI Chipset Reset Control Register (0xCF9) */
    outb_p(0xCF9, 0x02);
    for (UINT32 w = 0; w < 50000; w++) __asm__ volatile("pause");
    outb_p(0xCF9, 0x06);
    for (UINT32 w = 0; w < 200000; w++) __asm__ volatile("pause");
    outb_p(0xCF9, 0x0E);
    for (UINT32 w = 0; w < 200000; w++) __asm__ volatile("pause");

    /* 3. Legacy 8042 Reset (nur falls 8042 existiert) */
    if (inb_p(0x64) != 0xFF) {
        for (UINT32 i = 0; i < 100000; i++) {
            UINT8 st = inb_p(0x64);
            if (st == 0xFF || !(st & 0x02)) break;
        }
        outb_p(0x64, 0xFE);
    }

    /* 4. Triple-Fault Fallback */
    struct __attribute__((packed)) {
        UINT16 limit;
        UINT64 base;
    } null_idt = { 0, 0 };
    __asm__ volatile("lidt %0; int $3" : : "m"(null_idt));
    while (1) { __asm__ volatile("cli; hlt"); }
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
        klog("[!] /etc/velo.conf nicht aktiv oder leer (bytes=");
        klog_dec((UINT64)(bytes < 0 ? 0 : bytes));
        klog(", setup_completed=");
        klog_dec((UINT64)config.setup_completed);
        klog(") -> Setup erforderlich.\n");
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

    klog("[+] /etc/velo.conf geladen fuer Benutzer: ");
    klog(config.username);
    klog("\n");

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
 * SWITCH_ROOT AUF EXAKT DAS GEMERKTE BOOT-GERÄT (SATA / NVMe / USB)
 * ========================================================================= */
static int verify_boot_disk_signature(void *port, const BootDeviceHandoff *handoff) {
    if (!port || !handoff) return 0;
    if (handoff->sig_type == 0) return 1;

    static UINT8 sec0[512] __attribute__((aligned(4096)));
    static UINT8 sec1[512] __attribute__((aligned(4096)));

    if (!read_sata_sector(port, 0, 0, 1, sec0)) return 0;

    if (handoff->sig_type == 1) {
        UINT32 disk_sig = (UINT32)sec0[0x1B8] |
                          ((UINT32)sec0[0x1B9] << 8) |
                          ((UINT32)sec0[0x1BA] << 16) |
                          ((UINT32)sec0[0x1BB] << 24);
        return disk_sig == handoff->mbr_signature;
    }

    if (handoff->sig_type == 2) {
        if (!read_sata_sector(port, 1, 0, 1, sec1)) return 0;
        if (memcmp(sec1, "EFI PART", 8) != 0) return 0;
        return memcmp(sec1 + 56, handoff->gpt_guid, 16) == 0;
    }

    if (handoff->sig_type == 3) {
        if (!read_sata_sector(port, 1, 0, 1, sec1)) return 0;
        if (memcmp(sec1, "EFI PART", 8) != 0) return 0;
        UINT64 entries_lba = *(UINT64 *)&sec1[72];
        UINT32 num_entries = *(UINT32 *)&sec1[80];
        UINT32 entry_size = *(UINT32 *)&sec1[84];
        if (entry_size < 128 || entry_size > 512) return 0;
        UINT32 per_sec = 512 / entry_size;
        if (num_entries > 32) num_entries = 32;
        for (UINT32 e = 0; e < num_entries; e++) {
            UINT64 lba = entries_lba + (e / per_sec);
            UINT32 off = (e % per_sec) * entry_size;
            if (!read_sata_sector(port, (UINT32)lba, (UINT32)(lba >> 32), 1, sec0)) return 0;
            if (memcmp(sec0 + off + 16, handoff->gpt_guid, 16) == 0) return 1;
        }
        return 0;
    }

    return 0;
}

static void* find_remembered_boot_port(const BootDeviceHandoff *handoff) {
    if (!handoff || handoff->magic != VELO_BOOT_DEVICE_MAGIC) return NULL;
    if (handoff->media_type != BOOT_MEDIA_SATA &&
        handoff->media_type != BOOT_MEDIA_NVME &&
        handoff->media_type != BOOT_MEDIA_USB) {
        return NULL;
    }

    int want_nvme = (handoff->media_type == BOOT_MEDIA_NVME);
    int want_usb  = (handoff->media_type == BOOT_MEDIA_USB);
    int count = ahci_get_port_count();

    /* 1. Durchlauf: Exakter PCI-Controller + (bei SATA/NVMe) Port/NSID + Disk-Signatur */
    for (int i = 0; i < count; i++) {
        AHCI_PORT_INFO *info = ahci_get_port_info(i);
        if (!info || !info->active || !info->port_addr) continue;
        if (info->is_nvme != want_nvme || info->is_usb != want_usb) continue;

        if (handoff->pci_dev != 0xFF) {
            if (info->pci_dev != handoff->pci_dev || info->pci_func != handoff->pci_func) {
                continue;
            }
            if (handoff->pci_bus_valid && info->pci_bus != handoff->pci_bus) {
                continue;
            }
        }

        if (want_nvme) {
            if (info->nsid != handoff->port_or_nsid) continue;
        } else if (!want_usb) {
            if ((UINT32)info->port_number != handoff->port_or_nsid) continue;
        }

        if (verify_boot_disk_signature(info->port_addr, handoff)) {
            return info->port_addr;
        }
    }

    /* 2. Durchlauf: USB-Fallback über eindeutige GPT/MBR-Disk-Signatur (falls Hub/Port/Controller abweicht) */
    if (want_usb && handoff->sig_type != 0) {
        for (int i = 0; i < count; i++) {
            AHCI_PORT_INFO *info = ahci_get_port_info(i);
            if (!info || !info->active || !info->port_addr) continue;
            if (!info->is_usb) continue;
            if (verify_boot_disk_signature(info->port_addr, handoff)) {
                return info->port_addr;
            }
        }
    }
    return NULL;
}

static void switch_root_to_boot_device(const BootInfo *boot_info, int initrd_mounted) {
    int count = ahci_get_port_count();
    klog("[*] Erkannte Storage-Laufwerke: ");
    klog_dec((UINT64)count);
    klog("\n");
    for (int i = 0; i < count; i++) {
        AHCI_PORT_INFO *info = ahci_get_port_info(i);
        if (!info || !info->active) continue;
        klog("    [");
        klog_dec((UINT64)i);
        klog("] ");
        klog(info->is_nvme ? "NVMe " : (info->is_usb ? "USB  " : "SATA "));
        klog(info->model);
        klog(" (Port=");
        klog_dec((UINT64)info->port_number);
        klog(", Sektoren=");
        klog_dec(info->sector_count);
        klog(")\n");
    }

    const BootHandoffPacket *pkt = (const BootHandoffPacket *)(const void *)boot_info;
    const BootDeviceHandoff *bd = &pkt->boot_dev;

    if (bd->magic != VELO_BOOT_DEVICE_MAGIC || bd->media_type == BOOT_MEDIA_UNKNOWN) {
        klog("[!] switch_root: Keine gueltige Boot-Geraete-Kennung vorhanden; bleibe auf Initrd.\n");
        return;
    }

    klog("[*] switch_root: Gemerktes Boot-Geraet Typ=");
    klog_dec(bd->media_type);
    klog(", PCI=");
    klog_dec(bd->pci_dev);
    klog(".");
    klog_dec(bd->pci_func);
    klog(", Port/NSID=");
    klog_dec(bd->port_or_nsid);
    klog("\n");

    void *matched_port = find_remembered_boot_port(bd);
    if (!matched_port) {
        klog("[-] switch_root: Gemerktes Boot-Geraet nach Treiber-Init nicht wiedergefunden; bleibe auf Initrd.\n");
        ahci_set_boot_port(NULL);
        ahci_set_primary_port(NULL);
        return;
    }

    ahci_set_boot_port(matched_port);
    ahci_set_primary_port(matched_port);

    vfs_init();
    if (vfs_mount("/", matched_port, &g_ext4_fs_ops)) {
        klog("[+] switch_root: Root / erfolgreich auf das gemerkte Boot-Geraet umgeschaltet!\n");
        return;
    }

    klog("[!] switch_root: Kein ext4-Root auf dem gemerkten Boot-Geraet gefunden -> Fallback auf RAM-Disk (Initrd).\n");
    if (initrd_mounted) {
        vfs_init();
        if (!vfs_mount("/", ramdisk_get_device(), &g_ext4_fs_ops)) {
            klog("[-] KRITISCH: Initrd-Fallback-Mount fehlgeschlagen!\n");
        }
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

    // 2. Speicherverwaltung (PMM/VMM) & ACPI
    klog("[+] Initialisiere PMM & VMM...\n");
    pmm_init((void*)(UINTN)boot_info->mmap_addr, 
             (UINTN)boot_info->mmap_size, 
             (UINTN)boot_info->mmap_desc_size,
             (UINT64)boot_info->framebuffer_base,
             (UINT64)boot_info->framebuffer_size);
    if (vmm_enable_framebuffer_write_combining(
            boot_info->framebuffer_base, boot_info->framebuffer_size)) {
        klog("[+] GOP-Framebuffer: PAT Write-Combining aktiviert.\n");
    } else {
        klog("[!] GOP-Framebuffer: Write-Combining nicht verfuegbar; nutze Firmware-Mapping.\n");
    }

    acpi_init(boot_info->rsdp_addr);

    // 3. Bootphase: Initrd (RAM-Disk) als frühes Root-FS einhängen
    klog("[+] Initialisiere Virtual File System (VFS)...\n");
    vfs_init();

    int initrd_mounted = 0;
    if (boot_info->initrd_addr && boot_info->initrd_size > 0) {
        klog("[+] Initrd im RAM erkannt. Mounte ext4 direkt aus dem RAM...\n");
        ramdisk_init(boot_info->initrd_addr, boot_info->initrd_size);

        if (vfs_mount("/", ramdisk_get_device(), &g_ext4_fs_ops)) {
            klog("[+] ext4 erfolgreich vom RAM gemountet!\n");
            initrd_mounted = 1;
        } else {
            klog("[-] FEHLER: ext4 Mount aus RAM fehlgeschlagen!\n");
        }
    } else {
        klog("[!] Warnung: Keine Initrd im RAM gefunden!\n");
    }

    // 4. Hardware-Treiber starten (AHCI inkl. NVMe, xHCI inkl. USB-Mass-Storage)
    klog("[+] Initialisiere AHCI, NVMe, USB, Netzwerk & Eingabegeräte...\n");
    init_ahci(0);

    if (xhci_init(boot_info)) {
        klog("[+] xHCI: USB-Stack vollstaendig bereit.\n");
    }
    if (ehci_init()) {
        klog("[+] EHCI: USB 2.0-Stack aktiv.\n");
    }
    else {
        klog("[!] xHCI: kein unterstuetzter Controller; PS/2 aktiv.\n");
    }
    ahci_register_usb_drives();

    // 5. Nach Treiber-Initialisierung auf das gemerkte reale Boot-Medium zurückspringen
    switch_root_to_boot_device(boot_info, initrd_mounted);

    // 6. Erst Overlay wiederherstellen, dann Systemkonfiguration laden!
    int overlay_restore = vfs_overlay_restore();
    if (overlay_restore > 0) {
        klog("[+] Persistente Datei- und Ordnerdaten wiederhergestellt.\n");
    } else if (overlay_restore == 0) {
        klog("[!] Kein persistenter VFS-Speicher gefunden; neue Dateien bleiben temporaer.\n");
    } else {
        klog("[-] Persistenter VFS-Speicher ist beschaedigt; Daten wurden nicht geladen.\n");
    }

    kernel_load_system_config();

    klog("[+] Everything-is-a-file von Sekunde 1: /dev /proc /sys /tmp...\n");
    vfs_setup_fhs_tree(g_user_name_active);
    kernel_load_hostname();
    vfs_init_everything_is_a_file();

    loader_init();

    klog("[+] Erstelle VeloOS FHS-Verzeichnisbaum...\n");
    vfs_setup_fhs_tree(g_user_name_active);

    init_ring3_and_syscalls();
    net_init();
    init_keyboard();
    if (g_system_config_valid && g_system_config.lang <= 1)
        keyboard_set_layout((int)g_system_config.lang);
    mouse_init();

    if (boot_info && boot_info->boot_on_usb) {
        klog("[+] Boot-Status: Gestartet von USB-Installationsmedium (Strg ");
        klog_dec(boot_info->boot_usb_controller);
        klog(", Root-Port ");
        klog_dec(boot_info->boot_usb_root_port);
        klog(").\n");
    }

    if (font_init()) {
        klog("[+] Fonts: PSF2-Konsole und eingebettete TrueType-UI bereit.\n");
    } else {
        klog("[-] Fonts: Initialisierung fehlgeschlagen; Bitmap-Fallback aktiv.\n");
    }

    klog("[+] Initialisiere Grafik-Subsystem (HAL)...\n");
    gfx_init(framebuffer_base, gop_width, gop_height, gop_stride);
    gfx_set_close_hook(kernel_close_window_hook);

    klog("[+] Starte Boot-Intro...\n");
    gfx_play_boot_intro();
    klog("[+] Boot-Intro abgeschlossen!\n");

    klog("[+] Initialisiere Scheduler (GDT, TSS, IDT)...\n");
    sched_init();

    klog("[+] Aktiviere User-Paging fuer Ring 3...\n");
    enable_user_paging();

    task_create("Compositor", task_compositor_worker);
    task_create("NetworkServices", task_network_worker);
    task_create("TTYSupervisor", task_tty_supervisor);
    rescue_console_start();

    g_desktop_alive = 1;
    gfx_set_active_tty(VELO_DESKTOP_TTY);
    kernel_session_start(VELO_DESKTOP_TTY, g_user_name_active);

    klog("[+] Starte Display-Server & Window-Manager (/bin/WM.BIN)...\n");
    int wm_pid = task_spawn_app_on_tty("/bin/WM.BIN", VELO_DESKTOP_TTY);

    if (wm_pid < 0) {
        wm_pid = task_spawn_app_on_tty("/bin/DESKTOP.BIN", VELO_DESKTOP_TTY);
    }
    if (wm_pid < 0) {
        wm_pid = task_spawn_app_on_tty("/bin/SH.BIN", VELO_DESKTOP_TTY);
    }

    if (wm_pid < 0) {
        klog("[-] KRITISCHER FEHLER: Window-Manager, Desktop und Shell konnten nicht gestartet werden.\n");
        rescue_init();
    } else {
        klog("[+] Userland-Sitzung laeuft mit PID ");
        klog_dec(wm_pid);
        klog("!\n");
    }

    klog("[+] Starte Preemption. System laeuft!\n\n");
    sched_start();

    while (1) {
        __asm__ volatile("hlt");
    }
}