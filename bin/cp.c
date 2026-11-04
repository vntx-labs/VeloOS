#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    if (count < 3) {
        println("cp: Quelle und Ziel angeben");
        velo_exit();
        return 1;
    }

    static char buf[65536];
    int n = (int)velo_syscall(SYS_READ_FILE, (UINT64)args[1], (UINT64)buf, sizeof(buf), 0);
    if (n < 0) {
        println("cp: Quelldatei konnte nicht gelesen werden");
        velo_exit();
        return 1;
    }

    if (!velo_syscall(SYS_WRITE_FILE, (UINT64)args[2], (UINT64)buf, (UINT32)n, 0)) {
        println("cp: Zieldatei konnte nicht geschrieben werden");
    }

    velo_exit();
    return 0;
}