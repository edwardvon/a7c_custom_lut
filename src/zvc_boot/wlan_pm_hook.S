/* libWlanResource 挂起/恢复入口保护钩子（Thumb，A7C 2.02 固定映射）。
 *
 * 站点 1：base+0x31ac wlanResource_sus 入口 8 B：
 *   b0 b5  push {r4,r5,r7,lr}
 *   82 b0  sub  sp,#8
 *   59 4c  ldr  r4,[pc,#0x164]  ; 字面在 0x3318 = 0x5324
 *   00 af  add  r7,sp,#0
 * 跳板先调用 zvc_pm_sus_pre_hook()（写 pm_suspend 并等 daemon ack），再重放
 * 原序言（ldr 改为本地字面 0x5324），回到 base+0x31b4 由原 add r4,pc 计算地址。
 *
 * 站点 2：base+0x33f8 wlanResource_res 入口 8 B：
 *   08 28  cmp r0,#8
 *   b0 b5  push {r4,r5,r7,lr}
 *   04 46  mov r4,r0
 *   00 af  add r7,sp,#0
 * 入口把 lr 换成 post 跳板（原 lr 存本地单元），重放前 8 B 后回到 base+0x3400；
 * 原函数任意出口返回时进入 post 跳板调用 zvc_pm_res_post_hook()（清请求/应答，
 * daemon 检测到后重连），再恢复原 lr 与返回值返回调用者。
 */
.syntax unified
.thumb

.section .text.wlan_pm_hook,"ax",%progbits
.align 2
.Lsus_tramp:
.global zvc_pm_sus_tramp
.thumb_func
.type zvc_pm_sus_tramp, %function
zvc_pm_sus_tramp:
    push {r0, r1, r2, r3, r12, lr}
    bl   zvc_pm_sus_pre_hook
    pop  {r0, r1, r2, r3, r12, lr}
    .short 0xb5b0        /* push {r4,r5,r7,lr} */
    .short 0xb082        /* sub  sp,#8 */
    ldr  r4, .Lsus_lit
    .short 0xaf00        /* add  r7,sp,#0 */
    ldr  r12, .Lsus_resume
    bx   r12
.size zvc_pm_sus_tramp, .-zvc_pm_sus_tramp

.Lres_tramp:
.global zvc_pm_res_tramp
.thumb_func
.type zvc_pm_res_tramp, %function
zvc_pm_res_tramp:
    adr  r12, .Lres_cell
    str  lr, [r12]
    adr  lr, .Lres_post
    orr  lr, lr, #1
    .short 0x2808        /* cmp  r0,#8 */
    .short 0xb5b0        /* push {r4,r5,r7,lr} */
    .short 0x4604        /* mov  r4,r0 */
    .short 0xaf00        /* add  r7,sp,#0 */
    ldr  r12, .Lres_resume
    bx   r12
.size zvc_pm_res_tramp, .-zvc_pm_res_tramp

.Lres_post:
.thumb_func
.type zvc_pm_res_post, %function
zvc_pm_res_post:
    push {r0, r1, r2, r3, r12, lr}
    bl   zvc_pm_res_post_hook
    pop  {r0, r1, r2, r3, r12, lr}
    adr  r12, .Lres_cell
    ldr  r12, [r12]
    bx   r12
.size zvc_pm_res_post, .-zvc_pm_res_post

.align 2
.Lsus_lit:
    .word 0x00005324
.Lsus_resume:
    .word 0x099c41b5     /* base+0x31b4 | 1 */
.Lres_resume:
    .word 0x099c4401     /* base+0x3400 | 1 */
.Lres_cell:
    .word 0

.global zvc_pm_sus_tramp_va
.hidden zvc_pm_sus_tramp_va
.thumb_func
.type zvc_pm_sus_tramp_va, %function
zvc_pm_sus_tramp_va:
    adr  r0, .Lsus_tramp
    orr  r0, r0, #1
    bx   lr
.size zvc_pm_sus_tramp_va, .-zvc_pm_sus_tramp_va

.global zvc_pm_res_tramp_va
.hidden zvc_pm_res_tramp_va
.thumb_func
.type zvc_pm_res_tramp_va, %function
zvc_pm_res_tramp_va:
    adr  r0, .Lres_tramp
    orr  r0, r0, #1
    bx   lr
.size zvc_pm_res_tramp_va, .-zvc_pm_res_tramp_va
