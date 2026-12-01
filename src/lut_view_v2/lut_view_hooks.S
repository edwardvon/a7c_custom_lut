/* M8 v2：ViewCreativeStyle 四个入口 trampoline（Thumb）。
 *
 * 站点与重放（全部由 tmp/m8v2/probe_elf.py 对真实固件 ELF 逐字节实测）：
 *   action 0x86F2E4  8B  b0b5044600af1629          -> 0x86F2EC
 *   exit   0x86DD2C 10B  b0b5044600afd0f85401      -> 0x86DD36
 *   cursor 0x86C9E8  8B  98b50c4600af062a          -> 0x86C9F0
 *   render 0x86CAD8  8B  2de9f04f85b000af          -> 0x86CAE0
 *
 * 回跳必须是「运行期 VA | 1」（含 Thumb 位），由 build.py 以 -DLV_RESUME_* 传入；
 * 写模块内偏移会跳到未映射的 0x00xxxxxx（v1 已实测死机）。
 */
.syntax unified
.thumb
.section .hooks,"ax"

@ ---------------------------------------------------------------- action
@ lv_on_action 返回 0 = 透传：重放 4 条前导指令（8 B）后回 0x86F2EC；
@ 返回非 0 = 已消费：直接 bx lr（原函数体不执行）。
.global lv_tramp_action
.thumb_func
lv_tramp_action:
    push {r0, r1, r2, r3, r12, lr}
    bl   lv_on_action
    cmp  r0, #0
    pop  {r0, r1, r2, r3, r12, lr}
    bne  1f
    push {r4, r5, r7, lr}
    mov  r4, r0
    add  r7, sp, #0
    cmp  r1, #0x16
    ldr  r12, =LV_RESUME_ACTION
    bx   r12
1:
    bx   lr

@ ---------------------------------------------------------------- exit
@ 无论是否消费都重放 10 字节前导后回 0x86DD36（v2 的还原逻辑在 lv_on_exit 内）。
.global lv_tramp_exit
.thumb_func
lv_tramp_exit:
    push {r0, r1, r2, r3, r12, lr}
    bl   lv_on_exit
    pop  {r0, r1, r2, r3, r12, lr}
    push {r4, r5, r7, lr}
    mov  r4, r0
    add  r7, sp, #0
    ldr.w r0, [r0, #0x154]
    ldr  r12, =LV_RESUME_EXIT
    bx   r12

@ ---------------------------------------------------------------- cursor
@ lv_on_cursor 返回 >=0 时直接用该值作为返回值；<0 时重放 8 字节交回原厂。
.global lv_tramp_cursor
.thumb_func
lv_tramp_cursor:
    push {r0, r1, r2, r3, r12, lr}
    bl   lv_on_cursor
    cmp  r0, #0
    bge  2f
    pop  {r0, r1, r2, r3, r12, lr}
    push {r3, r4, r7, lr}
    mov  r4, r1
    add  r7, sp, #0
    cmp  r2, #6
    ldr  r12, =LV_RESUME_CURSOR
    bx   r12
2:
    add  sp, #4
    pop  {r1, r2, r3, r12, pc}

@ ---------------------------------------------------------------- setvis
@ set_vis(view,row,on)：返回过滤后的 on（超出 num_slots 的显示请求降级为隐藏）。
@ 调用点全部在原生 action 0 体内，故可见性变更发生在原生同一上下文，避开渲染
@ 期改布局的重入风险。返回后重放 8 B 前导并回 0x86E0D4。
.global lv_tramp_setvis
.thumb_func
lv_tramp_setvis:
    push {r0, r1, r2, r3, r12, lr}
    bl   lv_on_setvis
    mov  r12, r0
    pop  {r0, r1, r2}
    mov  r2, r12
    pop  {r3, r12, lr}
    push {r4, r5, r7, lr}
    sub  sp, #8
    mov  r4, r0
    add  r7, sp, #0
    ldr  r12, =LV_RESUME_SETVIS
    bx   r12

@ ---------------------------------------------------------------- render
@ lv_on_render 返回 1 时跳过原厂渲染；返回 0 时重放 8 字节
@ （push.w {r4-r11,lr}; sub sp,#0x14; add r7,sp,#0）后回 0x86CAE0。
@ 重放用原始机器码，避免汇编器改写 push/sub 编码长度。
.global lv_tramp_render
.thumb_func
lv_tramp_render:
    push {r0, r1, r2, r3, r12, lr}
    bl   lv_on_render
    cmp  r0, #0
    pop  {r0, r1, r2, r3, r12, lr}
    bne  3f
    .word 0x4ff0e92d      @ push.w {r4, r5, r6, r7, r8, r9, r10, r11, lr}
    .short 0xb085         @ sub sp, #0x14
    .short 0xaf00         @ add r7, sp, #0
    ldr  r12, =LV_RESUME_RENDER
    bx   r12
3:
    bx   lr
