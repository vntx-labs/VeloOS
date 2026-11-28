#ifndef _VELO_LOADER_H
#define _VELO_LOADER_H

#include <stdint.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
typedef void      VOID;
#endif

#define MAX_LOADED_LIBS  8
#define MAX_LIB_NAME     64
#define MAX_LIB_SYMBOLS  256
#define MAX_LIB_SIZE     (4 * 1024 * 1024) /* 4 MB pro Shared Library */

/* Symbol-Eintrag */
typedef struct __attribute__((packed)) {
    char     name[64];
    UINT64   address;
    int      is_function;
} VeloSymbol;

/* Ein geladenes Shared Library */
typedef struct {
    int         in_use;
    char        name[MAX_LIB_NAME];
    UINT64      base_addr;       /* Virtuelle Basisadresse der Library */
    UINT64      load_size;       /* Gesamtgröße im Speicher */
    UINT64      entry_point;     /* Entry Point */
    VeloSymbol  symbols[MAX_LIB_SYMBOLS];
    int         symbol_count;
    int         ref_count;       /* Wie viele Apps referenzieren diese Lib */
} LoadedLib;

/* ELF64 Strukturen */
typedef struct __attribute__((packed)) {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} VeloElf64_Ehdr;

typedef struct __attribute__((packed)) {
    UINT32 p_type;
    UINT32 p_flags;
    UINT64 p_offset;
    UINT64 p_vaddr;
    UINT64 p_paddr;
    UINT64 p_filesz;
    UINT64 p_memsz;
    UINT64 p_align;
} VeloElf64_Phdr;

typedef struct __attribute__((packed)) {
    UINT32 sh_name;
    UINT32 sh_type;
    UINT64 sh_flags;
    UINT64 sh_addr;
    UINT64 sh_offset;
    UINT64 sh_size;
    UINT32 sh_link;
    UINT32 sh_info;
    UINT64 sh_addralign;
    UINT64 sh_entsize;
} VeloElf64_Shdr;

typedef struct __attribute__((packed)) {
    UINT64 r_offset;
    UINT64 r_info;
    INT64  r_addend;
} VeloElf64_Rela;

typedef struct __attribute__((packed)) {
    UINT32 st_name;
    UINT8  st_info;
    UINT8  st_other;
    UINT16 st_shndx;
    UINT64 st_value;
    UINT64 st_size;
} VeloElf64_Sym;

/* Loader-Funktionen */
void loader_init(void);
int  loader_load_library(const char *path, const char *lib_name);
void *loader_resolve_symbol(const char *name);
int  loader_unload_library(const char *lib_name);
void loader_list_libraries(void);
int  loader_get_lib_count(void);
LoadedLib *loader_get_lib(int index);

/* Page-Table Mapping-Helfer für Multitasking */
void loader_map_all_to_pml4(UINT64 *pml4);
void loader_map_lib_to_all(int slot);

#endif /* _VELO_LOADER_H */