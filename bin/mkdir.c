#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    if (count < 2) {
        println("mkdir: Verzeichnisname fehlt");
        velo_exit();
        return 1;
    }

    for (int i = 1; i < count; i++) {
        if (!velo_syscall(SYS_MKDIR, (UINT64)args[i], 0, 0, 0)) {
            print("mkdir: Verzeichnis '");
            print(args[i]);
            println("' konnte nicht erstellt werden");
        }
    }

    velo_exit();
    return 0;
}