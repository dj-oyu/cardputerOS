/* CardputerOS kernel linker script (AArch64, loaded by the Pi firmware at 0x80000) */
ENTRY(_start)

SECTIONS
{
    . = 0x80000;
    __image_start = .;

    __text_start = .;
    .text : {
        KEEP(*(.text.boot))
        *(.text.vectors)
        /* the JavaScript engine, nothing of the kernel: a page's scripts may be stopped anywhere in it (lib/web/beside.c) */
        __engine_start = .;
        *libcz_source.a:*(.text .text.*)
        __engine_end = .;
        /* the page renderer, for the same reason (lib/web/engine.c) */
        __web_text = .;
        *czweb.a:*(.text .text.*)
        __web_text_end = .;
        *(.text .text.*)
    }

    /* mmu.c maps [text_start, text_end) read-only + executable, up to
     * rodata_end read-only, the rest writable and not executable */
    . = ALIGN(4096);
    __text_end = .;
    .rodata : {
        *(.rodata .rodata.*)
        *(.blood_blame)

        /* init calls, sorted by level then name: CZ_INIT(fn, level) */
        . = ALIGN(8);
        __initcall_start = .;
        KEEP(*(SORT(.cz_initcall.*)))
        __initcall_end = .;

        /* shell commands: CZ_SHELL_CMD() */
        . = ALIGN(8);
        __shell_cmd_start = .;
        KEEP(*(SORT(.cz_shell_cmd.*)))
        __shell_cmd_end = .;
        __shell_job_start = .;
        KEEP(*(.cz_shell_job))
        __shell_job_end = .;

        /* applications: CZ_APP() */
        . = ALIGN(8);
        __app_start = .;
        KEEP(*(SORT(.cz_app.*)))
        __app_end = .;

        /* settings / misc registries: CZ_REGISTRY(section) */
        . = ALIGN(8);
        __service_start = .;
        KEEP(*(SORT(.cz_service.*)))
        __service_end = .;
    }

    . = ALIGN(4096);
    __rodata_end = .;
    /* the variables of the page renderer (lib/web/posix.c sets them back) */
    .webdata : ALIGN(16) {
        __web_data = .;
        *czweb.a:*(.data .data.*)
        . = ALIGN(16);
        __web_data_end = .;
    }

    .data : {
        *(.data .data.*)
    }

    /* thread-local variables of a foreign library: the template (lib/web) */
    .tdata : ALIGN(16) {
        __tls_data = .;
        *(.tdata .tdata.*)
        __tls_data_end = .;
    }
    .tbss : ALIGN(16) {
        *(.tbss .tbss.*)
    }
    __tls_end = ALIGN(ADDR(.tdata) + SIZEOF(.tdata), 16) + SIZEOF(.tbss);

    . = ALIGN(16);
    .bss (NOLOAD) : {
        __bss_start = .;
        __web_bss = .;
        *czweb.a:*(.bss .bss.* COMMON)
        . = ALIGN(16);
        __web_bss_end = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
    }

    /* boot stacks: 64 KiB per core */
    . = ALIGN(4096);
    .stack (NOLOAD) : {
        __stack_bottom = .;
        . += 0x10000 * 4;
        __stack_top_all = .;
    }

    /* MMU translation tables live here (filled by kernel/arch/mmu.c) */
    . = ALIGN(4096);
    .pagetables (NOLOAD) : {
        *(.pagetables)
    }

    /* not loaded and not cleared: survives a watchdog reset (stall check) */
    . = ALIGN(4096);
    .noinit (NOLOAD) : {
        *(.noinit .noinit.*)
    }

    . = ALIGN(4096);
    __image_end = .;
    __heap_start = .;

    ASSERT(__rodata_end <= 0x1800000, "code and constants beyond 24 MiB: raise IMG_L3 in kernel/arch/mmu.c")

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
