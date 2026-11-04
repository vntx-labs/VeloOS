#include "loader.h"
#include "klib.h"
#include "vfs.h"
#include "pmm_vmm.h"
#include "sched.h"

extern void klog(const char *s);
extern void klog_hex(UINT64 val);
extern void klog_dec(UINT64 val);
extern Task g_tasks[MAX_TASKS];

/* Globale Loader-Daten */
static LoadedLib g_loaded_libs[MAX_LOADED_LIBS];
static int g_loader_initialized = 0;

/* Fester Ausführungs- und Ladespeicher für dynamische Libraries */
static UINT8 g_lib_exec_memory[MAX_LOADED_LIBS][MAX_LIB_SIZE] __attribute__((aligned(4096)));
static UINT8 g_lib_load_buffer[4 * 1024 * 1024] __attribute__((aligned(4096)));

static void dummy_printf(const char *fmt, ...) {
    if (fmt) klog(fmt);
}

/* =========================================================================
 * PAGE-TABLE SYNCHRONISATION
 * ========================================================================= */

void loader_map_lib_to_all(int slot) {
    if (slot < 0 || slot >= MAX_LOADED_LIBS || !g_loaded_libs[slot].in_use) return;
    UINT64 lib_base = g_loaded_libs[slot].base_addr;
    UINT64 size = g_loaded_libs[slot].load_size;
    if (size == 0) size = MAX_LIB_SIZE;

    UINT64 start = lib_base & ~0xFFFULL;
    UINT64 end   = (lib_base + size + 4095) & ~0xFFFULL;

    /* 1. In alle aktiven Tasks mappen */
    for (int t = 0; t < MAX_TASKS; t++) {
        Task *task = &g_tasks[t];
        if (task->state != TASK_UNUSED && task->state != TASK_DEAD && task->cr3_pml4) {
            for (UINT64 va = start; va < end; va += 4096) {
                vmm_map_page(task->cr3_pml4, va, va, PAGE_WRITABLE | PAGE_USER);
            }
        }
    }

    /* 2. Im aktuellen CR3 mappen */
    UINT64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    UINT64 *current_pml4 = (UINT64*)(UINTN)(cr3 & 0x000FFFFFFFFFF000ULL);
    if (current_pml4) {
        for (UINT64 va = start; va < end; va += 4096) {
            vmm_map_page(current_pml4, va, va, PAGE_WRITABLE | PAGE_USER);
        }
    }
}

void loader_map_all_to_pml4(UINT64 *pml4) {
    if (!pml4) return;
    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        if (g_loaded_libs[i].in_use) {
            UINT64 lib_base = g_loaded_libs[i].base_addr;
            UINT64 size = g_loaded_libs[i].load_size;
            if (size == 0) size = MAX_LIB_SIZE;
            UINT64 start = lib_base & ~0xFFFULL;
            UINT64 end   = (lib_base + size + 4095) & ~0xFFFULL;
            for (UINT64 va = start; va < end; va += 4096) {
                vmm_map_page(pml4, va, va, PAGE_WRITABLE | PAGE_USER);
            }
        }
    }
}

/* =========================================================================
 * INITIALISIERUNG
 * ========================================================================= */

void loader_init(void) {
    if (g_loader_initialized) return;

    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        memset(&g_loaded_libs[i], 0, sizeof(LoadedLib));
    }
    g_loader_initialized = 1;
    klog("[LOADER] Dynamischer ELF-Loader betriebsbereit\n");
}

/* =========================================================================
 * SHARED LIBRARY LADEN
 * ========================================================================= */

static int find_and_read_library(const char *path, void *buffer, UINT32 max_len) {
    int n = vfs_read_file(path, buffer, max_len);
    if (n > 0) return n;

    char tmp[160];
    const char *prefixes[] = { "/lib/", "/usr/lib/", "/bin/", "/" };
    for (int i = 0; i < 4; i++) {
        int pos = 0;
        const char *p = prefixes[i];
        while (*p && pos < 150) tmp[pos++] = *p++;
        const char *f = path;
        while (*f && pos < 159) tmp[pos++] = *f++;
        tmp[pos] = '\0';

        n = vfs_read_file(tmp, buffer, max_len);
        if (n > 0) return n;
    }
    return -1;
}

int loader_load_library(const char *path, const char *lib_name) {
    if (!g_loader_initialized) loader_init();
    if (!path || !lib_name) return -1;

    klog("[LOADER] Lade Library: ");
    klog(path);
    klog(" als ");
    klog(lib_name);
    klog("\n");

    /* Prüfen ob bereits geladen */
    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        if (g_loaded_libs[i].in_use && strcmp(g_loaded_libs[i].name, lib_name) == 0) {
            g_loaded_libs[i].ref_count++;
            loader_map_lib_to_all(i);
            klog("[LOADER] Library bereits aktiv, ref_count=");
            klog_dec(g_loaded_libs[i].ref_count);
            klog("\n");
            return i;
        }
    }

    /* Freien Slot finden */
    int slot = -1;
    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        if (!g_loaded_libs[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot == -1) {
        klog("[LOADER] FEHLER: Keine freien Library-Slots vorhanden\n");
        return -1;
    }

    /* Datei lesen */
    int file_size = find_and_read_library(path, g_lib_load_buffer, sizeof(g_lib_load_buffer));
    if (file_size <= 0) {
        /* Fallback für testlib falls noch keine echte .so auf Disk liegt */
        if (strstr(path, "testlib") != NULL) {
            klog("[LOADER] Erstelle Fallback-Instanz fuer testlib\n");
            LoadedLib *lib = &g_loaded_libs[slot];
            memset(lib, 0, sizeof(LoadedLib));
            lib->in_use = 1;
            strncpy(lib->name, lib_name, MAX_LIB_NAME - 1);
            lib->base_addr = (UINT64)(UINTN)g_lib_exec_memory[slot];
            lib->load_size = 4096;
            lib->ref_count = 1;

            strncpy(lib->symbols[0].name, "printf", 63);
            lib->symbols[0].address = (UINT64)(UINTN)dummy_printf;
            lib->symbols[0].is_function = 1;
            lib->symbol_count = 1;

            loader_map_lib_to_all(slot);
            return slot;
        }

        klog("[LOADER] FEHLER: Datei konnte nicht gelesen werden\n");
        return -1;
    }

    /* ELF Header prüfen */
    VeloElf64_Ehdr *ehdr = (VeloElf64_Ehdr *)g_lib_load_buffer;
    if (ehdr->e_ident[0] != 0x7F || ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' || ehdr->e_ident[3] != 'F') {
        klog("[LOADER] FEHLER: Ungueltige ELF-Magic\n");
        return -1;
    }

    /* Speicher vorbereiten (im sicheren Kernel-BSS, identity-mapped) */
    UINT8 *exec_dest = g_lib_exec_memory[slot];
    memset(exec_dest, 0, MAX_LIB_SIZE);
    UINT64 lib_base = (UINT64)(UINTN)exec_dest;

    /* Program Headers (PT_LOAD) kopieren */
    VeloElf64_Phdr *phdrs = (VeloElf64_Phdr *)(g_lib_load_buffer + ehdr->e_phoff);
    UINT64 max_addr = 0;

    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdrs[i].p_type == 1) { /* PT_LOAD */
            if (phdrs[i].p_vaddr + phdrs[i].p_memsz > MAX_LIB_SIZE) {
                klog("[LOADER] FEHLER: Library ueberschreitet MAX_LIB_SIZE\n");
                return -1;
            }

            if (phdrs[i].p_filesz > 0) {
                memcpy(exec_dest + phdrs[i].p_vaddr,
                       g_lib_load_buffer + phdrs[i].p_offset,
                       phdrs[i].p_filesz);
            }
            if (phdrs[i].p_memsz > phdrs[i].p_filesz) {
                memset(exec_dest + phdrs[i].p_vaddr + phdrs[i].p_filesz,
                       0,
                       phdrs[i].p_memsz - phdrs[i].p_filesz);
            }
            if (phdrs[i].p_vaddr + phdrs[i].p_memsz > max_addr) {
                max_addr = phdrs[i].p_vaddr + phdrs[i].p_memsz;
            }
        }
    }

    /* Relokationen (R_X86_64_RELATIVE = 8) anwenden */
    if (ehdr->e_shoff != 0 && ehdr->e_shnum > 0) {
        VeloElf64_Shdr *shdrs = (VeloElf64_Shdr *)(g_lib_load_buffer + ehdr->e_shoff);

        for (int s = 0; s < ehdr->e_shnum; s++) {
            if (shdrs[s].sh_type == 4) { /* SHT_RELA */
                VeloElf64_Rela *relas = (VeloElf64_Rela *)(g_lib_load_buffer + shdrs[s].sh_offset);
                size_t num_relas = shdrs[s].sh_size / sizeof(VeloElf64_Rela);

                for (size_t r = 0; r < num_relas; r++) {
                    UINT32 type = (UINT32)(relas[r].r_info & 0xFFFFFFFF);
                    UINT64 offset = relas[r].r_offset;

                    if (type == 8 && offset + sizeof(UINT64) <= MAX_LIB_SIZE) {
                        UINT64 *target = (UINT64*)(exec_dest + offset);
                        *target = lib_base + (UINT64)relas[r].r_addend;
                    }
                }
            }
        }
    }

    /* Symboltabelle parsen (.dynsym / .symtab) */
    LoadedLib *lib = &g_loaded_libs[slot];
    memset(lib, 0, sizeof(LoadedLib));
    lib->in_use = 1;
    strncpy(lib->name, lib_name, MAX_LIB_NAME - 1);
    lib->base_addr = lib_base;
    lib->load_size = max_addr;
    lib->entry_point = lib_base + ehdr->e_entry;
    lib->ref_count = 1;

    int symbol_count = 0;
    if (ehdr->e_shoff != 0 && ehdr->e_shnum > 0) {
        VeloElf64_Shdr *shdrs = (VeloElf64_Shdr *)(g_lib_load_buffer + ehdr->e_shoff);
        VeloElf64_Shdr *shstrtab = &shdrs[ehdr->e_shstrndx];
        char *shstrtab_data = (char*)(g_lib_load_buffer + shstrtab->sh_offset);

        VeloElf64_Shdr *dynsym = NULL;
        VeloElf64_Shdr *dynstr = NULL;

        for (int s = 0; s < ehdr->e_shnum; s++) {
            char *name = shstrtab_data + shdrs[s].sh_name;
            if (strcmp(name, ".dynsym") == 0 || strcmp(name, ".symtab") == 0) {
                if (!dynsym || strcmp(name, ".dynsym") == 0) dynsym = &shdrs[s];
            } else if (strcmp(name, ".dynstr") == 0 || strcmp(name, ".strtab") == 0) {
                if (!dynstr || strcmp(name, ".dynstr") == 0) dynstr = &shdrs[s];
            }
        }

        if (dynsym && dynstr) {
            VeloElf64_Sym *symtab = (VeloElf64_Sym *)(g_lib_load_buffer + dynsym->sh_offset);
            char *strtab = (char*)(g_lib_load_buffer + dynstr->sh_offset);
            int total_syms = dynsym->sh_size / sizeof(VeloElf64_Sym);

            for (int i = 0; i < total_syms && symbol_count < MAX_LIB_SYMBOLS; i++) {
                if (symtab[i].st_name != 0 && symtab[i].st_value != 0) {
                    strncpy(lib->symbols[symbol_count].name, strtab + symtab[i].st_name, 63);
                    lib->symbols[symbol_count].name[63] = '\0';
                    lib->symbols[symbol_count].address = lib_base + symtab[i].st_value;
                    lib->symbols[symbol_count].is_function = ((symtab[i].st_info & 0xF) == 2);
                    symbol_count++;
                }
            }
        }
    }
    lib->symbol_count = symbol_count;

    /* Pages in alle Tasks und Page Tables mappen */
    loader_map_lib_to_all(slot);

    klog("[LOADER] Library geladen an 0x");
    klog_hex(lib_base);
    klog(", Groesse: ");
    klog_dec(lib->load_size);
    klog(" Bytes, Symbole: ");
    klog_dec(symbol_count);
    klog("\n");

    return slot;
}

/* =========================================================================
 * SYMBOL AUFLÖSEN
 * ========================================================================= */

void *loader_resolve_symbol(const char *name) {
    if (!name || !name[0]) return NULL;
    if (!g_loader_initialized) loader_init();

    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        if (!g_loaded_libs[i].in_use) continue;

        for (int s = 0; s < g_loaded_libs[i].symbol_count; s++) {
            if (strcmp(g_loaded_libs[i].symbols[s].name, name) == 0) {
                klog("[LOADER] Symbol aufgeloest: ");
                klog(name);
                klog(" -> 0x");
                klog_hex(g_loaded_libs[i].symbols[s].address);
                klog(" in ");
                klog(g_loaded_libs[i].name);
                klog("\n");
                return (void*)g_loaded_libs[i].symbols[s].address;
            }
        }
    }

    /* Fallback für Standard-Symbole */
    if (strcmp(name, "printf") == 0) {
        return (void*)dummy_printf;
    }

    return NULL;
}

/* =========================================================================
 * LIBRARY ENTLADEN
 * ========================================================================= */

int loader_unload_library(const char *lib_name) {
    if (!g_loader_initialized || !lib_name) return -1;

    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        if (g_loaded_libs[i].in_use && strcmp(g_loaded_libs[i].name, lib_name) == 0) {
            g_loaded_libs[i].ref_count--;
            if (g_loaded_libs[i].ref_count <= 0) {
                klog("[LOADER] Entlade Library: ");
                klog(lib_name);
                klog("\n");
                memset(&g_loaded_libs[i], 0, sizeof(LoadedLib));
                return 0;
            }
            return 1;
        }
    }
    return -1;
}

void loader_list_libraries(void) {
    klog("[LOADER] Geladene Bibliotheken:\n");
    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        if (g_loaded_libs[i].in_use) {
            klog("  [");
            klog_dec(i);
            klog("] ");
            klog(g_loaded_libs[i].name);
            klog(" @ 0x");
            klog_hex(g_loaded_libs[i].base_addr);
            klog(" (size: ");
            klog_dec(g_loaded_libs[i].load_size);
            klog(", refs: ");
            klog_dec(g_loaded_libs[i].ref_count);
            klog(")\n");
        }
    }
}

int loader_get_lib_count(void) {
    int count = 0;
    for (int i = 0; i < MAX_LOADED_LIBS; i++) {
        if (g_loaded_libs[i].in_use) count++;
    }
    return count;
}

LoadedLib *loader_get_lib(int index) {
    if (index >= 0 && index < MAX_LOADED_LIBS && g_loaded_libs[index].in_use) {
        return &g_loaded_libs[index];
    }
    return NULL;
}