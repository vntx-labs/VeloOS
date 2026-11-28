#include <stddef.h>
#include <stdint.h>
#include "pmm_vmm.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

extern char _kernel_end[];

#define MAX_PHYS_MEM (16ULL * 1024ULL * 1024ULL * 1024ULL) // Bis zu 16 GB RAM Support
#define BITMAP_SIZE  (MAX_PHYS_MEM / PAGE_SIZE / 8ULL)

// Untere 256 MB (65536 Frames) werden fuer Kernel, .bss, Backbuffer, Stacks und DMA reserviert
#define KERNEL_RESERVED_FRAMES 65536ULL

static UINT8 g_pmm_bitmap[BITMAP_SIZE] __attribute__((aligned(4096)));
static UINT64 g_total_frames = 0;
static UINT64 g_free_frames = 0;
static UINT64 g_kernel_cr3 = 0;
static UINT64 g_safe_start_frame = KERNEL_RESERVED_FRAMES;

static inline void bitmap_set(UINT64 frame) {
    g_pmm_bitmap[frame / 8] |= (1 << (frame % 8));
}

static inline void bitmap_clear(UINT64 frame) {
    g_pmm_bitmap[frame / 8] &= ~(1 << (frame % 8));
}

static inline int bitmap_test(UINT64 frame) {
    return (g_pmm_bitmap[frame / 8] & (1 << (frame % 8))) != 0;
}

void pmm_init(void *mmap, UINTN map_size, UINTN desc_size, UINT64 fb_base, UINT64 fb_size) {
    __builtin_memset(g_pmm_bitmap, 0xFF, sizeof(g_pmm_bitmap));

    UINT64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    g_kernel_cr3 = cr3 & 0x000FFFFFFFFFF000ULL;

    if (desc_size == 0) desc_size = 48;
    UINTN entries = map_size / desc_size;
    g_free_frames = 0;
    g_total_frames = 0;

    typedef struct {
        UINT32 Type;
        UINT32 Pad;
        UINT64 PhysicalStart;
        UINT64 VirtualStart;
        UINT64 NumberOfPages;
        UINT64 Attribute;
    } EFI_MEM_DESC;

    for (UINTN i = 0; i < entries; i++) {
        EFI_MEM_DESC *desc = (EFI_MEM_DESC*)((UINT8*)mmap + i * desc_size);
        // EfiConventionalMemory = 7
        if (desc->Type == 7) {
            UINT64 start_frame = desc->PhysicalStart / PAGE_SIZE;
            UINT64 count = desc->NumberOfPages;

            for (UINT64 f = 0; f < count; f++) {
                UINT64 frame = start_frame + f;
                if (frame * PAGE_SIZE < MAX_PHYS_MEM) {
                    bitmap_clear(frame);
                    g_free_frames++;
                    g_total_frames++;
                }
            }
        }
    }

    // 1. Gesamten Kernel-Bereich (Code, BSS, feste Backbuffer, Stacks) schützen
    UINT64 k_end = (UINT64)(UINTN)&_kernel_end;
    UINT64 protect_frames = (k_end + PAGE_SIZE - 1) / PAGE_SIZE;
    if (protect_frames < KERNEL_RESERVED_FRAMES) {
        protect_frames = KERNEL_RESERVED_FRAMES;
    }
    g_safe_start_frame = protect_frames;

    for (UINT64 f = 0; f < g_safe_start_frame; f++) {
        if (!bitmap_test(f)) {
            bitmap_set(f);
            if (g_free_frames > 0) g_free_frames--;
        }
    }

    // 2. Den Framebuffer physisch vollständig reservieren!
    if (fb_base != 0 && fb_size != 0) {
        UINT64 fb_start_frame = fb_base / PAGE_SIZE;
        UINT64 fb_frame_count = (fb_size + PAGE_SIZE - 1) / PAGE_SIZE;

        for (UINT64 f = 0; f < fb_frame_count; f++) {
            UINT64 frame = fb_start_frame + f;
            if (frame < (MAX_PHYS_MEM / PAGE_SIZE)) {
                if (!bitmap_test(frame)) {
                    bitmap_set(frame);
                    if (g_free_frames > 0) g_free_frames--;
                }
            }
        }
    }
}

void* pmm_alloc_frame(void) {
    for (UINT64 f = g_safe_start_frame; f < (MAX_PHYS_MEM / PAGE_SIZE); f++) {
        if (!bitmap_test(f)) {
            bitmap_set(f);
            if (g_free_frames > 0) g_free_frames--;
            void *ptr = (void*)(UINTN)(f * PAGE_SIZE);
            __builtin_memset(ptr, 0, PAGE_SIZE);
            return ptr;
        }
    }
    return NULL;
}

void pmm_free_frame(void *phys_addr) {
    UINT64 frame = ((UINT64)(UINTN)phys_addr) / PAGE_SIZE;
    if (frame >= g_safe_start_frame && frame < MAX_PHYS_MEM / PAGE_SIZE) {
        if (bitmap_test(frame)) {
            bitmap_clear(frame);
            g_free_frames++;
        }
    }
}

void* pmm_alloc_contiguous_low(UINTN num_frames) {
    if (num_frames == 0) return NULL;
    UINT64 limit_frame = 0x100000000ULL / PAGE_SIZE; /* < 4 GB für 32-bit-User-Syscall-Kompatibilität */
    UINT64 run = 0;
    UINT64 start = g_safe_start_frame;

    for (UINT64 f = g_safe_start_frame; f < limit_frame; f++) {
        if (!bitmap_test(f)) {
            if (run == 0) start = f;
            run++;
            if (run == num_frames) {
                for (UINT64 k = 0; k < num_frames; k++) {
                    bitmap_set(start + k);
                    if (g_free_frames > 0) g_free_frames--;
                }
                void *ptr = (void*)(UINTN)(start * PAGE_SIZE);
                __builtin_memset(ptr, 0, num_frames * PAGE_SIZE);
                return ptr;
            }
        } else {
            run = 0;
        }
    }
    return NULL;
}

void pmm_free_contiguous(void *phys_addr, UINTN num_frames) {
    if (!phys_addr || num_frames == 0) return;
    UINT64 start = ((UINT64)(UINTN)phys_addr) / PAGE_SIZE;
    for (UINT64 k = 0; k < num_frames; k++) {
        pmm_free_frame((void*)(UINTN)((start + k) * PAGE_SIZE));
    }
}

static void page_table_write(UINT64 *entry, UINT64 value) {
    UINT64 saved_flags, saved_cr0;
    __asm__ volatile("pushfq; popq %0; cli; mov %%cr0, %1"
                     : "=&r"(saved_flags), "=&r"(saved_cr0)
                     :
                     : "memory");

    if (saved_cr0 & (1ULL << 16)) {
        UINT64 writable_cr0 = saved_cr0 & ~(1ULL << 16);
        __asm__ volatile("mov %0, %%cr0; mov %1, (%2); mov %3, %%cr0"
                         :
                         : "r"(writable_cr0), "r"(value), "r"(entry),
                           "r"(saved_cr0)
                         : "memory");
    } else {
        *entry = value;
    }

    __asm__ volatile("pushq %0; popfq"
                     :
                     : "r"(saved_flags)
                     : "memory", "cc");
}

static int split_1g_page(UINT64 *pdpt, UINT64 index) {
    UINT64 entry = pdpt[index];
    if (!(entry & PAGE_PRESENT) || !(entry & (1ULL << 7))) return 0;
    UINT64 *pd = (UINT64 *)pmm_alloc_frame();
    if (!pd) return 0;

    UINT64 base = entry & 0x000FFFFFC0000000ULL;
    UINT64 flags = entry & ~0x000FFFFFC0000000ULL;
    for (UINT64 i = 0; i < 512; i++)
        pd[i] = (base + i * 0x200000ULL) | flags;

    UINT64 parent_flags = entry & 0x8000000000000FFFULL;
    parent_flags &= ~(1ULL << 7);
    parent_flags &= ~(1ULL << 12);
    page_table_write(&pdpt[index], (UINT64)(UINTN)pd | parent_flags);
    return 1;
}

static int split_2m_page(UINT64 *pd, UINT64 index) {
    UINT64 entry = pd[index];
    if (!(entry & PAGE_PRESENT) || !(entry & (1ULL << 7))) return 0;
    UINT64 *pt = (UINT64 *)pmm_alloc_frame();
    if (!pt) return 0;

    UINT64 base = entry & 0x000FFFFFFFE00000ULL;
    int large_pat = (entry & (1ULL << 12)) != 0;
    UINT64 flags = entry & ~0x000FFFFFFFE00000ULL;
    flags &= ~(1ULL << 7);
    flags &= ~(1ULL << 12);
    if (large_pat) flags |= 1ULL << 7;
    for (UINT64 i = 0; i < 512; i++)
        pt[i] = (base + i * PAGE_SIZE) | flags;

    UINT64 parent_flags = entry & 0x8000000000000FFFULL;
    parent_flags &= ~(1ULL << 7);
    parent_flags &= ~(1ULL << 12);
    page_table_write(&pd[index], (UINT64)(UINTN)pt | parent_flags);
    return 1;
}

static int map_mmio_page(UINT64 *pml4, UINT64 address) {
    UINT64 pml4_index = (address >> 39) & 0x1FF;
    UINT64 pdpt_index = (address >> 30) & 0x1FF;
    UINT64 pd_index = (address >> 21) & 0x1FF;
    UINT64 pt_index = (address >> 12) & 0x1FF;

    if (!(pml4[pml4_index] & PAGE_PRESENT)) {
        UINT64 *pdpt = (UINT64 *)pmm_alloc_frame();
        if (!pdpt) return 0;
        page_table_write(&pml4[pml4_index],
                         (UINT64)(UINTN)pdpt | PAGE_PRESENT | PAGE_WRITABLE);
    }

    UINT64 *pdpt = (UINT64 *)(UINTN)(pml4[pml4_index] &
                                     0x000FFFFFFFFFF000ULL);
    if (!(pdpt[pdpt_index] & PAGE_PRESENT)) {
        UINT64 *pd = (UINT64 *)pmm_alloc_frame();
        if (!pd) return 0;
        page_table_write(&pdpt[pdpt_index],
                         (UINT64)(UINTN)pd | PAGE_PRESENT | PAGE_WRITABLE);
    } else if (pdpt[pdpt_index] & (1ULL << 7)) {
        if (!split_1g_page(pdpt, pdpt_index)) return 0;
    }

    UINT64 *pd = (UINT64 *)(UINTN)(pdpt[pdpt_index] &
                                   0x000FFFFFFFFFF000ULL);
    if (!(pd[pd_index] & PAGE_PRESENT)) {
        UINT64 *pt = (UINT64 *)pmm_alloc_frame();
        if (!pt) return 0;
        page_table_write(&pd[pd_index],
                         (UINT64)(UINTN)pt | PAGE_PRESENT | PAGE_WRITABLE);
    } else if (pd[pd_index] & (1ULL << 7)) {
        if (!split_2m_page(pd, pd_index)) return 0;
    }

    UINT64 *pt = (UINT64 *)(UINTN)(pd[pd_index] &
                                   0x000FFFFFFFFFF000ULL);
    page_table_write(&pt[pt_index],
                     (address & 0x000FFFFFFFFFF000ULL) |
                     PAGE_PRESENT | PAGE_WRITABLE | (1ULL << 3) | (1ULL << 4));
    __asm__ volatile("invlpg (%0)" : : "r"(address) : "memory");
    return 1;
}

int vmm_map_mmio_range(UINT64 physical_base, UINT64 size) {
    if (!size || physical_base + size < physical_base) return 0;
    UINT64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    UINT64 *pml4 = (UINT64 *)(UINTN)(cr3 & 0x000FFFFFFFFFF000ULL);
    UINT64 start = physical_base & ~(PAGE_SIZE - 1);
    UINT64 end = (physical_base + size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (end < physical_base) return 0;

    for (UINT64 address = start; address < end; address += PAGE_SIZE)
        if (!map_mmio_page(pml4, address)) return 0;
    return 1;
}

int vmm_enable_framebuffer_write_combining(UINT64 framebuffer_base,
                                           UINT64 framebuffer_size) {
    if (!framebuffer_base || !framebuffer_size ||
        framebuffer_base + framebuffer_size < framebuffer_base) return 0;

    UINT32 eax, ebx, ecx, edx;
    __asm__ volatile("cpuid"
                     : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                     : "a"(1), "c"(0));
    if (!(edx & (1U << 16))) return 0;

    UINT64 pat;
    UINT32 pat_low, pat_high;
    __asm__ volatile("rdmsr" : "=a"(pat_low), "=d"(pat_high) : "c"(0x277));
    pat = ((UINT64)pat_high << 32) | pat_low;
    pat = (pat & ~(0xFFULL << 32)) | (1ULL << 32);

    __asm__ volatile("wbinvd" : : : "memory");
    __asm__ volatile("wrmsr" : : "c"(0x277), "a"((UINT32)pat),
                     "d"((UINT32)(pat >> 32)) : "memory");

    UINT64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    UINT64 *pml4 = (UINT64 *)(UINTN)(cr3 & 0x000FFFFFFFFFF000ULL);
    UINT64 start = framebuffer_base & ~(PAGE_SIZE - 1);
    UINT64 end = (framebuffer_base + framebuffer_size + PAGE_SIZE - 1) &
                 ~(PAGE_SIZE - 1);

    for (UINT64 address = start; address < end; address += PAGE_SIZE) {
        UINT64 pml4_index = (address >> 39) & 0x1FF;
        UINT64 pdpt_index = (address >> 30) & 0x1FF;
        UINT64 pd_index = (address >> 21) & 0x1FF;
        UINT64 pt_index = (address >> 12) & 0x1FF;
        if (!(pml4[pml4_index] & PAGE_PRESENT)) return 0;

        UINT64 *pdpt = (UINT64 *)(UINTN)(pml4[pml4_index] &
                                         0x000FFFFFFFFFF000ULL);
        if (!(pdpt[pdpt_index] & PAGE_PRESENT)) return 0;
        if (pdpt[pdpt_index] & (1ULL << 7)) {
            if (!split_1g_page(pdpt, pdpt_index)) return 0;
        }

        UINT64 *pd = (UINT64 *)(UINTN)(pdpt[pdpt_index] &
                                       0x000FFFFFFFFFF000ULL);
        if (!(pd[pd_index] & PAGE_PRESENT)) return 0;
        if (pd[pd_index] & (1ULL << 7)) {
            if (!split_2m_page(pd, pd_index)) return 0;
        }

        UINT64 *pt = (UINT64 *)(UINTN)(pd[pd_index] &
                                       0x000FFFFFFFFFF000ULL);
        if (!(pt[pt_index] & PAGE_PRESENT)) return 0;
        UINT64 entry = pt[pt_index];
        entry &= ~((1ULL << 3) | (1ULL << 4) | (1ULL << 7));
        entry |= 1ULL << 7;
        page_table_write(&pt[pt_index], entry);
    }

    __asm__ volatile("wbinvd" : : : "memory");
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    return 1;
}

UINT64 pmm_get_free_memory_bytes(void) {
    return g_free_frames * PAGE_SIZE;
}

UINT64* vmm_create_address_space(void) {
    UINT64 *pml4 = (UINT64*)pmm_alloc_frame();
    if (!pml4) return NULL;
    __builtin_memset(pml4, 0, PAGE_SIZE);

    UINT64 *k_pml4 = (UINT64*)(UINTN)g_kernel_cr3;

    // 1. Kernel-Space (Higher Half, 256 bis 511) kopieren
    for (int i = 256; i < 512; i++) {
        pml4[i] = k_pml4[i];
    }

    // 2. Untere 512 GB für Userland mit PAGE_USER freischalten!
    pml4[0] = k_pml4[0] | PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER;

    // 3. Sign-Extension Schutz
    pml4[511] = pml4[0];

    return pml4;
}

int vmm_map_page(UINT64 *pml4, UINT64 virt_addr, UINT64 phys_addr, UINT64 flags) {
    UINT64 pml4_idx = (virt_addr >> 39) & 0x1FF;
    UINT64 pdpt_idx = (virt_addr >> 30) & 0x1FF;
    UINT64 pd_idx   = (virt_addr >> 21) & 0x1FF;
    UINT64 pt_idx   = (virt_addr >> 12) & 0x1FF;

    if (!(pml4[pml4_idx] & PAGE_PRESENT)) {
        void *frame = pmm_alloc_frame();
        if (!frame) return 0;
        page_table_write(&pml4[pml4_idx],
                         ((UINT64)(UINTN)frame) | PAGE_PRESENT | PAGE_WRITABLE |
                         (flags & PAGE_USER));
    } else if (flags & PAGE_USER) {
        page_table_write(&pml4[pml4_idx],
                         (pml4[pml4_idx] | PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) &
                         ~(1ULL << 63));
    }
    UINT64 *pdpt = (UINT64*)(UINTN)(pml4[pml4_idx] & 0x000FFFFFFFFFF000ULL);

    if (!(pdpt[pdpt_idx] & PAGE_PRESENT)) {
        void *frame = pmm_alloc_frame();
        if (!frame) return 0;
        page_table_write(&pdpt[pdpt_idx],
                         ((UINT64)(UINTN)frame) | PAGE_PRESENT | PAGE_WRITABLE |
                         (flags & PAGE_USER));
    } else {
        if (pdpt[pdpt_idx] & (1ULL << 7)) {
            if (!split_1g_page(pdpt, pdpt_idx)) return 0;
        }
        if (flags & PAGE_USER) {
            page_table_write(&pdpt[pdpt_idx],
                             (pdpt[pdpt_idx] | PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) &
                             ~(1ULL << 63));
        }
    }
    UINT64 *pd = (UINT64*)(UINTN)(pdpt[pdpt_idx] & 0x000FFFFFFFFFF000ULL);

    if (!(pd[pd_idx] & PAGE_PRESENT)) {
        void *frame = pmm_alloc_frame();
        if (!frame) return 0;
        page_table_write(&pd[pd_idx],
                         ((UINT64)(UINTN)frame) | PAGE_PRESENT | PAGE_WRITABLE |
                         (flags & PAGE_USER));
    } else {
        if (pd[pd_idx] & (1ULL << 7)) {
            if (!split_2m_page(pd, pd_idx)) return 0;
        }
        if (flags & PAGE_USER) {
            page_table_write(&pd[pd_idx],
                             (pd[pd_idx] | PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) &
                             ~(1ULL << 63));
        }
    }
    UINT64 *pt = (UINT64*)(UINTN)(pd[pd_idx] & 0x000FFFFFFFFFF000ULL);

    page_table_write(&pt[pt_idx],
                     (phys_addr & 0x000FFFFFFFFFF000ULL) |
                     flags | PAGE_PRESENT);
    __asm__ volatile("invlpg (%0)" : : "r"(virt_addr) : "memory");
    return 1;
}

void vmm_unmap_page(UINT64 *pml4, UINT64 virt_addr) {
    UINT64 pml4_idx = (virt_addr >> 39) & 0x1FF;
    UINT64 pdpt_idx = (virt_addr >> 30) & 0x1FF;
    UINT64 pd_idx   = (virt_addr >> 21) & 0x1FF;
    UINT64 pt_idx   = (virt_addr >> 12) & 0x1FF;

    if (!(pml4[pml4_idx] & PAGE_PRESENT)) return;
    UINT64 *pdpt = (UINT64*)(UINTN)(pml4[pml4_idx] & 0x000FFFFFFFFFF000ULL);

    if (!(pdpt[pdpt_idx] & PAGE_PRESENT) || (pdpt[pdpt_idx] & (1ULL << 7))) return;
    UINT64 *pd = (UINT64*)(UINTN)(pdpt[pdpt_idx] & 0x000FFFFFFFFFF000ULL);

    if (!(pd[pd_idx] & PAGE_PRESENT) || (pd[pd_idx] & (1ULL << 7))) return;
    UINT64 *pt = (UINT64*)(UINTN)(pd[pd_idx] & 0x000FFFFFFFFFF000ULL);

    if (pt[pt_idx] & PAGE_PRESENT) {
        void *phys = (void*)(UINTN)(pt[pt_idx] & 0x000FFFFFFFFFF000ULL);
        pmm_free_frame(phys);
        page_table_write(&pt[pt_idx], 0);
        __asm__ volatile("invlpg (%0)" : : "r"(virt_addr) : "memory");
    }
}

void vmm_destroy_address_space(UINT64 *pml4) {
    if (!pml4) return;

    for (int pml4_i = 1; pml4_i < 256; pml4_i++) {
        if (pml4[pml4_i] & PAGE_PRESENT) {
            UINT64 *pdpt = (UINT64*)(UINTN)(pml4[pml4_i] & 0x000FFFFFFFFFF000ULL);
            for (int pdpt_i = 0; pdpt_i < 512; pdpt_i++) {
                if (pdpt[pdpt_i] & PAGE_PRESENT) {
                    UINT64 *pd = (UINT64*)(UINTN)(pdpt[pdpt_i] & 0x000FFFFFFFFFF000ULL);
                    for (int pd_i = 0; pd_i < 512; pd_i++) {
                        if (pd[pd_i] & PAGE_PRESENT) {
                            UINT64 *pt = (UINT64*)(UINTN)(pd[pd_i] & 0x000FFFFFFFFFF000ULL);
                            for (int pt_i = 0; pt_i < 512; pt_i++) {
                                if (pt[pt_i] & PAGE_PRESENT) {
                                    void *frame = (void*)(UINTN)(pt[pt_i] & 0x000FFFFFFFFFF000ULL);
                                    pmm_free_frame(frame);
                                }
                            }
                            pmm_free_frame(pt);
                        }
                    }
                    pmm_free_frame(pd);
                }
            }
            pmm_free_frame(pdpt);
        }
    }
    pmm_free_frame(pml4);
}

int vmm_handle_page_fault(UINT64 *pml4, UINT64 fault_addr, UINT64 heap_start, UINT64 heap_end) {
    if (fault_addr >= heap_start && fault_addr < heap_end) {
        void *frame = pmm_alloc_frame();
        if (!frame) return 0;

        UINT64 page_aligned = fault_addr & ~0xFFFULL;
        return vmm_map_page(pml4, page_aligned, (UINT64)(UINTN)frame, PAGE_WRITABLE | PAGE_USER);
    }
    return 0;
}