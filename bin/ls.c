#include "posix.h"

int main(int argc, char **argv) {
    (void)argc;
    char *args[16];
    int count = parse_cmdline(args, 16);

    const char *target_arg = ".";
    int opt_l = 0, opt_a = 0;

    for (int i = 1; i < count; i++) {
        if (args[i][0] == '-') {
            for (int k = 1; args[i][k]; k++) {
                if (args[i][k] == 'l') opt_l = 1;
                if (args[i][k] == 'a') opt_a = 1;
            }
        } else {
            target_arg = args[i];
        }
    }

    char target[160];
    posix_resolve_path(target_arg, target, sizeof(target));

    VeloSysInfo info;
    const char *cur_u = "admin";
    if (velo_get_sysinfo(&info) == 0 && info.user_name[0]) {
        cur_u = info.user_name;
    }

    VeloDirEntry entries[64];
    int num = (int)velo_syscall(SYS_LIST_FILES, (UINT64)target, (UINT64)entries, 64, 0);

    for (int i = 0; i < num; i++) {
        if (!opt_a && entries[i].name[0] == '.') continue;

        if (opt_l) {
            print(entries[i].is_dir ? "drwxr-xr-x  1 " : "-rw-r--r--  1 ");
            print(cur_u);
            print("  ");
            print(cur_u);
            print("  ");
            print_num(entries[i].size);
            print(" B\t");
        }

        print(entries[i].name);
        if (entries[i].is_dir) print("/");
        print(opt_l ? "\n" : "  ");
    }
    if (!opt_l) print("\n");

    velo_exit();
    return 0;
}