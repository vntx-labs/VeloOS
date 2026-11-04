#include <velo/syscall.h>
#include <user.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    int desktop_pid = (int)velo_syscall(SYS_EXEC_APP, (UINT64)"/bin/DESKTOP.BIN", 0, 0, 0);

    if (desktop_pid <= 0) {
        desktop_pid = (int)velo_syscall(SYS_EXEC_APP, (UINT64)"/bin/SH.BIN", 0, 0, 0);
    }

    if (desktop_pid <= 0) {
        velo_exit();
        return 1;
    }

    while (1) {
        velo_sleep(100);
    }

    return 0;
}
