#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    if (count > 1 && p_strcmp(args[1], "-a") == 0) {
        println("Linux velo-pc 6.6.0-velo x86_64 GNU/Linux");
    } else {
        println("Linux");
    }

    velo_exit();
    return 0;
}