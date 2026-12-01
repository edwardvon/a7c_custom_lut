/* The menu blob is linked at 0: at install time the loader adds its runtime
 * load address to every self-reference recorded in menu_relocations[] (same
 * contract as the blueprint's style_menu.bin).  No file header is emitted;
 * length and CRC32 live in zvc_boot's generated configuration. */
ENTRY(hook_set_root)
SECTIONS {
  . = 0;
  .text : { *(.text*) }
  . = ALIGN(4);
  .hooks : { *(.hooks) }
  . = ALIGN(4);
  .ctx : { *(.ctx) }
  . = ALIGN(4);
  .rodata : { *(.rodata*) }
  . = ALIGN(4);
  .data : { *(.data*) }
  /DISCARD/ : {
    *(.ARM.exidx*)
    *(.ARM.extab*)
    *(.ARM.attributes)
    *(.comment)
    *(.note*)
    *(.llvm_addrsig)
    *(.eh_frame*)
  }
}
