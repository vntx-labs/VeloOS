#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[32];
    int count = parse_cmdline(args, 32);

    int newline = 1;
    int start = 1;

    if (count > 1 && p_strcmp(args[1], "-n") == 0) {
        newline = 0;
        start = 2;
    }

    for (int i = start; i < count; i++) {
        print(args[i]);
        if (i < count - 1) print(" ");
    }
    if (newline) print("\n");

    velo_exit();
    return 0;
}