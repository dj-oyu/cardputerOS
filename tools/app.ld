/* User apps (tools/appsdk.py): one position-independent image linked at 0.
 * Everything up to __cz_img_end goes into the .app file; the dynamic tables
 * behind the .bss are only read by the packer. */
SECTIONS
{
    . = 0;
    .text : { *(.text .text.*) }
    .plt : { *(.plt .plt.*) }
    . = ALIGN(16);
    .rodata : { *(.rodata .rodata.*) }
    . = ALIGN(16);
    .data : { *(.data .data.*) }
    .got : { *(.got) *(.got.plt) }
    . = ALIGN(8);
    .cz_app : { __cz_app_start = .; KEEP(*(SORT(.cz_app.*))) __cz_app_end = .; }
    .cz_shell_cmd : { __cz_cmd_start = .; KEEP(*(SORT(.cz_shell_cmd.*))) __cz_cmd_end = .; }
    . = ALIGN(16);
    __cz_img_end = .;
    .bss (NOLOAD) : { *(.bss .bss.*) *(COMMON) }
    . = ALIGN(16);
    __cz_mem_end = .;

    /* registrations that only work inside the kernel */
    .cz_kernel_only : { KEEP(*(.cz_initcall.*)) KEEP(*(.cz_service.*)) }
    ASSERT(SIZEOF(.cz_kernel_only) == 0, "CZ_INIT() / kernel registries do not work in a user app")
    /* nothing runs constructors when an app is loaded */
    .init_array : { KEEP(*(.init_array .init_array.* .ctors .ctors.*)) }
    ASSERT(SIZEOF(.init_array) == 0, "a C++ global that needs a constructor does not work in a user app")

    . = ALIGN(4096);
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .hash : { *(.hash) *(.gnu.hash) }
    .gnu.version : { *(.gnu.version*) }
    .rela.dyn : { *(.rela.*) }
    .rela.plt : { *(.rela.plt) }
    .dynamic : { *(.dynamic) }
    /DISCARD/ : { *(.interp) *(.comment) *(.note*) *(.eh_frame*) }
}
