#include "posix.h"

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    char cwd[128];
    posix_getcwd(cwd, sizeof(cwd));
    println(cwd);
    velo_exit();
    return 0;
}
