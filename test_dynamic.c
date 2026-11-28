#include <stdio.h>
#include "include/velo/syscall.h"

void test_dynamic_loading() {
    printf("Testing dynamic loading...\n");
    
    // Test loading a shared library
    int result = velo_syscall(SYS_DYNAMIC_LOAD, (UINT64)"/bin/testlib.so", (UINT64)"testlib", 0, 0);
    printf("Load result: %d\n", result);
    
    // Test resolving a symbol
    void* addr = (void*)velo_syscall(SYS_DYNAMIC_SYMBOL, (UINT64)"printf", 0, 0, 0);
    printf("printf address: 0x%lx\n", (unsigned long)addr);
    
    // Test unloading
    result = velo_syscall(SYS_DYNAMIC_UNLOAD, (UINT64)"testlib", 0, 0, 0);
    printf("Unload result: %d\n", result);
    
    printf("Dynamic loading test completed!\n");
}

int main(int argc, char **argv) {
    test_dynamic_loading();
    return 0;
}