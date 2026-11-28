#include "posix.h"

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    println("Dateisystem     1K-Bloecke   Benutzt Verfuegbar Verw% Eingeh. auf");

    VeloDriveInfo info;
    if (velo_syscall(SYS_GET_DRIVE_INFO, 0, (UINT64)&info, 0, 0) == 0) {
        UINT64 total_kb = info.total_bytes / 1024ULL;
        UINT64 free_kb = info.free_bytes / 1024ULL;
        UINT64 used_kb = (total_kb > free_kb) ? (total_kb - free_kb) : 0;

        print("/dev/sda1       ");
        print_num(total_kb);
        print("    ");
        print_num(used_kb);
        print("   ");
        print_num(free_kb);
        println("    3% /");
    }

    velo_exit();
    return 0;
}