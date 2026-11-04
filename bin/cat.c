#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    if (count < 2) {
        println("cat: Dateipfad erforderlich");
        velo_exit();
        return 1;
    }

    char buf[4096];
    char path[160];
    for (int i = 1; i < count; i++) {
        posix_resolve_path(args[i], path, sizeof(path));
        int n = (int)velo_syscall(SYS_READ_FILE, (UINT64)path, (UINT64)buf, sizeof(buf) - 1, 0);
        if (n >= 0) {
            buf[n] = '\0';
            print(buf);
        } else {
            print("cat: ");
            print(path);
            println(": Datei oder Verzeichnis nicht gefunden");
        }
    }

    velo_exit();
    return 0;
}