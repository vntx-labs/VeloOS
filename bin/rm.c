#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    if (count < 2) {
        println("rm: Fehlender Operand");
        velo_exit();
        return 1;
    }

    for (int i = 1; i < count; i++) {
        if (args[i][0] == '-') continue;
        if (!velo_syscall(SYS_DELETE_FILE, (UINT64)args[i], 0, 0, 0)) {
            print("rm: Entfernen von '");
            print(args[i]);
            println("' fehlgeschlagen");
        }
    }

    velo_exit();
    return 0;
}