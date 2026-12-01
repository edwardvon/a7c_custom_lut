/* M8 v2 面板 blob：按运行期 VMA 链接（无 ASLR，无需回放重定位）。
 * .lv_data 必须最前：LvState 固定位于 blob 偏移 0（M7 菜单 payload 的硬契约）。 */
ENTRY(lv_tramp_action)
SECTIONS {
  . = 0x16F0D0A8;
  .lv_data : { *(.lv_data) }
  . = ALIGN(4);
  .text : { *(.text*) }
  . = ALIGN(4);
  .hooks : { *(.hooks) }
  . = ALIGN(4);
  .rodata : { *(.rodata*) }
  . = ALIGN(4);
  .data : { *(.data*) }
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
  }
}
