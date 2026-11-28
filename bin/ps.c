#include "posix.h"

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    println("  PID TTY          TIME CMD");

    VeloTaskInfo tasks[16];
    int num = (int)velo_syscall(SYS_GET_TASKS, (UINT64)tasks, 16, 0, 0);

    for (int i = 0; i < num; i++) {
        print("    ");
        print_num(tasks[i].pid);
        print(" ?        ");
        print_num(tasks[i].cpu_ticks / 100);
        print("s ");
        println(tasks[i].name);
    }

    velo_exit();
    return 0;
}