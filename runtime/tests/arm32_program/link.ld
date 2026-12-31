PHDRS { text PT_LOAD FLAGS(5); ro PT_LOAD FLAGS(4); data PT_LOAD FLAGS(6); dyn PT_DYNAMIC FLAGS(6); }
SECTIONS {
    . = 0;
    .text : { KEEP(*(.text.start)) *(.text .text.*) } :text
    .plt : { *(.plt) } :text
    . = ALIGN(0x1000);
    .hash : { *(.hash) } :ro
    .dynsym : { *(.dynsym) } :ro
    .dynstr : { *(.dynstr) } :ro
    .rel.dyn : { *(.rel.dyn) } :ro
    .rel.plt : { *(.rel.plt) } :ro
    .rodata : { *(.rodata .rodata.*) } :ro
    .ARM.exidx : { *(.ARM.exidx*) } :ro
    . = ALIGN(0x1000);
    .data : { *(.data .data.*) } :data
    .init_array : { __init_start = .; KEEP(*(.init_array)) __init_end = .; } :data
    .dynamic : { *(.dynamic) } :data :dyn
    .got : { *(.got .got.plt) } :data
    __bss_start = .;
    .bss : { *(.bss .bss.* COMMON) } :data
    __bss_end = .;
}
