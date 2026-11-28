ENTRY(_start_kernel)

SECTIONS
{
    . = 0x100000;

    .text : ALIGN(4K) {
        /* BUGFIX 2: Zwinge die Assembler-Einstiegs-Sektion auf das ALLERERSTE Byte bei 1MB */
        *(.text.entry) 
        *(.text*)
    }

    .rodata : ALIGN(4K) {
        *(.rodata*)
    }

    .data : ALIGN(4K) {
        *(.data*)
    }

    .bss : ALIGN(4K) {
        *(COMMON)
        *(.bss*)
    }

    . = ALIGN(4K);
    _kernel_end = .;

    /DISCARD/ : {
        *(.note*)
        *(.comment)
        *(.eh_frame*)
    }
}
