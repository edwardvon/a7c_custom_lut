/* preload 运行时共享数据与平台骨架。
 *
 * M0：导出 ZvcUiBinding（由 zvc_boot 在运行期写入）。
 * M3：语言模式来自 libObj 的 LkmLanguageIF::GetMode()，文案统一走 zvc_sd_lang_text。
 */
#include "../zvc_platform.h"
#include "../zvc_lang.h"

/* 静态初始化必须与 boot 的 empty_binding 校验一致：只有 abi 非 0。 */
__attribute__((used))
ZvcUiBinding zvc_ui_binding = {
    .abi = ZVC_UI_ABI,
};

/* ---------------- 语言（M3：接 A7C libObj GetMode） ---------------- */
static int g_zvc_lang_mode = -1;

__attribute__((used))
int zvc_lang_mode(void)
{
    if (g_zvc_lang_mode >= 0)
        return g_zvc_lang_mode;
    uint32_t libobj = zvc_ui_binding.libobj_base;
    if (!libobj || !ZVC_PLATFORM_LANG_GETTER)
        return -1;
    g_zvc_lang_mode = ((int (*)(void))(libobj + ZVC_PLATFORM_LANG_GETTER))();
    return g_zvc_lang_mode;
}

/* 三语文案按 enum 顺序拼成 NUL 分隔块，避免指针表和跳转表吃掉 text 预算。 */
#define X_CN(name, cn, tw, en) cn "\0"
#define X_TW(name, cn, tw, en) tw "\0"
#define X_EN(name, cn, tw, en) en "\0"
static const char zvc_str_cn[] = ZVC_UI_STRINGS(X_CN);
static const char zvc_str_tw[] = ZVC_UI_STRINGS(X_TW);
static const char zvc_str_en[] = ZVC_UI_STRINGS(X_EN);
#undef X_CN
#undef X_TW
#undef X_EN

__attribute__((used))
const char *zvc_sd_lang_text(uint32_t id)
{
    int mode = zvc_lang_mode();
    const char *p = mode == ZVC_LANG_ZH_CN ? zvc_str_cn :
                    mode == ZVC_LANG_ZH_TW ? zvc_str_tw : zvc_str_en;
    if (id >= ZVC_TXT_COUNT)
        return "";
    for (uint32_t i = 0; i < id; i++) {
        while (*p)
            p++;
        p++;
    }
    return p;
}
