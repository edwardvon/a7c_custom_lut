/* 通用 VIEW 转发壳 blob（shell-v2）：固定运行期 VMA（无 ASLR）。
 * .hooks 必须在最前（blob offset 0）：5 个 trampoline 从固定 cave 起步。
 * 布局：.hooks（5 个 trampoline）→ .loader（延迟加载器代码/常量）→
 * .lv_ctl（加载状态字）→ .lv_data（5 个函数指针 cell）→
 * .stage_bind（32 B 暂存 binding）→ .stage_state（36 B 暂存路由状态）。 */
ENTRY(lv_tramp_action)
SECTIONS {
  . = 0x16F0D0A8;
  .hooks : { *(.hooks) }
  . = ALIGN(4);
  .loader : { *(.loader*) *(.text*) *(.rodata*) }
  . = ALIGN(4);
  .lv_ctl : { *(.lv_ctl) }
  . = ALIGN(4);
  .lv_data : { *(.lv_data) }
  . = ALIGN(4);
  .stage_bind : { *(.stage_bind) }
  . = ALIGN(4);
  .stage_state : { *(.stage_state) }
  . = ALIGN(4);
  __blob_end = .;
  /DISCARD/ : {
    *(.ARM.exidx*)
    *(.ARM.extab*)
    *(.ARM.attributes)
    *(.comment)
    *(.note*)
    *(.llvm_addrsig)
    *(.eh_frame*)
    *(.data*)
    *(.bss*)
  }
}
