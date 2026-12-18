/* page7 M1a set_root trampoline.
 *
 * Entry contract (identical shape to src/style_menu/hooks.S):
 *   r0 = root node, r1 = value the stock window stores at [r0 + ADD1 + ADD2].
 * Stock window (16 B) at 0x800bc0:
 *   mov r4, r0 ; add r7, sp, #0 ; cbz r1, resume2
 *   add.w r3, r0, #ADD1 ; add.w r3, r3, #ADD2 ; str r1, [r3]
 * The trampoline saves r0-r3/lr, lets C rebuild the root, then replays the
 * window exactly and branches to resume1 (r1 != 0) or the cbz target (r1 == 0).
 * PAGE7_ADD1/ADD2/RESUME1/RESUME2 are decoded from the shipped .so by build.py.
 */
#ifndef PAGE7_ADD1
#error "PAGE7_ADD1 must be defined by build.py"
#endif
#ifndef PAGE7_ADD2
#error "PAGE7_ADD2 must be defined by build.py"
#endif
#ifndef PAGE7_RESUME1
#error "PAGE7_RESUME1 must be defined by build.py"
#endif
#ifndef PAGE7_RESUME2
#error "PAGE7_RESUME2 must be defined by build.py"
#endif
#ifndef PAGE7_ROW_POST
#error "PAGE7_ROW_POST must be defined by build.py"
#endif
#ifndef PAGE7_ENTER_RESUME
#error "PAGE7_ENTER_RESUME must be defined by build.py"
#endif
#ifndef PAGE7_SETTEXT_DIRECT
#error "PAGE7_SETTEXT_DIRECT must be defined by build.py"
#endif
#ifndef PAGE7_SETTEXT_RESUME
#error "PAGE7_SETTEXT_RESUME must be defined by build.py"
#endif
#ifndef PAGE7_CC_RESUME
#error "PAGE7_CC_RESUME must be defined by build.py"
#endif
#ifndef PAGE7_CC_SKIP_RESUME
#error "PAGE7_CC_SKIP_RESUME must be defined by build.py"
#endif
#ifndef PAGE7_RW_VA
#error "PAGE7_RW_VA must be defined by build.py"
#endif
#ifndef PAGE7_RW_LEN
#error "PAGE7_RW_LEN must be defined by build.py"
#endif

/* 分片后代码与可写数据不再同页：rd 片（.rodata/.data/.bss）整片落在同一个
 * 4 KiB 页里，入口只解锁这一页。任何跳板在碰全局变量之前都必须先执行本宏。
 * 宏会破坏 r0-r2 与 r7，调用方负责保存。 */
    .macro p7_unlock_rw
    movw r0, #(PAGE7_RW_VA & 0xffff)
    movt r0, #(PAGE7_RW_VA >> 16)
    movw r1, #PAGE7_RW_LEN
    mov  r2, #7            /* PROT_READ|PROT_WRITE|PROT_EXEC */
    mov  r7, #125          /* __NR_mprotect (ARM EABI) */
    svc  #0
    .endm

    .syntax unified
    .thumb
    .section .text.page7_hook,"ax",%progbits

/* int p7_sys(int n, unsigned a, unsigned b, unsigned c, unsigned d):
 * raw EABI syscall.  d is needed by rt_sigaction (4th arg = sigsetsize). */
    .global p7_sys
    .thumb_func
p7_sys:
    push {r4, lr}
    mov r4, r7
    mov r7, r0
    mov r0, r1
    mov r1, r2
    mov r2, r3
    ldr r3, [sp, #8]       /* 5th argument: first stacked arg */
    svc #0
    mov r7, r4
    pop {r4, pc}

/* SA_RESTORER trampoline: the kernel jumps here when a handled signal returns.
 * It only needs to invoke rt_sigreturn; the handler that uses it is the alarm
 * sampler (the fatal logger never returns). */
    .global p7_sigreturn
    .thumb_func
p7_sigreturn:
    mov r7, #173           /* __NR_rt_sigreturn */
    svc #0
    bx lr

    .global page7_hook_set_root
    .type page7_hook_set_root, %function
    .thumb_func
page7_hook_set_root:
    push {r0, r1, r2, lr}
    /* 可写数据在 rd 片，位于另一个 4 KiB 页且是 r-x。没有常驻插件时没人给
       它 mprotect，第一次写全局就会 fault 并重启机身（2026-12-04 实测）。
       每次入口先解锁 rd 那一页：纯寄存器/栈操作，此时还没碰任何全局。 */
    p7_unlock_rw
    cmp  r0, #0
    blt  3f                /* mprotect failed: replay stock, never touch globals */
    ldr  r0, [sp, #4]      /* root node is arg2 (r1); arg1 (r0) is the view */
    ldr  r1, [sp, #0]
    ldr  r2, [sp, #12]     /* saved lr = set_root's caller, logged by C */
    bl page7_before_set_root
    mov  r3, r0
    b    4f
3:
    mov  r3, #0            /* stock value untouched; no pseudo tab this time */
4:
    pop {r0, r1, r2, lr}
    cmp r3, #0
    it ne
    movne r1, r3
    mov r4, r0
    add r7, sp, #0
    cbz r1, 2f
    add.w r3, r0, #PAGE7_ADD1
    add.w r3, r3, #PAGE7_ADD2
    str r1, [r3]
    ldr r2, =PAGE7_RESUME1
    orr r2, r2, #1        /* bx picks ARM/Thumb by bit0; resume VAs are even */
    bx r2
2:
    ldr r2, =PAGE7_RESUME2
    orr r2, r2, #1
    bx r2
    .ltorg
    .size page7_hook_set_root, .-page7_hook_set_root

/* T4 row-draw trampoline, hooked at 0x16d29f5c (12 B).
 *
 * Live registers at that point: r8 = view, sb = row index, r4 = row widget,
 * sl = row widget, r7 = frame.  Stock calls setValue with (row_widget, text)
 * right after this window, and setValue overwrites the value label, so our
 * writes must land *after* it: replay the window, perform the stock `blx r3`,
 * then call C and resume at 0x16d29f6a (ldr r3,[r7,#4]; cbz; ldr r1...), which
 * only rereads r7/r3.  r0-r3/r12 are volatile across the C call; r4-r11 are
 * callee-saved by C. */
    .global page7_hook_row_draw
    .type page7_hook_row_draw, %function
    .thumb_func
page7_hook_row_draw:
    push {r0, r1, r2, r3, r4, r7, r8, r9, r10, r11, r12, lr}
    /* 若菜单在注入前就打开过，set_root 不会再跑，C 日志的第一次写就会 fault。
       这里做同样的解锁；相对菜单重绘频率足够便宜。 */
    p7_unlock_rw
    cmp  r0, #0
    blt  5f                /* mprotect failed: replay stock, skip C */
    pop  {r0, r1, r2, r3, r4, r7, r8, r9, r10, r11, r12, lr}
    ldr.w r3, [sl]
    mov  r0, r4
    ldr  r1, [r7, #0x54]
    ldr.w r3, [r3, #0x1bc]
    blx  r3                /* stock setValue: writes the value label */
    mov  r0, r8
    mov  r1, sb
    mov  r2, r4
    bl   page7_on_row_draw /* rewrite title/row/value text last */
    b    6f
5:
    pop  {r0, r1, r2, r3, r4, r7, r8, r9, r10, r11, r12, lr}
    ldr.w r3, [sl]
    mov  r0, r4
    ldr  r1, [r7, #0x54]
    ldr.w r3, [r3, #0x1bc]
    blx  r3
6:
    ldr  r2, =PAGE7_ROW_POST
    orr  r2, r2, #1
    bx   r2
    .ltorg
    .size page7_hook_row_draw, .-page7_hook_row_draw

/* T4 setText trampoline, hooked at GEN_Label::setText entry 0x064f03a4 (8 B).
 *
 * Mirrors the validated settext_probe stub (docs/archive/85-UI菜单方案旧稿/12 §4.4): when the incoming
 * label is row 0 of the pseudo page and the pseudo page is selected, replace
 * the resid in r1 with our fixed string and tail-call GEN_Label::setTextDirect,
 * which returns straight to the stock caller at the same call depth (no extra
 * frame, no return trampoline).  Any other call replays the stock 8-byte
 * prologue and resumes at entry+8, leaving every stock page untouched.
 *
 * r0-r3/r12 are volatile at the entry; r2 is reused as the pass-through flag. */
    .global page7_hook_settext
    .type page7_hook_settext, %function
    .thumb_func
page7_hook_settext:
    /* 分片后 C 侧的可写数据在 rd 片，必须先解锁才能调用 page7_settext_override
       （它会读写 g_* 状态）。r0/r1 是入参，r7 是原调用帧指针，都要保存。 */
    push {r0, r1, r3, r7, r12, lr}
    p7_unlock_rw
    cmp  r0, #0
    blt  7f                /* 解锁失败：走原逻辑，不替换 resid */
    ldr  r0, [sp, #0]
    ldr  r1, [sp, #4]
    bl   page7_settext_override
    mov  r2, r0
    b    6f
7:
    mov  r2, #0
6:
    pop  {r0, r1, r3, r7, r12, lr}
    cmp  r2, #0
    beq  8f
    mov  r1, r2
    ldr  r2, =PAGE7_SETTEXT_DIRECT
    orr  r2, r2, #1
    bx   r2
8:
    .byte 0xd0, 0xf8, 0xdc, 0x32   /* ldr.w r3, [r0, #0x2dc] */
    .byte 0x2d, 0xe9, 0xf0, 0x41   /* push.w {r4-r8, lr} */
    ldr  r2, =PAGE7_SETTEXT_RESUME
    orr  r2, r2, #1
    bx   r2
    .ltorg
    .size page7_hook_settext, .-page7_hook_settext

/* CautionConfig delayed-commit trampoline, hooked at 0x17d909b8 (4 B).
 *
 * Stock bytes there: ldr r3,[r7,#4] ; cmp r0,#1 ; str r2,[r3,#0x18] ; bne ...
 * r2 is the pending value (owner+0x20), r3 the node, r0 the s24 state.  Only
 * the first 4 bytes are replaced by B.W, so the stub asks C whether this is
 * the stale snap-back, replays the load/cmp, and either lets the stock store
 * run (resume 0x17d909bc) or skips it and resumes at the following bne
 * (0x17d909be) with the cmp flags intact. */
    .global page7_hook_cc_store
    .type page7_hook_cc_store, %function
    .thumb_func
page7_hook_cc_store:
    push {r0, r1, r2, r3, r4, r7, lr}
    sub  sp, sp, #4        /* keep the C call 8 B aligned */
    /* 与 set_root/row_draw/enter 同一个坑（docs/archive/85-UI菜单方案旧稿/13 §10）：rd 页在解锁前是 r-x，
       而 page7_cc_skip 会读写 rd 全局（诊断开启时还会写 g_ylog_left）。少了这一步，
       第一次按键（包括 MENU）就会在第一次全局写时 fault，im.elf 在 set_root
       打开日志之前就死掉，机身直接重启且没有痕迹。此处 r7 还是原调用帧指针，
       解锁后从栈上取回。 */
    p7_unlock_rw
    cmp  r0, #0
    blt  10f               /* mprotect failed: never touch globals */
    ldr  r7, [sp, #24]     /* saved r7 (frame): the stock ldr below needs it */
    ldr  r0, [r7, #4]      /* node: replay the stock ldr for the call */
    ldr  r1, [sp, #12]     /* pending value (saved r2) */
    ldr  r2, [r7, #0x14]   /* real caller LR (the inner blx clobbered LR) */
    bl   page7_cc_skip
    mov  r12, r0           /* 1 = suppress the store */
    b    11f
10:
    mov  r12, #0           /* stock store must still run */
11:
    add  sp, sp, #4
    pop  {r0, r1, r2, r3, r4, r7, lr}
    ldr  r3, [r7, #4]      /* stock ldr r3,[r7,#4] before the store */
    cmp.w r12, #0
    bne  9f
    cmp  r0, #1            /* stock cmp r0,#1; r2 still holds pending */
    ldr  r12, =PAGE7_CC_RESUME
    orr  r12, r12, #1
    bx   r12
9:
    cmp  r0, #1            /* flags feed the stock bne at the resume */
    ldr  r12, =PAGE7_CC_SKIP_RESUME
    orr  r12, r12, #1
    bx   r12
    .ltorg
    .size page7_hook_cc_store, .-page7_hook_cc_store

/* Enter (OK) trampoline, hooked at 0x16d2a5bc (4 B replaced by B.W).
 *
 * Stock prologue there is 12 B: add.w r3,r0,#0x18400 / add.w r3,r3,#0x2b0 /
 * push.w {r4-r8,sb,lr}; resume at 0x16d2a5c8 after the push.  r0 = view,
 * r1 = node (proven by `str r1,[view+0x186b0]` at the resume).  C decides
 * whether the pressed node is ours: 1 = consume (stock must not open a popup
 * or descend), 0 = let stock run, which is what builds the OFF/ON popup for
 * our item node.  The trampoline pops its own frame before replaying the stock
 * prologue, so the stock epilogue unwinds exactly as if we were never here. */
    .global page7_hook_enter
    .type page7_hook_enter, %function
    .thumb_func
page7_hook_enter:
    push {r0, r1, r2, r3, r4, r7, r12, lr}
    p7_unlock_rw
    cmp  r0, #0
    blt  7f                /* mprotect failed: replay stock, skip C */
    ldr  r0, [sp, #0]      /* saved r0 = view */
    ldr  r1, [sp, #4]      /* saved r1 = node */
    bl   page7_on_enter
    cmp  r0, #0
    bne  8f                /* ours: consumed, return 0 */
7:
    pop  {r0, r1, r2, r3, r4, r7, r12, lr}
    .byte 0x00, 0xf5, 0xc2, 0x33   /* add.w r3, r0, #0x18400 */
    .byte 0x03, 0xf5, 0x2c, 0x73   /* add.w r3, r3, #0x2b0 */
    .byte 0x2d, 0xe9, 0xf0, 0x43   /* push.w {r4-r8, sb, lr} */
    ldr  r2, =PAGE7_ENTER_RESUME
    orr  r2, r2, #1
    bx   r2
8:
    pop  {r0, r1, r2, r3, r4, r7, r12, lr}
    movs r0, #0
    bx   lr
    .ltorg
    .size page7_hook_enter, .-page7_hook_enter

/* Screen-action trampoline, hooked at 0x16815470 (4 B stock B.W replaced).
 *
 * 0x168153ec 是菜单「动作分派器」：0x166b4ae4(view, key) 把按键翻成动作号，
 * 再用 tbh 分发到 15 个处理器。0x16815470 是其中跳到 0x16806500 的 `b.w`
 * ——动作 4，按 OK 时走的那一支（2026-12-12 page7j 日志：OK 之后弹层被建起来，
 * 调用链里出现 0x16806545，而动作 1 的 0x16815440 本次开机只在启动时跑过一次）。
 * 0x16806500 会置 [view+0x1a8]=1 并用当前节点建二级弹层，我们的伪节点建不出
 * 内容，于是留下空白页；所以在这一支上把「LUT选择」的 OK 吃掉并改开面板。
 * 这个位置分派器的帧已经弹完（sp/lr 都是调用者的），所以：
 *   继续原厂 = 跳 b.w 的原目标 0x16806500；
 *   吃掉按键 = bx lr，相当于该处理器什么都没做。 */
    .global page7_hook_activate
    .type page7_hook_activate, %function
    .thumb_func
page7_hook_activate:
    push {r0, r1, r2, r3, r4, r7, r12, lr}
    p7_unlock_rw
    cmp  r0, #0
    blt  17f               /* mprotect failed: replay stock, skip C */
    ldr  r0, [sp, #0]      /* saved r0 = view */
    ldr  r1, [sp, #4]      /* saved r1 = key code */
    ldr  r2, [sp, #28]     /* saved lr = dispatcher's caller */
    bl   page7_on_activate
    cmp  r0, #0
    bne  18f               /* consumed: return as if the case did nothing */
17:
    pop  {r0, r1, r2, r3, r4, r7, r12, lr}
    ldr  r2, =PAGE7_CAT_RESUME
    orr  r2, r2, #1
    bx   r2
18:
    pop  {r0, r1, r2, r3, r4, r7, r12, lr}
    movs r0, #0
    bx   lr
    .ltorg
    .size page7_hook_activate, .-page7_hook_activate
