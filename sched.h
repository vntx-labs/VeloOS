#ifndef SCHED_H
#define SCHED_H

#include <stdint.h>
#include <velo/syscall.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
typedef void      VOID;
#endif

#define MAX_TASKS 64
#define KERNEL_STACK_SIZE 32768
#define TASK_STACK_SIZE 1048576
#define TASK_EVENT_QUEUE_SIZE 32
#define APIC_TIMER_VECTOR 0x40
#define SYSCALL_INT_VECTOR 0x80

#define KERNEL_CS 0x08
#define KERNEL_DS 0x10
#define USER_DS   0x1B
#define USER_CS   0x23
#define TSS_SEL   0x28

#define TASK_UNUSED   0
#define TASK_READY    1
#define TASK_RUNNING  2
#define TASK_SLEEPING 3
#define TASK_DEAD     4

typedef void (*TaskEntry)(void);

typedef struct {
    UserEvent buffer[TASK_EVENT_QUEUE_SIZE];
    UINT32 head;
    UINT32 tail;
} TaskEventQueue;

typedef struct __attribute__((aligned(64))) {
    UINT8 fxsave_area[512] __attribute__((aligned(64)));
    int id;
    char name[32];
    UINT64 rsp;
    UINT8 *stack_base;
    UINT8 *user_stack_base;
    int is_user;
    int tty_id;
    int state;
    UINT32 sleep_ticks;
    UINT32 ticks_run;

    UINT64 *cr3_pml4;
    UINT64 heap_start;
    UINT64 heap_break;
    UINT64 heap_max;
    UINT64 exec_base;
    UINTN  exec_pages;

    TaskEventQueue event_queue;
} Task;

typedef struct __attribute__((packed)) {
    UINT32 reserved0;
    UINT64 rsp0;
    UINT64 rsp1;
    UINT64 rsp2;
    UINT64 reserved1;
    UINT64 ist1;
    UINT64 ist2;
    UINT64 ist3;
    UINT64 ist4;
    UINT64 ist5;
    UINT64 ist6;
    UINT64 ist7;
    UINT64 reserved2;
    UINT16 reserved3;
    UINT16 iomap_base;
} TSS64;

void sched_init(void);
void sched_start(void);
int  task_create(const char *name, TaskEntry entry);
int  task_create_user(const char *name, UINT64 entry_point, UINT64 *cr3_pml4, UINT64 heap_start, UINT64 heap_max);
int  task_spawn_app(const char *filename);
int  task_spawn_app_on_tty(const char *filename, int tty_id);
int  task_find_app_on_tty(const char *filename, int tty_id);
void task_kill_user(int task_id);
void task_kill_app_on_tty(const char *filename, int tty_id);
void task_kill_tty_user_tasks(int tty_id);
int  task_get_tty_id(int task_id);
void task_yield(void);
void task_sleep(UINT32 ticks);
void task_exit(void);
int  task_get_current_id(void);
int  task_get_count(void);
Task* task_get_current(void);
void sched_sysrq_dump_tasks(int sleeping_only);

void task_push_event(int task_id, int type, int x, int y, char key, int sx, int sy);
int  task_pop_event(int task_id, UserEvent *out_ev);

#endif /* SCHED_H */