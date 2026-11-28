#include <stddef.h>
#include <stdint.h>
#include "sched.h"
#include "syscall.h"
#include "gfx.h"
#include "pmm_vmm.h"
#include "font.h"
#include "loader.h"

int  load_and_run_app(const char *filename);
void enable_user_paging(void);

extern void klog(const char *s);
extern void klog_hex(UINT64 val);
extern void klog_dec(UINT64 val);

#ifndef NULL
#define NULL ((void*)0)
#endif

void swap_buffers(void);

#define LAPIC_ID            0x0020
#define LAPIC_EOI           0x00B0
#define LAPIC_SVR           0x00F0
#define LAPIC_LVT_TIMER     0x0320
#define LAPIC_TIMER_INITCNT 0x0380
#define LAPIC_TIMER_CURRCNT 0x0390
#define LAPIC_TIMER_DIV     0x03E0

static UINTN g_lapic_base = 0xFEE00000ULL;
static int g_multitasking_active = 0;
Task g_tasks[MAX_TASKS] __attribute__((aligned(64)));
extern int g_app_win_ids[MAX_TASKS];
static int g_current_task_idx = 0;
static int g_total_tasks = 1;
static UINT64 g_kernel_cr3 = 0;

static UINT8 g_task_kernel_stacks[MAX_TASKS][KERNEL_STACK_SIZE] __attribute__((aligned(4096)));
static UINT8 g_exception_stack[65536]                           __attribute__((aligned(16)));

typedef struct __attribute__((packed)) {
    UINT16 limit_low;
    UINT16 base_low;
    UINT8  base_mid;
    UINT8  access;
    UINT8  granularity;
    UINT8  base_high;
    UINT32 base_upper;
    UINT32 reserved;
} GdtTssEntry;

typedef struct __attribute__((packed)) {
    UINT16 limit;
    UINT64 base;
} GdtPtr;

typedef struct __attribute__((packed)) {
    UINT16 offset_low;
    UINT16 selector;
    UINT8  ist;
    UINT8  type_attr;
    UINT16 offset_mid;
    UINT32 offset_high;
    UINT32 zero;
} IdtEntry;

typedef struct __attribute__((packed)) {
    UINT16 limit;
    UINT64 base;
} IdtPtr;

static UINT64 g_gdt[8] __attribute__((aligned(64)));
static TSS64 g_tss __attribute__((aligned(64)));
static IdtEntry g_idt[256] __attribute__((aligned(16)));

typedef struct __attribute__((packed)) {
    UINT64 r15, r14, r13, r12, r11, r10, r9, r8;
    UINT64 rbp, rdi, rsi, rdx, rcx, rbx, rax;
    UINT64 vector;
    UINT64 error_code;
    UINT64 rip;
    UINT64 cs;
    UINT64 rflags;
    UINT64 rsp;
    UINT64 ss;
} ExceptionContext;

static inline void outb(unsigned short port, unsigned char val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline void lapic_write(UINT32 reg, UINT32 val) {
    *(volatile UINT32*)(g_lapic_base + reg) = val;
}

static inline UINT64 rdmsr(UINT32 msr) {
    UINT32 low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((UINT64)high << 32) | low;
}

static inline void wrmsr(UINT32 msr, UINT64 val) {
    UINT32 low = (UINT32)(val & 0xFFFFFFFF);
    UINT32 high = (UINT32)(val >> 32);
    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr));
}

static void disable_legacy_pic(void) {
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
}

void task_push_event(int task_id, int type, int x, int y, char key, int sx, int sy) {
    if (task_id < 0 || task_id >= MAX_TASKS) return;
    Task *t = &g_tasks[task_id];
    if (t->state == TASK_UNUSED || t->state == TASK_DEAD) return;

    UINT32 next = (t->event_queue.head + 1) % TASK_EVENT_QUEUE_SIZE;
    if (next != t->event_queue.tail) {
        t->event_queue.buffer[t->event_queue.head].type = type;
        t->event_queue.buffer[t->event_queue.head].x = x;
        t->event_queue.buffer[t->event_queue.head].y = y;
        t->event_queue.buffer[t->event_queue.head].key = key;
        t->event_queue.buffer[t->event_queue.head].scroll_x = sx;
        t->event_queue.buffer[t->event_queue.head].scroll_y = sy;
        t->event_queue.head = next;
    }
}

int task_pop_event(int task_id, UserEvent *out_ev) {
    if (task_id < 0 || task_id >= MAX_TASKS || !out_ev) return 0;
    Task *t = &g_tasks[task_id];
    if (t->event_queue.head == t->event_queue.tail) return 0;

    *out_ev = t->event_queue.buffer[t->event_queue.tail];
    t->event_queue.tail = (t->event_queue.tail + 1) % TASK_EVENT_QUEUE_SIZE;
    return 1;
}

void kernel_exception_handler_c(ExceptionContext *ctx) {
    UINT64 fault_cr2 = 0;
    if (ctx->vector == 14) {
        __asm__ volatile("mov %%cr2, %0" : "=r"(fault_cr2));
        Task *cur = &g_tasks[g_current_task_idx];

        if (cur->is_user && cur->cr3_pml4) {
            if (vmm_handle_page_fault(cur->cr3_pml4, fault_cr2, cur->heap_start, cur->heap_max)) {
                return;
            }
        }
    }

    klog("\n==================== [EXCEPTION CRASH DUMP] ====================\n");
    klog("Task Name : "); klog(g_tasks[g_current_task_idx].name); klog("\n");
    klog("Vector    : "); klog_dec(ctx->vector);
    if (ctx->vector == 6) klog(" (#UD Invalid Opcode)\n");
    else if (ctx->vector == 13) klog(" (#GP General Protection)\n");
    else if (ctx->vector == 14) klog(" (#PF Page Fault)\n");
    else klog("\n");
    if (ctx->rip > 0x100000ULL && ctx->rip < 0x100000000ULL) {
        klog("Opcodes   : "); klog_hex(*(volatile UINT64 *)(UINTN)ctx->rip); klog("\n");
    }
    klog("Error Code: "); klog_hex(ctx->error_code); klog("\n");
    klog("RIP       : "); klog_hex(ctx->rip); klog("\n");
    klog("RSP       : "); klog_hex(ctx->rsp); klog("\n");
    klog("CS        : "); klog_hex(ctx->cs);
    if (ctx->cs == 0x08) klog(" (KERNEL MODE - Ring 0)\n");
    else if (ctx->cs == 0x23) klog(" (USER MODE - Ring 3)\n");
    else klog("\n");

    if (ctx->vector == 14) {
        klog("CR2       : "); klog_hex(fault_cr2); klog(" (Fehlerhafte Adresse)\n");
    }
    klog("================================================================\n\n");

    task_exit();
}

__attribute__((naked, used)) static void common_exc_stub(void) {
    __asm__ volatile(
        "cld\n\t"
        "pushq %rax; pushq %rbx; pushq %rcx; pushq %rdx\n\t"
        "pushq %rsi; pushq %rdi; pushq %rbp; pushq %r8\n\t"
        "pushq %r9;  pushq %r10; pushq %r11; pushq %r12\n\t"
        "pushq %r13; pushq %r14; pushq %r15\n\t"
        "movq %rsp, %rdi\n\t"
        "call kernel_exception_handler_c\n\t"
        "popq %r15; popq %r14; popq %r13; popq %r12\n\t"
        "popq %r11; popq %r10; popq %r9;  popq %r8\n\t"
        "popq %rbp; popq %rdi; popq %rsi; popq %rdx\n\t"
        "popq %rcx; popq %rbx; popq %rax\n\t"
        "addq $16, %rsp\n\t"
        "iretq\n\t"
    );
}

__attribute__((naked)) static void exc_stub_0(void)  { __asm__ volatile("pushq $0; pushq $0; jmp common_exc_stub\n\t"); }
__attribute__((naked)) static void exc_stub_6(void)  { __asm__ volatile("pushq $0; pushq $6; jmp common_exc_stub\n\t"); }
__attribute__((naked)) static void exc_stub_8(void)  { __asm__ volatile("pushq $8; jmp common_exc_stub\n\t"); }
__attribute__((naked)) static void exc_stub_13(void) { __asm__ volatile("pushq $13; jmp common_exc_stub\n\t"); }
__attribute__((naked)) static void exc_stub_14(void) { __asm__ volatile("pushq $14; jmp common_exc_stub\n\t"); }

__attribute__((naked)) static void syscall_int80_isr(void) {
    __asm__ volatile(
        "cld\n\t"
        "pushq %rax; pushq %rbx; pushq %rcx; pushq %rdx\n\t"
        "pushq %rsi; pushq %rdi; pushq %rbp; pushq %r8\n\t"
        "pushq %r9;  pushq %r10; pushq %r11; pushq %r12\n\t"
        "pushq %r13; pushq %r14; pushq %r15\n\t"

        "movq %r10, %r8\n\t"
        "movq %rdx, %rcx\n\t"
        "movq %rsi, %rdx\n\t"
        "movq %rdi, %rsi\n\t"
        "movq %rax, %rdi\n\t"

        "call syscall_handler_c\n\t"

        "popq %r15; popq %r14; popq %r13; popq %r12\n\t"
        "popq %r11; popq %r10; popq %r9;  popq %r8\n\t"
        "popq %rbp; popq %rdi; popq %rsi; popq %rdx\n\t"
        "popq %rcx; popq %rbx;\n\t"
        "addq $8, %rsp\n\t"
        "iretq\n\t"
    );
}

UINT64 sched_schedule_c(UINT64 current_rsp) {
    if (!g_multitasking_active) {
        lapic_write(LAPIC_EOI, 0);
        return current_rsp;
    }

    g_tasks[g_current_task_idx].rsp = current_rsp;
    __asm__ volatile("fxsave64 (%0)" : : "r"(&g_tasks[g_current_task_idx].fxsave_area[0]) : "memory");
    g_tasks[g_current_task_idx].ticks_run++;

    for (int i = 0; i < MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_SLEEPING) {
            if (g_tasks[i].sleep_ticks > 0) g_tasks[i].sleep_ticks--;
            if (g_tasks[i].sleep_ticks == 0) g_tasks[i].state = TASK_READY;
        }
    }

    int next = 0;
    for (int i = 1; i <= MAX_TASKS; i++) {
        int cand = (g_current_task_idx + i) % MAX_TASKS;
        if (cand != 0 && (g_tasks[cand].state == TASK_READY || g_tasks[cand].state == TASK_RUNNING)) {
            next = cand;
            break;
        }
    }

    if (g_tasks[g_current_task_idx].state == TASK_RUNNING && g_current_task_idx != next) {
        g_tasks[g_current_task_idx].state = TASK_READY;
    }

    g_current_task_idx = next;
    g_tasks[g_current_task_idx].state = TASK_RUNNING;
    g_tss.rsp0 = (UINT64)(g_tasks[g_current_task_idx].stack_base + KERNEL_STACK_SIZE);

    UINT64 target_cr3 = g_tasks[g_current_task_idx].cr3_pml4 ?
                        (UINT64)(UINTN)g_tasks[g_current_task_idx].cr3_pml4 : g_kernel_cr3;
    __asm__ volatile("mov %0, %%cr3" : : "r"(target_cr3) : "memory");

    if (g_tasks[g_current_task_idx].is_user) {
        __asm__ volatile(
            "movw $0x1B, %%ax\n\t"
            "movw %%ax, %%ds\n\t"
            "movw %%ax, %%es\n\t"
            : : : "rax"
        );
    } else {
        __asm__ volatile(
            "movw $0x10, %%ax\n\t"
            "movw %%ax, %%ds\n\t"
            "movw %%ax, %%es\n\t"
            : : : "rax"
        );
    }

    __asm__ volatile("fxrstor64 (%0)" : : "r"(&g_tasks[g_current_task_idx].fxsave_area[0]) : "memory");

    lapic_write(LAPIC_EOI, 0);
    return g_tasks[g_current_task_idx].rsp;
}

__attribute__((naked)) void apic_timer_isr(void) {
    __asm__ volatile(
        "cld\n\t"
        "pushq %rax; pushq %rbx; pushq %rcx; pushq %rdx\n\t"
        "pushq %rsi; pushq %rdi; pushq %rbp; pushq %r8\n\t"
        "pushq %r9;  pushq %r10; pushq %r11; pushq %r12\n\t"
        "pushq %r13; pushq %r14; pushq %r15\n\t"
        "movq %rsp, %rdi\n\t"
        "call sched_schedule_c\n\t"
        "movq %rax, %rsp\n\t"
        "popq %r15; popq %r14; popq %r13; popq %r12\n\t"
        "popq %r11; popq %r10; popq %r9;  popq %r8\n\t"
        "popq %rbp; popq %rdi; popq %rsi; popq %rdx\n\t"
        "popq %rcx; popq %rbx; popq %rax\n\t"
        "iretq\n\t"
    );
}

static void register_idt_entry(int vector, UINT64 isr_addr, UINT8 ist, UINT8 dpl) {
    UINT8 type_attr = (UINT8)(0x8E | (dpl << 5));
    g_idt[vector].offset_low = (UINT16)(isr_addr & 0xFFFF);
    g_idt[vector].selector = KERNEL_CS;
    g_idt[vector].ist = ist;
    g_idt[vector].type_attr = type_attr;
    g_idt[vector].offset_mid = (UINT16)((isr_addr >> 16) & 0xFFFF);
    g_idt[vector].offset_high = (UINT32)(isr_addr >> 32);
    g_idt[vector].zero = 0;
}

static void init_gdt_and_tss(void) {
    __builtin_memset(g_gdt, 0, sizeof(g_gdt));
    __builtin_memset(&g_tss, 0, sizeof(g_tss));

    g_gdt[0] = 0x0000000000000000ULL;
    g_gdt[1] = 0x00AF9A000000FFFFULL;
    g_gdt[2] = 0x00CF92000000FFFFULL;
    g_gdt[3] = 0x00CFF2000000FFFFULL;
    g_gdt[4] = 0x00AFFA000000FFFFULL;

    GdtTssEntry *tss_desc = (GdtTssEntry*)&g_gdt[5];
    UINT64 tss_base = (UINT64)(UINTN)&g_tss;
    UINT32 tss_limit = sizeof(TSS64) - 1;

    tss_desc->limit_low = (UINT16)(tss_limit & 0xFFFF);
    tss_desc->base_low = (UINT16)(tss_base & 0xFFFF);
    tss_desc->base_mid = (UINT8)((tss_base >> 16) & 0xFF);
    tss_desc->access = 0x89;
    tss_desc->granularity = 0x00;
    tss_desc->base_high = (UINT8)((tss_base >> 24) & 0xFF);
    tss_desc->base_upper = (UINT32)(tss_base >> 32);
    tss_desc->reserved = 0;

    g_tss.ist1 = (UINT64)(g_exception_stack + sizeof(g_exception_stack));
    g_tss.rsp0 = (UINT64)(g_task_kernel_stacks[0] + KERNEL_STACK_SIZE);
    g_tss.iomap_base = sizeof(TSS64);

    GdtPtr gdtr;
    gdtr.limit = sizeof(g_gdt) - 1;
    gdtr.base = (UINT64)(UINTN)g_gdt;

    __asm__ volatile("lgdt %0" : : "m"(gdtr));
    __asm__ volatile("ltr %0" : : "r"((UINT16)TSS_SEL));
    __asm__ volatile("movw %0, %%ds; movw %0, %%es; movw %0, %%ss" : : "r"((UINT16)KERNEL_DS));

    __asm__ volatile(
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        : : : "rax", "memory"
    );
}

int task_create(const char *name, TaskEntry entry) {
    if (!entry) return -1;
    int slot = -1;
    for (int i = 1; i < MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_DEAD) {
            slot = i; break;
        }
    }
    if (slot == -1) return -1;

    Task *t = &g_tasks[slot];
    t->id = slot;
    t->is_user = 0;
    t->tty_id = 1;
    t->cr3_pml4 = NULL;
    t->exec_base = 0;
    t->exec_pages = 0;
    t->stack_base = g_task_kernel_stacks[slot];
    t->user_stack_base = NULL;
    int p = 0; while (name && name[p] && p < 31) { t->name[p] = name[p]; p++; } t->name[p] = '\0';

    t->event_queue.head = 0;
    t->event_queue.tail = 0;

    __builtin_memset(t->fxsave_area, 0, sizeof(t->fxsave_area));
    *(UINT16*)&t->fxsave_area[0] = 0x037F;
    *(UINT32*)&t->fxsave_area[24] = 0x1F80;

    UINT64 *sp = (UINT64*)(t->stack_base + KERNEL_STACK_SIZE);
    sp = (UINT64*)((UINT64)sp & ~0xFULL);

    *(--sp) = (UINT64)KERNEL_DS;
    *(--sp) = (UINT64)(t->stack_base + KERNEL_STACK_SIZE - 24);
    *(--sp) = 0x202;
    *(--sp) = (UINT64)KERNEL_CS;
    *(--sp) = (UINT64)entry;
    for (int r = 0; r < 15; r++) *(--sp) = 0;

    t->rsp = (UINT64)sp;
    t->state = TASK_READY;
    t->sleep_ticks = 0;
    t->ticks_run = 0;
    g_total_tasks++;
    return slot;
}

int task_create_user(const char *name, UINT64 entry_point, UINT64 *cr3_pml4, UINT64 heap_start, UINT64 heap_max) {
    if (!entry_point || !cr3_pml4) return -1;
    int slot = -1;
    for (int i = 1; i < MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_DEAD) {
            slot = i; break;
        }
    }
    if (slot == -1) return -1;

    UINTN stack_pages = TASK_STACK_SIZE / PAGE_SIZE;
    UINT8 *user_stack = (UINT8 *)pmm_alloc_contiguous_low(stack_pages);
    if (!user_stack) return -1;

    UINT64 stack_bottom = (UINT64)(UINTN)user_stack;
    for (UINT64 va = stack_bottom; va < stack_bottom + TASK_STACK_SIZE; va += PAGE_SIZE) {
        if (!vmm_map_page(cr3_pml4, va, va, PAGE_WRITABLE | PAGE_USER)) {
            pmm_free_contiguous(user_stack, stack_pages);
            return -1;
        }
    }

    Task *t = &g_tasks[slot];
    t->id = slot;
    t->is_user = 1;
    t->tty_id = (g_current_task_idx >= 0 && g_current_task_idx < MAX_TASKS)
                    ? g_tasks[g_current_task_idx].tty_id : 1;
    t->cr3_pml4 = cr3_pml4;
    t->heap_start = heap_start;
    t->heap_break = heap_start;
    t->heap_max = heap_max;
    t->exec_base = 0;
    t->exec_pages = 0;
    t->stack_base = g_task_kernel_stacks[slot];
    t->user_stack_base = user_stack;
    int p = 0; while (name && name[p] && p < 31) { t->name[p] = name[p]; p++; } t->name[p] = '\0';

    t->event_queue.head = 0;
    t->event_queue.tail = 0;

    __builtin_memset(t->fxsave_area, 0, sizeof(t->fxsave_area));
    *(UINT16*)&t->fxsave_area[0] = 0x037F;
    *(UINT32*)&t->fxsave_area[24] = 0x1F80;

    UINT64 user_rsp = (UINT64)(t->user_stack_base + TASK_STACK_SIZE - 64);
    user_rsp = (user_rsp & ~0xFULL) - 8;

    UINT64 *sp = (UINT64*)(t->stack_base + KERNEL_STACK_SIZE);
    sp = (UINT64*)((UINT64)sp & ~0xFULL);

    *(--sp) = (UINT64)USER_DS;
    *(--sp) = user_rsp;
    *(--sp) = 0x202;
    *(--sp) = (UINT64)USER_CS;
    *(--sp) = (UINT64)entry_point;

    for (int r = 0; r < 15; r++) *(--sp) = 0;

    t->rsp = (UINT64)sp;
    t->state = TASK_READY;
    t->sleep_ticks = 0;
    t->ticks_run = 0;
    g_total_tasks++;

    loader_map_all_to_pml4(cr3_pml4);

    return slot;
}

static int app_basename_equal(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *aa = a, *bb = b;
    for (const char *p = a; *p; p++) if (*p == '/' || *p == '\\') aa = p + 1;
    for (const char *p = b; *p; p++) if (*p == '/' || *p == '\\') bb = p + 1;

    while (*aa || *bb) {
        char ca = *aa, cb = *bb;
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
        if (*aa) aa++;
        if (*bb) bb++;
    }
    return 1;
}

void gfx_restore_task_window(int task_id);

int task_spawn_app_on_tty(const char *filename, int tty_id) {
    if (!filename || !filename[0]) return -1;
    if (tty_id < 1 || tty_id > 8) return -1;

    int running = task_find_app_on_tty(filename, tty_id);
    if (running >= 0) {
        gfx_restore_task_window(running);
        return running;
    }

    int task_id = load_and_run_app(filename);
    if (task_id <= 0 || task_id >= MAX_TASKS) return -1;
    g_tasks[task_id].tty_id = tty_id;
    return task_id;
}

int task_find_app_on_tty(const char *filename, int tty_id) {
    if (!filename || !filename[0] || tty_id < 1 || tty_id > 8) return -1;
    for (int i = 1; i < MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_DEAD) continue;
        if (!g_tasks[i].is_user) continue;
        if (g_tasks[i].tty_id != tty_id) continue;
        if (app_basename_equal(g_tasks[i].name, filename)) return i;
    }
    return -1;
}

void task_kill_user(int task_id) {
    if (task_id <= 0 || task_id >= MAX_TASKS || task_id == g_current_task_idx) return;
    Task *task = &g_tasks[task_id];
    if (!task->is_user || task->state == TASK_UNUSED || task->state == TASK_DEAD) return;

    if (g_app_win_ids[task_id] >= 0) {
        gfx_close_surface_silent(g_app_win_ids[task_id]);
        g_app_win_ids[task_id] = -1;
    }
    task->state = TASK_DEAD;
    if (task->cr3_pml4) {
        vmm_destroy_address_space(task->cr3_pml4);
        task->cr3_pml4 = NULL;
    }
    if (task->user_stack_base) {
        pmm_free_contiguous(task->user_stack_base, TASK_STACK_SIZE / PAGE_SIZE);
        task->user_stack_base = NULL;
    }
    if (task->exec_base && task->exec_pages) {
        pmm_free_contiguous((void*)(UINTN)task->exec_base, task->exec_pages);
        task->exec_base = 0;
        task->exec_pages = 0;
    }
    if (g_total_tasks > 1) g_total_tasks--;
}

void task_kill_app_on_tty(const char *filename, int tty_id) {
    if (!filename) return;
    for (int i = 1; i < MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_DEAD ||
            !g_tasks[i].is_user || g_tasks[i].tty_id != tty_id ||
            !app_basename_equal(g_tasks[i].name, filename)) continue;
        task_kill_user(i);
    }
}

void task_kill_tty_user_tasks(int tty_id) {
    if (tty_id < 1 || tty_id > 8) return;
    for (int i = 1; i < MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_DEAD ||
            !g_tasks[i].is_user || g_tasks[i].tty_id != tty_id) continue;
        task_kill_user(i);
    }
}

int task_spawn_app(const char *filename) {
    int tty_id = task_get_tty_id(g_current_task_idx);
    if (tty_id < 1 || tty_id > 8) tty_id = 1;
    return task_spawn_app_on_tty(filename, tty_id);
}

int task_get_tty_id(int task_id) {
    if (task_id < 0 || task_id >= MAX_TASKS) return 1;
    int tty_id = g_tasks[task_id].tty_id;
    return tty_id >= 1 && tty_id <= 8 ? tty_id : 1;
}

void task_yield(void) {
    __asm__ volatile("int $0x40");
}

void task_sleep(UINT32 ticks) {
    if (ticks == 0) return;
    g_tasks[g_current_task_idx].sleep_ticks = ticks;
    g_tasks[g_current_task_idx].state = TASK_SLEEPING;

    __asm__ volatile("int $0x40");

    while (g_tasks[g_current_task_idx].state == TASK_SLEEPING) {
        __asm__ volatile("sti; pause");
    }
}

void task_exit(void) {
    Task *cur = &g_tasks[g_current_task_idx];
    cur->state = TASK_DEAD;

    if (g_current_task_idx >= 0 && g_current_task_idx < MAX_TASKS) {
        g_app_win_ids[g_current_task_idx] = -1;
    }

    if (cur->cr3_pml4) {
        __asm__ volatile("mov %0, %%cr3" : : "r"(g_kernel_cr3) : "memory");
        vmm_destroy_address_space(cur->cr3_pml4);
        cur->cr3_pml4 = NULL;
    }

    if (cur->user_stack_base) {
        pmm_free_contiguous(cur->user_stack_base, TASK_STACK_SIZE / PAGE_SIZE);
        cur->user_stack_base = NULL;
    }

    if (cur->exec_base && cur->exec_pages) {
        pmm_free_contiguous((void*)(UINTN)cur->exec_base, cur->exec_pages);
        cur->exec_base = 0;
        cur->exec_pages = 0;
    }

    if (g_total_tasks > 1) g_total_tasks--;

    while (1) {
        __asm__ volatile("int $0x40");
    }
}

int task_get_current_id(void) { return g_current_task_idx; }
int task_get_count(void) { return g_total_tasks; }
Task* task_get_current(void) { return &g_tasks[g_current_task_idx]; }

void sched_sysrq_dump_tasks(int sleeping_only) {
    for (int i = 0; i < MAX_TASKS; i++) {
        Task *task = &g_tasks[i];
        if (task->state == TASK_UNUSED || task->state == TASK_DEAD) continue;
        if (sleeping_only && task->state != TASK_SLEEPING) continue;

        klog("  pid=");
        klog_dec((UINT64)task->id);
        klog(" tty=");
        klog_dec((UINT64)task->tty_id);
        klog(" state=");
        klog_dec((UINT64)task->state);
        klog(" ticks=");
        klog_dec((UINT64)task->ticks_run);
        klog(" name=");
        klog(task->name);
        klog("\n");
    }
}

void sched_init(void) {
    __builtin_memset(g_tasks, 0, sizeof(g_tasks));
    g_tasks[0].id = 0;
    __builtin_memcpy(g_tasks[0].name, "KernelIdle", 11);
    g_tasks[0].state = TASK_RUNNING;
    g_tasks[0].stack_base = g_task_kernel_stacks[0];
    g_tasks[0].cr3_pml4 = NULL;
    g_tasks[0].event_queue.head = 0;
    g_tasks[0].event_queue.tail = 0;

    *(UINT16*)&g_tasks[0].fxsave_area[0] = 0x037F;
    *(UINT32*)&g_tasks[0].fxsave_area[24] = 0x1F80;
    g_current_task_idx = 0;
    g_total_tasks = 1;

    UINT64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    g_kernel_cr3 = cr3 & 0x000FFFFFFFFFF000ULL;

    init_gdt_and_tss();
    disable_legacy_pic();

    UINT64 apic_msr = rdmsr(0x1B);
    if (!(apic_msr & (1ULL << 11))) {
        wrmsr(0x1B, apic_msr | (1ULL << 11));
        apic_msr = rdmsr(0x1B);
    }
    g_lapic_base = apic_msr & 0x000FFFFFFFFFF000ULL;
    if (!g_lapic_base) g_lapic_base = 0xFEE00000ULL;
    (void)vmm_map_mmio_range((UINT64)g_lapic_base, 0x1000);

    IdtPtr old_idtr;
    __asm__ volatile("sidt %0" : "=m"(old_idtr));
    if (old_idtr.base && old_idtr.limit > 0) {
        UINTN limit_bytes = (UINTN)old_idtr.limit + 1;
        UINTN copy_sz = limit_bytes < sizeof(g_idt) ? limit_bytes : sizeof(g_idt);
        __builtin_memcpy(g_idt, (void*)old_idtr.base, copy_sz);
    }

    register_idt_entry(0,  (UINT64)exc_stub_0,  1, 0);
    register_idt_entry(6,  (UINT64)exc_stub_6,  1, 0);
    register_idt_entry(8,  (UINT64)exc_stub_8,  1, 0);
    register_idt_entry(13, (UINT64)exc_stub_13, 1, 0);
    register_idt_entry(14, (UINT64)exc_stub_14, 1, 0);

    register_idt_entry(APIC_TIMER_VECTOR, (UINT64)apic_timer_isr, 0, 0);
    register_idt_entry(SYSCALL_INT_VECTOR, (UINT64)syscall_int80_isr, 0, 3);

    IdtPtr new_idtr;
    new_idtr.limit = sizeof(g_idt) - 1;
    new_idtr.base = (UINT64)(UINTN)g_idt;
    __asm__ volatile("lidt %0" : : "m"(new_idtr));

    lapic_write(LAPIC_SVR, 0x1FF);
    lapic_write(LAPIC_TIMER_DIV, 0x03);

    lapic_write(LAPIC_LVT_TIMER, (1U << 16) | (1U << 17) | APIC_TIMER_VECTOR);
    lapic_write(LAPIC_TIMER_INITCNT, 0);
}

void sched_start(void) {
    enable_user_paging();
    g_multitasking_active = 1;

    lapic_write(LAPIC_LVT_TIMER, (1U << 17) | APIC_TIMER_VECTOR);
    lapic_write(LAPIC_TIMER_INITCNT, 0x100000);

    __asm__ volatile(
        "sti\n\t"
        "int $0x40\n\t"
    );
}