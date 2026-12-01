@ A7C custom color menu: native hook trampoline (Thumb).
@
@ Patch site is viewUnified2.so + 0x800BC0: the 16 bytes immediately after the
@ stock push at 0x800BBE (gate signature 98b5044600af51b100f5c233).  The
@ trampoline replays that window, then resumes at +0x10 (r1 != 0) or the cbz
@ target (r1 == 0).  The installer fills the three resume/binding words below
@ with live viewUnified2 addresses; they are plain data, not relocations.
@
@ MENU_ADD1/MENU_ADD2 are supplied by build.py after decoding the shipped
@ viewUnified2.so, so no instruction immediate is ever hand-copied.
#ifndef MENU_ADD1
#error "build.py must define MENU_ADD1 and MENU_ADD2"
#endif
#ifndef MENU_ADD2
#error "build.py must define MENU_ADD1 and MENU_ADD2"
#endif
#ifndef MENU_ADD3
#error "build.py must define MENU_ADD3 and MENU_ADD4"
#endif
#ifndef MENU_ADD4
#error "build.py must define MENU_ADD3 and MENU_ADD4"
#endif

.syntax unified
.thumb
.section .hooks,"ax"

.global hook_set_root
.thumb_func
hook_set_root:
    push {r0, r1, r2, lr}
    ldr  r2, =payload_ctx
    ldr  r12, hook_fn_set_root
    blx  r12
    mov  r3, r0
    pop  {r0, r1, r2, lr}
    cmp  r3, #0
    it   ne
    movne r1, r3
    mov  r4, r0
    add  r7, sp, #0
    cbz  r1, 9f
    add.w r3, r0, #MENU_ADD1
    add.w r3, r3, #MENU_ADD2
    str  r1, [r3]
    ldr  r2, hook_set_root_resume1
    bx   r2
9:
    ldr  r2, hook_set_root_resume2
    bx   r2

.align 2
.global hook_fn_set_root
hook_fn_set_root: .word 0

.align 2
.global hook_set_root_resume1, hook_set_root_resume2
hook_set_root_resume1: .word 0
hook_set_root_resume2: .word 0

@ ---- M8.4「进入/确认」钩子 ------------------------------------------------
@ 站点 viewUnified2.so + 0x8015BC：行确认回调（vtable 槽 0x12DA8，蓝本
@ PAS_MenuListTab::openLevel2Popup 的等价物）的 8 字节序言
@   add.w r3, r0, #0x18400 / add.w r3, r3, #0x2b0
@ 原厂随后 push/sub 并把 r1 存进 r3。trampoline 先问 payload，消费则直接
@ 返回（bx lr），否则重放这 8 字节并从 +8 继续。
.global hook_enter
.thumb_func
hook_enter:
    push {r0, r1, r2, lr}
    ldr  r2, =payload_ctx
    ldr  r12, hook_fn_enter
    blx  r12
    mov  r3, r0
    pop  {r0, r1, r2, lr}
    cmp  r3, #0
    bge  9f
    add.w r3, r0, #MENU_ADD3
    add.w r3, r3, #MENU_ADD4
    ldr  r2, hook_enter_resume
    bx   r2
9:
    bx   lr

.align 2
.global hook_fn_enter
hook_fn_enter: .word 0

.align 2
.global hook_enter_resume
hook_enter_resume: .word 0
