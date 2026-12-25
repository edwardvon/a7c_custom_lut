/* preload 运行时共享数据与平台骨架。
 *
 * M0：导出 ZvcUiBinding（由 zvc_boot 在运行期写入）。
 * 文案统一走 zvc_sd_lang_text；2026-12-25 起移除多语言，仅编入简中文案。
 */
#include "../zvc_platform.h"
#include "../zvc_lang.h"

/* 静态初始化必须与 boot 的 empty_binding 校验一致：只有 abi 非 0。 */
__attribute__((used))
ZvcUiBinding zvc_ui_binding = {
    .abi = ZVC_UI_ABI,
};

/* 文案按 enum 顺序拼成 NUL 分隔块，避免指针表和跳转表吃掉 text 预算。 */
#define X_CN(name, cn, tw, en) cn "\0"
static const char zvc_str_cn[] = ZVC_UI_STRINGS(X_CN);
#undef X_CN

__attribute__((used))
const char *zvc_sd_lang_text(uint32_t id)
{
    if (id >= ZVC_TXT_COUNT)
        return "";
    const char *p = zvc_str_cn;
    for (uint32_t i = 0; i < id; i++) {
        while (*p)
            p++;
        p++;
    }
    return p;
}
