/* A7C 自绘模块动态加载 ABI（docs/40-UI与菜单/42 §4）：宿主函数表 v1 与模块入口。
 *
 * 模块源码只 include zvc_ui.h / zvc_ui_widget.h / a7c_ui_mod.h；动态构建
 * （-DA7C_UI_DYNAMIC）时由 a7c_ui_mod_shim.c 提供同名 zvc_ui_* 与 a7c_ui_*
 * 转发到入口保存的 g_host；静态直连时由核心直接实现。同一份模块源码
 * 两种构建方式无需修改。
 */
#pragma once

#include <stdint.h>
#include "zvc_ui.h"
#include "zvc_ui_widget.h"
#include "../zvc_look_adjust.h"

/* 宿主 ABI 版本：v7（2026-12-18）起容器声明的是「模块编译所用 Host 视图 ABI」，
 * 装载器按该 ABI 提供只读兼容视图（v5=184 B / v6=200 B 遗留 / v7=188 B），
 * 旧 v5/v6 `.7CM` 无需重编即可在 v7 宿主运行；新增通用服务走 service_get
 * 注册表，不再改 Host 表/升 ABI。
 * v6：曾追加 wifi_shell 快照/命令适配（已迁移至通用 FS/IPC 服务；仅保留
 *     v6 兼容视图供旧 `.7CM` 调用，新 Host 表不再含 wifi 字段）。
 * v7：v1–v4 字段（184 B）之后追加 service_get 通用服务注册表入口。 */
#define A7C_UI_HOST_ABI 7u
#define A7C_UI_HOST_ABI_MIN 5u
#define A7C_UI_HOST_V5_SIZE 184u
#define A7C_UI_HOST_V6_SIZE 200u /* 遗留 v6 兼容视图：v1-v4 + 4 个 wifi 指针 */
#define A7C_UI_HOST_V7_SIZE 188u /* v1-v4 + service_get */
#define A7C_UI_ABI_VIEW_SIZE(abi) \
    ((abi) == A7C_UI_HOST_ABI_MIN ? A7C_UI_HOST_V5_SIZE : \
     ((abi) == 6u ? A7C_UI_HOST_V6_SIZE : A7C_UI_HOST_V7_SIZE))

/* 模块编译所用视图 ABI（= 容器头 0x0C 写入值）。缺省等于当前宿主 ABI；
 * 只用旧字段的模块可显式声明 6（或 5）以同时运行在旧宿主上。 */
#ifndef A7C_UI_MOD_REQUIRED_ABI
#define A7C_UI_MOD_REQUIRED_ABI A7C_UI_HOST_ABI
#endif
#if (A7C_UI_MOD_REQUIRED_ABI) < (A7C_UI_HOST_ABI_MIN) || \
    (A7C_UI_MOD_REQUIRED_ABI) > (A7C_UI_HOST_ABI)
#error "A7C_UI_MOD_REQUIRED_ABI out of supported range"
#endif

/* 通用服务依赖声明（可选，v7 起，Phase 4 门禁）：模块在私有头/源文件中
 * 单行定义，每项 {服务 ID 宏, 最低版本}：
 *   #define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_SD, 1u}}
 * 离线门禁解析该声明并核对源码引用的 A7C_UI_SVC_* 与 a7c_ui_service_get
 * 调用；构建元数据 <id>.json 写入 services 依赖清单。使用 v7 服务须声明
 * 视图 ABI >= 7（缺省当前 ABI）。缺省该宏表示不依赖任何 v7 服务。 */

/* 模块加载策略（.7CM 容器头 flags 0x18，docs/40-UI与菜单/46 §5）：
 * 模块在私有头/源文件单行定义 `#define A7C_UI_MOD_POLICY 1u` 声明开机加载；
 * 缺省 0 = on_demand（首次打开菜单/hub 时加载）。基座不硬编码模块 ID。 */
#define A7C_UI_MOD_POLICY_ON_DEMAND 0u
#define A7C_UI_MOD_POLICY_BOOT      1u

/* title_register 失败返回值（模块可回退到静态 ZVC_TXT_* 文案 ID）。 */
#define A7C_UI_TITLE_FAIL 0xFFFFFFFFu

/* 钩子类别（核心持唯一跳板，见 docs/40-UI与菜单/42 §8.6）。 */
#define A7C_HOOK_EVT_PUSH   1u /* EventManager push(self, ev, flag) */
#define A7C_HOOK_FRAME_PUMP 2u /* UI 帧泵（原 lcd_hud pump 站点） */
/* v4：原生 view 五站点接管回调（VIEW 模块注册；核心只向活跃 VIEW 入口所属
 * 模块的钩子分发）。签名复用 A7cUiHookFn：arg 为模块私有参数，返回值按站点语义解释。 */
#define A7C_HOOK_VIEW_ACTION 3u /* fn(view, raw_action, param, arg) -> 消费 1/0 */
#define A7C_HOOK_VIEW_CURSOR 4u /* fn(view, value, item, arg) -> 返回值 */
#define A7C_HOOK_VIEW_RENDER 5u /* fn(view, 0, 0, arg) -> 1=跳过原绘制 */
#define A7C_HOOK_VIEW_SETVIS 6u /* fn(view, row, on, arg) -> 返回值 */
#define A7C_HOOK_VIEW_EXIT   7u /* fn(view, 0, 0, arg) -> 忽略 */
/* v7：触摸事件钩子（仅当前活跃模块的节点参与分发；UI 线程回调）。
 * 回调类型为 A7cUiTouchFn（与 A7cUiHookFn 不同），返回 1 消费、0 继续。 */
#define A7C_HOOK_TOUCH       8u

/* 模块声明 page7 入口（可选导出对象 a7c_mod_page7，GLOBAL DEFAULT OBJECT，v5）。
 * title：zvc_lang 文本 ID（静态 ZVC_TXT_* 或模块 title_register 返回值）；
 * route：按下后传给模块 enter(ui, route)，由模块解释（如 lut route=1 选择）；
 * kind：入口分发模式（PAGE 标准模块启动 / VIEW 原生 view 五站点接管）；
 * order：入口排序（小在前）。
 * 运行期 page7 页面 token 由核心统一分配，模块不再写死 armed。 */
#define A7C_PAGE7_MAX_ENTRIES 4u
#define A7C_PAGE7_KIND_PAGE 0u
#define A7C_PAGE7_KIND_VIEW 1u
typedef struct A7cPage7Entry {
    uint32_t title;
    uint32_t route;
    uint32_t kind;
    int32_t order;
} A7cPage7Entry;

typedef struct A7cPage7Def {
    uint32_t count;
    A7cPage7Entry entries[A7C_PAGE7_MAX_ENTRIES];
} A7cPage7Def;

/* page7 运行期入口（核心构建，供 page7 shim 读取）。 */
typedef struct ZvcPage7Item {
    const char *label;
    uint32_t armed;
} ZvcPage7Item;

/* ---------------- 声明式原生代码钩子（可选导出对象 a7c_mod_hooks，2026-12-18） ----------------
 * 模块导出 GLOBAL DEFAULT OBJECT a7c_mod_hooks（A7cNativeHookDef，ARM32 332 B）：
 * 核心在模块注册后统一安装并在卸载前撤销，模块不直接改任何原生代码。
 * 站点由 base_kind + offset 描述：ABS=绝对 VA（offset 即 VA）；LIBOBJ=libObj 基址
 * + offset；VIEW=viewUnified2 基址 + offset；AVCAM 保留（当前宿主不支持，安装拒绝）。
 * 安装前核心逐条做原字节门禁（目标内存必须等于 orig[0..orig_len-1]）与区间冲突
 * 检查（核心既有站点 + 其它模块），整表全成或全回滚。
 * mode：REPLACE=在目标处写入 Thumb 跳转（ldr.w pc,[pc,#imm]）到 handler；
 *       WORD_PATCH=把目标首个 32 位字替换为 handler（数据/内联常量补丁，目标 4 字节对齐）。
 * orig_len 只接受 8/12/16；orig 保存原字节供门禁/回滚。REPLACE 的 handler 为模块内
 * Thumb 函数地址（bit0=1），核心生成回放桩（原字节 + 跳回 target+orig_len）供模块调用。
 * 运行期可用 v7 服务 A7C_UI_SVC_HOOK 按 index 取回放桩/开关/查询状态。 */
#define A7C_NHOOK_MAGIC   0x4B483741u
#define A7C_NHOOK_VERSION 1u
#define A7C_NHOOK_MAX     8u
enum {
    A7C_NHOOK_BASE_ABS = 0,
    A7C_NHOOK_BASE_LIBOBJ = 1,
    A7C_NHOOK_BASE_VIEW = 2,
    A7C_NHOOK_BASE_AVCAM = 3
};
enum {
    A7C_NHOOK_MODE_REPLACE = 0,
    A7C_NHOOK_MODE_WORD_PATCH = 1
};
/* 钩子安装/控制返回码（0=成功，负值=失败原因）。 */
enum {
    A7C_NHOOK_OK = 0,
    A7C_NHOOK_ERR_ARG = -1,
    A7C_NHOOK_ERR_DEF = -2,
    A7C_NHOOK_ERR_RANGE = -3,
    A7C_NHOOK_ERR_CONFLICT = -4,
    A7C_NHOOK_ERR_ORIG = -5,
    A7C_NHOOK_ERR_PROTECT = -6,
    A7C_NHOOK_ERR_WRITE = -7,
    A7C_NHOOK_ERR_NOMEM = -8,
    A7C_NHOOK_ERR_STATE = -9,
    A7C_NHOOK_ERR_MODE = -10
};

typedef struct A7cNativeHook {
    uint32_t base_kind;
    uint32_t offset;
    uint32_t orig_len; /* 8/12/16 */
    uint32_t handler;  /* REPLACE: Thumb 函数地址；WORD_PATCH: 新 32 位值 */
    uint32_t arg;
    uint32_t mode;
    uint8_t orig[16];
} A7cNativeHook;

typedef struct A7cNativeHookDef {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    A7cNativeHook hooks[A7C_NHOOK_MAX];
} A7cNativeHookDef;

/* ---------------- 声明式命令模块（可选导出对象 a7c_mod_cmds，2026-12-18） ----------------
 * ZVC_UI_KIND_CMD 模块导出 GLOBAL DEFAULT OBJECT a7c_mod_cmds（A7cCmdDef，ARM32 260 B）：
 * 核心通用命令页负责渲染/按键/返回第 7 页签，模块只提供条目与 get/set 回调；
 * 不占用模块控件池预算（panel_budget/label_budget 可为 0，enter 等回调可省略）。
 * 条目类型：TOGGLE=开关（get 返回 0/1；左右/OK 切换）；ACTION=动作（OK 调
 * set(id,1)）；CYCLE=枚举循环（get 返回选项下标，option_titles 为文本 ID 数组，
 * 左右循环改变，OK 调 set(id, cur) 确认当前值）。 */
#define A7C_CMD_MAX_ITEMS   8u
#define A7C_CMD_MAX_OPTIONS 16u
enum {
    A7C_CMD_TOGGLE = 0,
    A7C_CMD_ACTION = 1,
    A7C_CMD_CYCLE = 2
};

typedef struct A7cCmdItem {
    uint32_t title; /* zvc_lang 文本 ID（含 title_register 返回值） */
    uint32_t id;
    uint32_t type; /* A7C_CMD_* */
    int32_t order;
    uint32_t (*get)(uint32_t id);
    int32_t (*set)(uint32_t id, uint32_t v);
    const uint32_t *option_titles; /* CYCLE：文本 ID 数组 */
    uint32_t option_count;
} A7cCmdItem;

typedef struct A7cCmdDef {
    uint32_t count;
    A7cCmdItem items[A7C_CMD_MAX_ITEMS];
} A7cCmdDef;

#if defined(__arm__) && !defined(ZVC_PACK_HOST)
_Static_assert(sizeof(A7cNativeHook) == 40u, "A7cNativeHook ABI size");
_Static_assert(sizeof(A7cNativeHookDef) == 332u, "A7cNativeHookDef ABI size");
_Static_assert(sizeof(A7cCmdItem) == 32u, "A7cCmdItem ABI size");
_Static_assert(sizeof(A7cCmdDef) == 260u, "A7cCmdDef ABI size");
#endif

/* 钩子回调（输入线程）：evt_push 返回非 0 表示吞掉本次事件；frame_pump 返回值忽略。 */
typedef int32_t (*A7cUiHookFn)(uint32_t mgr, uint32_t ev, uint32_t flag, uint32_t arg);

/* 触摸钩子回调（UI 线程，经 A7C_HOOK_TOUCH 注册）：返回 1 消费、0 继续。
 * 回调内可更新模块状态并重绘控件（属于 UI 线程合法上下文）。 */
typedef int32_t (*A7cUiTouchFn)(const ZvcUiTouchEvent *ev, uint32_t arg);

/* ---------------- 业务服务组 v2（已废弃，仅保留源码/ABI 兼容） ----------------
 * v7 宿主已将 A7cUiHost 中这些字段（lv_xxx / pack_xxx）置 NULL，能力改由 LUT 模块
 * 自行经通用服务（FS/SD/MEM 等）实现；新模块禁止调用下列入口（静态门禁
 * check_ui_modules.py 会拒绝 a7c_ui_lv_/a7c_ui_pack_ 符号）。 */
#define A7C_LUT_SLOTS      19u
#define A7C_LUT_NAME_SZ    32u
#define A7C_PACK_NAME_BYTES 256u
#define A7C_PACK_LIMIT     18u

/* 包列表/导入候选条目（B:/7CM/LUTS、/setting/a7c/packs 下的 .bin 包或暂存区待导入）。 */
typedef struct A7cPackInfo {
    char name[A7C_PACK_NAME_BYTES];
    uint32_t size;  /* 包文件字节数（候选可能为目录项大小） */
    uint32_t looks; /* 包内可用 look 数（0 = 候选/未解析） */
    uint32_t flags; /* bit0 = 当前活动包 */
} A7cPackInfo;

/* 共享 LUT 槽位快照（与 LvState 对应字段同布局；code 为只读短码快照）。 */
typedef struct A7cLutSlot {
    ZvcLookAdjust adjust;
    ZvcLookAdjust saved_adjust;
    int8_t sharpness;
    int8_t saved_sharpness;
    uint16_t reserved;
    uint32_t look_id;
    char name[A7C_LUT_NAME_SZ];
    char code[8]; /* 只读：g_lut_code[slot]（最多 4 字符 + 0；lv_set_slot 忽略） */
} A7cLutSlot;

#if defined(__arm__) && !defined(ZVC_PACK_HOST)
_Static_assert(sizeof(A7cPackInfo) == 268u, "A7cPackInfo ABI size");
_Static_assert(sizeof(A7cLutSlot) == 60u, "A7cLutSlot ABI size");
#endif

/* lv_get/lv_set 标量字段号（只增不改，见 A7cUiHost.lv_get/lv_set）。 */
enum {
    A7C_LV_FIELD_ACTIVE = 1,
    A7C_LV_FIELD_CONFIRMED,
    A7C_LV_FIELD_NUM_SLOTS,
    A7C_LV_FIELD_SAVED_SEL,
    A7C_LV_FIELD_PREVIEW_SEL,
    A7C_LV_FIELD_FOCUS_ROW,
    A7C_LV_FIELD_ARMED,
    A7C_LV_FIELD_VIS_DIRTY,
    A7C_LV_FIELD_LAST_ERROR,
    A7C_LV_FIELD_LAST_NAME_ROW,
    A7C_LV_FIELD_ROWS_PATCHED,
    A7C_LV_FIELD_DIAG0,
};

/* ---------------- v7：通用服务注册表（docs/40-UI与菜单/41 §11） ----------------
 * 服务按数字 ID 注册；新增服务/升版本不改 A7cUiHost、不升 ABI。服务描述头
 * 为只读 POD（ARM32 20 B），vt 指向只读函数表；缺失或版本不足时
 * a7c_ui_service_get 返回 NULL，模块必须判空降级。 */
#define A7C_UI_SVC_FS   0x0001u /* 沙箱文件服务：v1 只读前缀 / v2 可写+原子替换 */
#define A7C_UI_SVC_TIME 0x0002u /* 时间服务（A7cUiTimeVt） */
#define A7C_UI_SVC_IPC  0x0003u /* 通用外部 daemon 通道（A7cUiIpcVt） */
#define A7C_UI_SVC_LOG  0x0004u /* 诊断日志（A7cUiLogVt） */
#define A7C_UI_SVC_SD   0x0005u /* SD 卡（B:）Fsys 文件原语（A7cUiSdVt） */
#define A7C_UI_SVC_KMOD 0x0006u /* 通用内核模块加载/控制通道（A7cUiKmodVt） */
#define A7C_UI_SVC_MEM  0x0007u /* 进程内存/工作区/库基址原语（A7cUiMemVt，v2） */
#define A7C_UI_SVC_HOOK 0x0008u /* 声明式原生钩子运行期控制（A7cUiHookSvcVt） */
#define A7C_UI_SVC_PROC 0x0009u /* 通用进程启动/存活/信号（A7cUiProcVt） */
#define A7C_UI_SVC_TOUCH 0x000Au /* 触摸屏原始状态（A7cUiTouchVt，v1） */
#define A7C_UI_SVC_WIDGET 0x000Bu /* 控件几何热更新（A7cUiWidgetVt，v1） */
#define A7C_UI_SVC_NET  0x000Cu /* 通用 TCP socket 原语（A7cUiNetVt，v1） */
#define A7C_UI_SVC_PM   0x000Du /* 电源管理原语（A7cUiPmVt，v1） */

typedef struct A7cUiService {
    uint32_t id;
    uint32_t version;
    uint32_t size;     /* 服务结构字节数（含 vt 指针），模块按前缀读取 */
    uint32_t reserved; /* 必须为 0 */
    const void *vt;    /* 只读函数表（宿主持有） */
} A7cUiService;

#if defined(__arm__) && !defined(ZVC_PACK_HOST)
_Static_assert(sizeof(A7cUiService) == 20u, "A7cUiService ABI size");
#endif
#define A7C_UI_SVC_SIZE 20u

/* --- FS v1（只读） --- */
#define A7C_UI_FS_MAX_NAME 64u
#define A7C_UI_FS_MAX_READ 4096u
#define A7C_UI_FS_MAX_LIST 32u
#define A7C_UI_FS_OK          0
#define A7C_UI_FS_ERR_ARG    (-1)
#define A7C_UI_FS_ERR_DENIED (-2)
#define A7C_UI_FS_ERR_NOTFOUND (-3)
#define A7C_UI_FS_ERR_TOOSMALL (-4)
#define A7C_UI_FS_ERR_IO     (-5)
#define A7C_UI_FS_ERR_FULL   (-6)
#define A7C_UI_FS_ERR_EXIST  (-7)

typedef struct A7cUiFsStat {
    uint32_t size;
    uint32_t is_dir;
    uint32_t mtime;
    uint32_t reserved;
} A7cUiFsStat;

typedef struct A7cUiFsEnt {
    char name[A7C_UI_FS_MAX_NAME];
    uint32_t size;
    uint32_t is_dir;
    uint32_t reserved;
} A7cUiFsEnt;

typedef struct A7cUiFsVt {
    int32_t (*stat)(const char *path, A7cUiFsStat *out);
    int32_t (*list)(const char *path, A7cUiFsEnt *out, uint32_t cap, uint32_t *count);
    int32_t (*read)(const char *path, uint32_t off, void *buf, uint32_t cap, uint32_t *out_len);
} A7cUiFsVt;

/* --- FS v2（v1 前缀 + 写/删/原子替换/建目录/目录同步） ---
 * 可读根：/tmp/wifi_shell、/setting/a7c、/setting/zvc；
 * 可写根：/tmp/wifi_shell、/setting/a7c。模块负责自身文件格式与回滚策略。 */
typedef struct A7cUiFsV2Vt {
    int32_t (*stat)(const char *path, A7cUiFsStat *out);
    int32_t (*list)(const char *path, A7cUiFsEnt *out, uint32_t cap, uint32_t *count);
    int32_t (*read)(const char *path, uint32_t off, void *buf, uint32_t cap, uint32_t *out_len);
    int32_t (*write)(const char *path, const void *buf, uint32_t len);
    int32_t (*remove)(const char *path);
    int32_t (*replace)(const char *path, const char *tmp, const void *buf, uint32_t len);
    int32_t (*mkdir)(const char *path);
    int32_t (*sync_dir)(const char *path);
} A7cUiFsV2Vt;

/* --- SD v1（B: 盘 Fsys 文件原语，无包语义） --- */
#define A7C_UI_SD_MAX_NAME 64u
#define A7C_UI_SD_MAX_LIST 64u
#define A7C_UI_SD_OK          0
#define A7C_UI_SD_ERR_ARG    (-1)
#define A7C_UI_SD_ERR_NOTMOUNT (-2)
#define A7C_UI_SD_ERR_NOTFOUND (-3)
#define A7C_UI_SD_ERR_TOOSMALL (-4)
#define A7C_UI_SD_ERR_IO     (-5)
#define A7C_UI_SD_ERR_FULL   (-6)

typedef struct A7cUiSdEnt {
    char name[A7C_UI_SD_MAX_NAME];
    uint32_t size;
    uint32_t is_dir;
    uint32_t reserved;
} A7cUiSdEnt;

typedef struct A7cUiSdVt {
    int32_t (*mounted)(void);
    int32_t (*list)(const char *dir, A7cUiSdEnt *out, uint32_t cap, uint32_t *count);
    int32_t (*stat)(const char *path, uint32_t *size); /* 1=存在 0=不存在 负=错误 */
    int32_t (*read)(const char *path, uint32_t off, void *buf, uint32_t cap, uint32_t *out_len);
    int32_t (*write)(const char *path, const void *buf, uint32_t len); /* 覆盖写整个文件 */
    int32_t (*remove)(const char *path);
} A7cUiSdVt;

/* --- KMOD v1（通用内核模块装载 + 模块控制通道） ---
 * load_file 支持 /setting 路径（VFS）与 B:/ 路径（Fsys）；loaded(name) 查询
 * /proc/modules；ctrl(fd, a, b) 等价于对保留 fd 的一次 write(2)，由内核模块解释，
 * 基座不感知具体模块协议。 */
typedef struct A7cUiKmodVt {
    int32_t (*load_file)(const char *path);
    int32_t (*loaded)(const char *name);
    int32_t (*ctrl)(uint32_t fd, uint32_t a, uint32_t b);
} A7cUiKmodVt;

/* --- MEM v2（v1 前缀 + 运行期库基址解析） ---
 * workspace_alloc/free：匿名 RW 临时缓冲（可大于模块静态预算，用于导入/扫描）；
 * read/write：按运行期 VA 读写本进程内存；write 负责临时代码/数据页写权限并在
 * 写入后校验；protect(va,len,prot) 供模块做页面保护/还原。
 * v2：read 先按 /proc/self/maps 校验区间可读，未映射/不可读返回 -1（不解引用，
 * 避免崩 im.elf）；追加 module_base(name, base)：按 soname 从 /proc/self/maps
 * 解析该库可执行段（r-xp、文件偏移 0）的运行期基址，0=找到写入 *base，-1=未映射。 */
typedef struct A7cUiMemVt {
    void *(*workspace_alloc)(uint32_t bytes);
    void (*workspace_free)(void *p, uint32_t bytes);
    int32_t (*read)(uint32_t va, void *buf, uint32_t len);
    int32_t (*write)(uint32_t va, const void *buf, uint32_t len);
    int32_t (*protect)(uint32_t va, uint32_t len, uint32_t prot);
    int32_t (*module_base)(const char *name, uint32_t *base);
} A7cUiMemVt;

/* --- HOOK v1（声明式原生钩子运行期控制，index 为本模块 a7c_mod_hooks 下标） ---
 * replay(index)：返回核心生成的回放桩地址（执行被覆盖的原字节后跳回 target+orig_len）；
 *   仅 REPLACE 且已启用时返回非 0，其余返回 0。
 * enable(index, on)：运行时启用/停用单条钩子（0=还原原字节，1=重新写入补丁）；
 *   0 成功，负值为 A7C_NHOOK_ERR_*。
 * state(index)：返回 1=启用的补丁态，0=停用/原字节态，负值为错误。 */
typedef struct A7cUiHookSvcVt {
    uint32_t (*replay)(uint32_t index);
    int32_t (*enable)(uint32_t index, uint32_t on);
    int32_t (*state)(uint32_t index);
} A7cUiHookSvcVt;

/* --- PROC v1（通用进程原语，宿主内部用裸 syscall 实现） ---
 * spawn：按绝对路径拉起常驻子进程（宿主 double-fork + setsid + 关闭继承 fd +
 *   stdin/stdout/stderr -> /dev/null），argv/envp 以 NULL 结尾，可传 NULL 使用默认环境；
 *   成功返回 A7C_UI_PROC_OK 并写 *out_pid（detached daemon pid）。模块不得阻塞等待子进程。
 * alive：pid>0 且进程存在（可发信号）返回 1，否则 0。
 * kill：发送信号（sig=15/9 等），成功 0。
 * chmod：修改文件权限位（如 FS v2 在 vfat/posix_attr 上写出的可执行文件需补 0755）。 */
#define A7C_UI_PROC_OK        0
#define A7C_UI_PROC_ERR_ARG  (-1)
#define A7C_UI_PROC_ERR_FAIL (-2)
typedef struct A7cUiProcVt {
    int32_t (*spawn)(const char *path, const char *const *argv,
                     const char *const *envp, int32_t *out_pid);
    int32_t (*alive)(int32_t pid);
    int32_t (*kill)(int32_t pid, int32_t sig);
    int32_t (*chmod)(const char *path, uint32_t mode);
} A7cUiProcVt;

/* --- TOUCH v1（触摸屏原始状态；核心轮询后归一化为 ZvcUiTouchEvent 分发） ---
 * poll 返回 A7C_UI_TOUCH_OK 时 out 有效：x/y 为屏幕像素坐标（0..639/0..479，
 * 无有效坐标时 -1/-1），down=1 表示手指接触中（固件 state==5）。
 * 不提供阻塞等待/中断回调；核心在 UI 帧泵中按帧轮询并自行做按下/移动/抬起归一化。 */
#define A7C_UI_TOUCH_MAX_X 640u
#define A7C_UI_TOUCH_MAX_Y 480u
#define A7C_UI_TOUCH_OK          0
#define A7C_UI_TOUCH_ERR_ARG    (-1)
#define A7C_UI_TOUCH_ERR_UNAVAIL (-2)
#define A7C_UI_TOUCH_TAP_SLOP   20 /* 判定 tap 的最大位移（px） */

typedef struct A7cUiTouchRaw {
    int16_t x;
    int16_t y;
    uint32_t down;     /* 1=接触中，0=抬起/无触摸 */
    uint32_t reserved;
} A7cUiTouchRaw;

typedef struct A7cUiTouchVt {
    int32_t (*poll)(A7cUiTouchRaw *out);
} A7cUiTouchVt;

/* --- WIDGET v1（控件几何热更新；不改 A7cUiHost 布局/ABI） ---
 * label_rect_i 与 zvc_ui_panel_rect_i 对称：在 enter/action/draw 上下文内
 * 重设已有 Label 的位置与尺寸（用于密码键盘等动态布局）；不改对齐/字体/文本。*/
typedef struct A7cUiWidgetVt {
    void (*label_rect_i)(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
} A7cUiWidgetVt;

/* --- NET v1（通用非阻塞 TCP socket 原语；宿主内部用裸 syscall 实现） ---
 * 全部非阻塞、无内部线程/无等待，模块在 FRAME_PUMP 状态机中循环推进：
 *   listen_tcp(port)：绑定 0.0.0.0:port 并 listen；返回 listener fd（>=0）或负错误码；
 *   accept(lfd)：有连接返回 conn fd（>=0），无连接返回 A7C_UI_NET_AGAIN；
 *   recv(cfd,buf,cap)：>0 字节数；0=对端关闭；负为错误码（无数据 A7C_UI_NET_AGAIN）；
 *   send(cfd,buf,len)：>0 已发送字节数；负为错误码（不触发 SIGPIPE）；
 *   close_fd(fd)：关闭 listener 或 conn；成功 0；
 *   local_ip(buf,cap)：写本机 wlan0 IPv4 文本；1=已写，0=无地址（空串），负=错误；
 *   status(fd,*flags)：0 成功并写 A7C_UI_NET_FLAG_*；负=错误。 */
#define A7C_UI_NET_FLAG_READABLE    1u
#define A7C_UI_NET_FLAG_WRITABLE    2u
#define A7C_UI_NET_FLAG_PEER_CLOSED 4u
#define A7C_UI_NET_AGAIN          (-2)
#define A7C_UI_NET_ERR_ARG        (-1)
#define A7C_UI_NET_ERR_INUSE      (-3)
#define A7C_UI_NET_ERR_DENIED     (-4)
#define A7C_UI_NET_ERR_IO         (-5)

typedef struct A7cUiNetVt {
    int32_t (*listen_tcp)(uint32_t port);
    int32_t (*accept)(int32_t lfd);
    int32_t (*recv)(int32_t cfd, void *buf, uint32_t cap);
    int32_t (*send)(int32_t cfd, const void *buf, uint32_t len);
    int32_t (*close_fd)(int32_t fd);
    int32_t (*local_ip)(char *buf, uint32_t cap);
    int32_t (*status)(int32_t fd, uint32_t *flags);
} A7cUiNetVt;

/* --- PM v1（休眠协调与自动关机抑制原语） ---
 * suspend_guard_install：宿主在固件 WLAN 资源挂起/恢复回调入口安装保护钩子
 * （A7C 2.02 libWlanResource.so 的 wlanResource_sus/res）：休眠前通知外部
 * daemon 停掉自建 supplicant 再让 WLAN 收尾，恢复后通知 daemon 重新联网，
 * 使相机保持正常自动休眠/唤醒能力。幂等；0=已安装，负=错误。
 * auto_poweroff_inhibit/release：连接期间禁止/恢复相机自动关机（会调用
 * 固件 libNetService 的 NsMiscMssDisable/EnableAutoPowerOff，对齐原生电脑
 * 遥控行为）；仅当模块配置明确关闭“连接后允许休眠”时使用。服务缺失时
 * 模块判空降级。 */
#define A7C_UI_PM_OK           0
#define A7C_UI_PM_ERR_UNAVAIL (-1)
#define A7C_UI_PM_ERR_FAIL    (-2)

typedef struct A7cUiPmVt {
    int32_t (*suspend_guard_install)(void);
    int32_t (*auto_poweroff_inhibit)(void);
    int32_t (*auto_poweroff_release)(void);
} A7cUiPmVt;

/* --- TIME v1 --- */
typedef struct A7cUiTimeVt {
    uint32_t (*uptime_ms)(void);
    uint32_t (*wall_epoch_s)(void);
} A7cUiTimeVt;

/* --- LOG v1 --- */
#define A7C_UI_LOG_MAX_MSG 96u
typedef struct A7cUiLogVt {
    void (*write)(uint32_t level, const char *msg);
} A7cUiLogVt;

/* --- IPC v1（通用外部 daemon 通道，非阻塞） --- */
#define A7C_UI_IPC_CH_WIFI 1u
#define A7C_UI_IPC_MAX_REQ 256u
#define A7C_UI_IPC_MAX_RPL 4096u
#define A7C_UI_IPC_OK        0
#define A7C_UI_IPC_ERR_ARG   (-1)
#define A7C_UI_IPC_ERR_DOWN  (-2)
#define A7C_UI_IPC_ERR_BUSY  (-3)
#define A7C_UI_IPC_ERR_TOOBIG (-4)
#define A7C_UI_IPC_ERR_REJECT (-5)

typedef struct A7cUiIpcVt {
    int32_t (*send)(uint32_t chan, const void *req, uint32_t len);
    int32_t (*poll)(uint32_t chan, void *reply, uint32_t cap, uint32_t *out_len);
    int32_t (*status)(uint32_t chan, uint32_t *flags, uint32_t *seq);
} A7cUiIpcVt;

/* 宿主函数表 v7（ARM32：struct_size=188 = v1-v4 184 B + service_get）。
 * wifi 业务字段已迁出（新模块经 FS/IPC 通用服务访问）；旧 v6 `.7CM`
 * 由宿主构造 200 B 遗留兼容视图继续运行。 */
typedef struct A7cUiHost {
    uint32_t struct_size; /* == sizeof(A7cUiHost) */
    uint32_t abi;         /* == A7C_UI_HOST_ABI */

    /* --- UI 原语组：与 zvc_ui_widget.h 公共 API 一一对应 --- */
    uint32_t (*libobj_base)(void);
    uint32_t (*libobj_addr)(uint32_t off);
    int (*layer_new)(ZvcUiLayer *ly, const char *name, int clear_flag);
    void (*layer_top)(uint32_t layer);
    void (*layer_active)(uint32_t layer, int on);
    void (*layer_show)(uint32_t layer);
    void (*layer_hide)(uint32_t layer);
    void *(*pool_alloc)(uint32_t bytes);
    uint32_t (*fbits)(uint32_t v);
    void (*panel_color)(void *p, ZvcUiColor c);
    void (*panel_rect_i)(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    void (*panel_rect)(void *p, float x, float y, float w, float h);
    void (*panel_init)(const ZvcUiLayer *ly, void *p,
                       float x, float y, float w, float h, ZvcUiColor c);
    void (*panel_init_i)(const ZvcUiLayer *ly, void *p,
                         uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         ZvcUiColor c);
    void (*label_font)(void *p, uint32_t font_attr);
    int (*label_init)(const ZvcUiLayer *ly, void *p,
                      float x, float y, float w, float h,
                      uint32_t ha, const char *text, const uint32_t *attr);
    int (*label_init_i)(const ZvcUiLayer *ly, void *p,
                        uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        uint32_t ha, const char *text, const uint32_t *attr);
    void (*label_text)(void *p, const char *text);
    const uint32_t *label_attr;

    /* --- 核心服务组 --- */
    uint32_t (*view)(const ZvcUi *ui);
    void *(*pool)(ZvcUi *ui, uint32_t bytes);
    int32_t (*launch)(ZvcUi *ui, const A7cUiModule *mod);

    /* --- 语言服务组（单语简中；旧三参调用仅首参生效） --- */
    const char *(*text)(uint32_t id); /* 同 zvc_sd_lang_text */
    uint32_t (*title_register)(const char *txt);

    /* --- 资源服务组（配额内存，仅 enter 作用域可用） --- */
    void *(*mem_alloc)(uint32_t bytes, uint32_t align);
    uint32_t (*mem_used)(void);

    /* --- 钩子服务组 --- */
    int32_t (*hook_add)(uint32_t kind, void *fn, uint32_t arg);
    int32_t (*hook_del)(uint32_t kind, void *fn);

    /* --- 业务服务组 v2（已废弃；v7 宿主全部置 NULL，仅保留旧 .7CM 偏移兼容） --- */
    uint32_t (*view_base)(void); /* viewUnified2 运行期基址（原生视图站点用） */
    int32_t (*lv_reload_bundle)(void);
    uint32_t (*lv_get)(uint32_t field);
    int32_t (*lv_set)(uint32_t field, uint32_t value);
    int32_t (*lv_get_slot)(uint32_t slot, A7cLutSlot *out);
    int32_t (*lv_set_slot)(uint32_t slot, const A7cLutSlot *in);
    int32_t (*pack_list)(A7cPackInfo *out, uint32_t cap, char *active,
                         uint32_t active_cap);
    int32_t (*pack_import_list)(A7cPackInfo *out, uint32_t cap,
                                uint32_t *out_count);
    int32_t (*pack_activate)(const char *name);
    int32_t (*pack_import_one)(const char *name);
    int32_t (*pack_delete)(const char *name, int32_t *out_fallback);

    /* --- v3：共享 pack/lv 数据持久化原语 + 核心通用服务（只增不改） ---
     * 方向 2（docs/40-UI与菜单/42 §7.1）：Host 只提供共享数据层（g_lv/pack_store），
     * LUT 专属业务（apply/cfg/commit/rollback）在模块内实现。 */
    int32_t (*pack_load_state)(void);        /* 活动包 + 每包记忆 -> g_lv */
    int32_t (*pack_save_state)(uint32_t sel); /* g_lv 调整/强度 -> 活动包记忆 */
    int32_t (*pack_sync_state)(void);        /* g_lv saved_* -> 包视图缓存 */
    int32_t (*reopen_menu_tab7)(void);       /* 合成 MENU 回第 7 页签（核心） */

    /* --- v4：原生 view 接管模块访问共享 LvState（仅 VIEW 模块使用） ---
     * 返回宿主 LvState 运行期地址；模块只经此指针读写共享槽表（不含路由 armed）。 */
    uint32_t (*lv_state_base)(void);

    /* --- v7：通用服务注册表（v1-v4 之后追加；wifi 业务字段已迁出） --- */
    const A7cUiService *(*service_get)(uint32_t id, uint32_t min_version);
} A7cUiHost;

#if defined(__arm__) && !defined(ZVC_PACK_HOST)
_Static_assert(sizeof(A7cUiHost) == A7C_UI_HOST_V7_SIZE, "A7cUiHost v7 ABI size");
#endif

/* 模块导出符号：每个 .7CM 必须有且仅有一个（GLOBAL DEFAULT FUNC）。 */
const A7cUiModule *a7c_mod_entry(const A7cUiHost *host, uint32_t host_abi);

/* 静态直连与动态 shim 同名的模块侧服务入口。 */
const char *a7c_ui_text(uint32_t id);
uint32_t a7c_ui_title_register(const char *txt);
int32_t a7c_ui_hook_add(uint32_t kind, void *fn, uint32_t arg);
int32_t a7c_ui_hook_del(uint32_t kind, void *fn);

/* 业务服务组 v2 模块侧入口（已废弃；动态构建由 a7c_ui_mod_shim.c 转发，
 * v7 宿主字段为 NULL 将返回失败；静态实现 a7c_ui_biz.c 已删除）。
 * 仅保留给旧模块源码兼容，新模块禁止使用。 */
uint32_t a7c_ui_view_base(void);
int32_t a7c_ui_lv_reload_bundle(void);
uint32_t a7c_ui_lv_get(uint32_t field);
int32_t a7c_ui_lv_set(uint32_t field, uint32_t value);
int32_t a7c_ui_lv_get_slot(uint32_t slot, A7cLutSlot *out);
int32_t a7c_ui_lv_set_slot(uint32_t slot, const A7cLutSlot *in);
int32_t a7c_ui_pack_list(A7cPackInfo *out, uint32_t cap, char *active,
                         uint32_t active_cap);
int32_t a7c_ui_pack_import_list(A7cPackInfo *out, uint32_t cap,
                                uint32_t *out_count);
int32_t a7c_ui_pack_activate(const char *name);
int32_t a7c_ui_pack_import_one(const char *name);
int32_t a7c_ui_pack_delete(const char *name, int32_t *out_fallback);

/* 配额内存包装（Host 表 mem_alloc/mem_used 的模块侧入口；仅 enter 作用域可用）。 */
void *a7c_ui_mem_alloc(uint32_t bytes, uint32_t align);
uint32_t a7c_ui_mem_used(void);

/* 共享 pack/lv 数据服务 v3 模块侧入口（动态构建由 shim 转发；静态实现见 host_svc）。 */
int32_t a7c_ui_pack_load_state(void);
int32_t a7c_ui_pack_save_state(uint32_t sel);
int32_t a7c_ui_pack_sync_state(void);
int32_t a7c_ui_reopen_menu_tab7(void);
uint32_t a7c_ui_lv_state_base(void);

/* 通用服务注册表 v7 模块侧入口（动态构建由 shim 转发到 Host->service_get；
 * 静态实现见 host_svc/a7c_ui_svc.c）。返回 NULL 表示宿主不支持/该服务缺失/
 * 版本低于 min_version，调用方必须判空降级。 */
const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version);

/* 可选导出：模块 page7 入口定义（不定义 = 不向 page7 注入入口）。 */
extern const A7cPage7Def a7c_mod_page7;

/* 可选导出：声明式原生钩子表 / 命令模块定义（不定义 = 不使用该能力）。 */
extern const A7cNativeHookDef a7c_mod_hooks;
extern const A7cCmdDef a7c_mod_cmds;
