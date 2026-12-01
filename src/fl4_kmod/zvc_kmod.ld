/* Clang-on-ARM emits EHABI unwind tables for every function; the 3.0.27
 * module loader has no R_ARM_PREL31 case, and stock modules carry no
 * .ARM.exidx at all. Discard them (and clang's addrsig note) when relinking. */
SECTIONS {
  /DISCARD/ : {
    *(.ARM.exidx*)
    *(.ARM.extab*)
    *(.llvm_addrsig)
  }
}
