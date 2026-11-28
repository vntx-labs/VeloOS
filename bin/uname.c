#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    if (count > 1 && p_strcmp(args[1], "-a") == 0) {
        println("VeloOS velo-pc 14.0.0-velo x86_64 GNU/VeloOS");
    } else {
        println("VeloOS");
    }

    velo_exit();
    return 0;
}