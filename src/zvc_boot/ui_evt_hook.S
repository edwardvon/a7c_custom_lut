/* EventManager::push 入口 hook 跳板（ui_core 版，Thumb）。
 *
 * 与 lcd_hud_hook.S 同一站点、同样覆盖前 8 B；处理器换成
 * zvc_ui_evt_hook(mgr, ev, flag)：在 hub 路由下接管 LUT 管理的 MENU
 * 按下（消费并投递合成 UP 事件，由 UI 线程 action 切回 hub），其余
 * 事件全部委托 lcd_hud_evt_hook，保持 HUD 键处理语义不变。
 *
 * libObj+0x8A1894 原 12 B：
 *   2d e9 f0 41   push.w {r4,r5,r6,r7,r8,lr}
 *   84 b0         sub    sp, #0x10
 *   04 46         mov    r4, r0
 *   02 af         add    r7, sp, #8
 *   08 46         mov    r0, r1
 * 跳板重放前 8 B（push.w/sub/mov r4,r0）后跳 libObj+0x8A189C 续跑。
 */
.syntax unified
.thumb

.section .text.ui_evt_hook,"ax",%progbits
.align 2
.global zvc_ui_evt_tramp
.thumb_func
.type zvc_ui_evt_tramp, %function
zvc_ui_evt_tramp:
.Ltramp:
    push {r0, r1, r2, r3, r12, lr}
    bl   zvc_ui_evt_hook
    cmp  r0, #0
    bne  1f
    pop  {r0, r1, r2, r3, r12, lr}
    /* 重放原厂前 8 字节：push.w {r4-r8,lr}; sub sp,#0x10; mov r4,r0 */
    .short 0xe92d, 0x41f0
    .short 0xb084
    .short 0x4604
    adr  r12, .Lcells
    ldr  r12, [r12]
    bx   r12
1:
    /* 消费：恢复寄存器后按原厂语义返回 0 */
    pop  {r0, r1, r2, r3, r12, lr}
    movs r0, #0
    bx   lr
.size zvc_ui_evt_tramp, .-zvc_ui_evt_tramp

.align 2
.Lcells:
    .word 0

/* C 侧安装辅助（PC 相对访问本段数据，不产生额外动态重定位字）。 */
.global zvc_ui_evt_resume_set
.hidden zvc_ui_evt_resume_set
.thumb_func
.type zvc_ui_evt_resume_set, %function
zvc_ui_evt_resume_set:
    adr  r3, .Lcells
    str  r0, [r3]
    bx   lr
.size zvc_ui_evt_resume_set, .-zvc_ui_evt_resume_set

.global zvc_ui_evt_tramp_va
.hidden zvc_ui_evt_tramp_va
.thumb_func
.type zvc_ui_evt_tramp_va, %function
zvc_ui_evt_tramp_va:
    adr  r0, .Ltramp
    orr  r0, r0, #1
    bx   lr
.size zvc_ui_evt_tramp_va, .-zvc_ui_evt_tramp_va

/* 每帧 UI 泵入口跳板（UI 主线程）：libObj+0x8A6CC4（渲染入口）。
 * 原 8 B：
 *   8a6cc4: push.w {r4,r5,r6,r7,r8,lr}
 *   8a6cc8: mov r4, r0
 *   8a6cca: ldr r5, [pc, #0x84]   → 字面 0x00b2c0ba
 *   续跳 8a6ccc。暂停 g_self_push 由 C 侧处理，分发 FRAME_PUMP 钩子。 */
.global zvc_ui_pump_tramp
.thumb_func
.type zvc_ui_pump_tramp, %function
zvc_ui_pump_tramp:
.Lpump_tramp:
    push {r0, r1, r2, r3, r12, lr}
    bl   zvc_ui_pump_hook
    pop  {r0, r1, r2, r3, r12, lr}
    .short 0xe92d, 0x41f0
    .short 0x4604
    ldr  r5, .Lpump_lit
    adr  r12, .Lpump_cells
    ldr  r12, [r12]
    bx   r12
.size zvc_ui_pump_tramp, .-zvc_ui_pump_tramp

.align 2
.Lpump_lit:
    .word 0x00b2c0ba
.Lpump_cells:
    .word 0

.global zvc_ui_pump_resume_set
.hidden zvc_ui_pump_resume_set
.thumb_func
.type zvc_ui_pump_resume_set, %function
zvc_ui_pump_resume_set:
    adr  r3, .Lpump_cells
    str  r0, [r3]
    bx   lr
.size zvc_ui_pump_resume_set, .-zvc_ui_pump_resume_set

.global zvc_ui_pump_tramp_va
.hidden zvc_ui_pump_tramp_va
.thumb_func
.type zvc_ui_pump_tramp_va, %function
zvc_ui_pump_tramp_va:
    adr  r0, .Lpump_tramp
    orr  r0, r0, #1
    bx   lr
.size zvc_ui_pump_tramp_va, .-zvc_ui_pump_tramp_va
