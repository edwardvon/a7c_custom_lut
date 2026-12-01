/* Kernel module metadata for 3.0.27_nl-rt106+ (struct module 0x13c).
 * The vermagic string is byte-identical to the shipped A7C modules, including
 * the trailing space after "ARMv7" (MODULE_ARCH_VERMAGIC).
 */
    .section .modinfo,"a",%progbits
    .asciz "license=GPL"
    .asciz "depends="
    .asciz "vermagic=3.0.27_nl-rt106+ SMP preempt mod_unload ARMv7 "

    .section .gnu.linkonce.this_module,"aw",%progbits
    .balign 16
    .global __this_module
    .type __this_module, %object
__this_module:
    .space 0x0c
    .asciz "zvc_fl4"
    .org 0xbc
    .word init_module
    .org 0x134
    .word 0 /* No cleanup_module: patched branches may still reach module code. */
    .org 0x13c
    .size __this_module, 0x13c

    .section .note.GNU-stack,"",%progbits
