#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    if (count < 2) {
        println("touch: Dateiname fehlt");
        velo_exit();
        return 1;
    }

    char empty = '\0';
    for (int i = 1; i < count; i++) {
        velo_syscall(SYS_WRITE_FILE, (UINT64)args[i], (UINT64)&empty, 0, 0);
    }

    velo_exit();
    return 0;
}