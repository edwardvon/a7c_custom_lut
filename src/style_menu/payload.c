/* A7C custom color menu payload (M7.5, row injection).
 *
 * The A7C tab bar is driven by a fixed 6-entry table outside the node model:
 * a 7th root child is drawn as an empty black cell and can never be entered.
 * The page row list is also drawn into 6 fixed slots, so rows appended to an
 * already-full page exist in navigation but are never painted.  We therefore
 * append to a sparse page: page 14 of tab 1 (3 stock rows, 5 after ours).
 *
 *   root -> stock tab 1 -> stock page 14 -> { 3 stock rows, LUT选择, LUT刷新 }
 *
 * 首行「LUT包」当前没有功能（只照搬原厂「开/关」两个子项），暂时不挂到页面
 * 上：row1 及其子项仍保留在 ctx 里（布局与安装器硬编码的偏移不变），只是
 * install_rows 不再把它写进 page_kids。恢复时把 attach 段改回 n+3 即可。
 *
 * Every node keeps the stock 40-byte CmnViewSettingNode layout and the stock
 * vtable (copied from root->vtable at run time), so the native row list, label
 * and popup widgets do all the drawing.  Option labels are real resource ids
 * from the shipped string table (id 0 would render as nothing).  Our two row
 * titles use private resid values that are absent from the table; a run-time
 * GEN_Label::setText entry stub maps them to custom text, so stock menu rows
 * that reuse the shipped ids are unaffected.
 *
 * Field values follow the N3 run-time snapshots:
 *   row     layer 4, selected 1, kind 2, props 0x0b=2 marks a value row
 *   option  layer 0, selected -1, kind 1
 * Properties are ascending by id (the native lookup is a binary search);
 * flags 0 marks a resource-id value, flags 1 an integer value.
 *
 * All writable state lives in one ctx object: C code then only ever uses
 * ctx-relative offsets, so the blob needs no R_ARM_THM_MOVW/MOVT fixups (the
 * installer only replays R_ARM_ABS32 self-references).  The hook returns 0, so
 * the stock root object is kept; the only structural change is swapping the
 * target page's kid array for ours (stock rows + our two).
 */
typedef unsigned int u32;
typedef int i32;

#define ZVC_MENU_MAGIC 0x4D454E55u /* "MENU" */
#define ZVC_MENU_VERSION 3u

/* Injection target: page 14 of the first tab (0-based: tab 0, page 13).
 * It ships with 3 rows, so 3 + 2 = 5 fits the 6 painted slots.  The title id
 * is a run-time fingerprint: if the page layout ever shifts, we skip the
 * injection instead of writing rows into an unknown page. */
#define TGT_TAB 0
#define TGT_PAGE 13
#define TGT_TITLE 0x021BB552u

/* ---- resource ids (verified against string_simplifiedchinese.uxc) -------- */
#define RID_TAB 0x0204E0DEu         /* 自定义   slot 222  */
/* 两行标题用私有 resid（字符串表内不存在，运行期由 setText 桩注入文本），
 * 避免改共享词条时把原厂「创意风格」等菜单行一起改掉。 */
#define RID_STYLE 0x0204FFF1u
#define RID_FINE 0x0204FFF2u
/* 第三行：LUT 热加载触发 + 结果文案（私有 resid，setText 桩注入文本）。 */
#define RID_RELOAD 0x0204FFF3u      /* 刷新LUT */
#define RID_OK 0x0204FFF4u          /* 刷新成功 */
#define RID_LATEST 0x0204FFF5u      /* 已是最新 */
#define RID_NOFILE 0x0204FFF6u      /* 未找到LUT包 */
#define RID_BAD 0x0204FFF7u         /* 包错误 */
#define RID_REFUSED 0x0204FFF8u     /* 模块拒绝 */
#define RID_IO 0x0204FFF9u          /* 读包失败 */
#define RID_CLOSE 0x0204FFFAu       /* 关闭 */
#define RID_OFF 0x0204E0C1u         /* 关       slot 193  */
#define RID_ON 0x0204E4BBu          /* 开       slot 1211 */
#define RID_ADJUST 0x0204E082u      /* 调整     slot 130  */
#define RID_CANCEL 0x0204E0AAu      /* 取消     slot 170  */
#define RID_BLANK 0x0204E003u       /* 空字符串            */
#define RID_NONE 0xFFFFFFFFu        /* native tab: "unanswered" */

/* tab icon triple copied from the native 拍摄设置1 tab (present in vu2 .rodata) */
#define ICON_A 0x020CC109u
#define ICON_B 0x020CC115u
#define ICON_C 0x020CC12Bu

/* ---- stock node / property layout --------------------------------------- */
typedef struct ZvcNode ZvcNode;
struct ZvcNode {
    void **vtable;      /* +0x00 shared base-class vtable               */
    ZvcNode **kids;     /* +0x04                                        */
    i32 kid_count;      /* +0x08                                        */
    const void *props;  /* +0x0C -> ZvcProps                            */
    ZvcNode *parent;    /* +0x10                                        */
    u32 layer;          /* +0x14                                        */
    i32 selected;       /* +0x18                                        */
    u32 srnum;          /* +0x1C                                        */
    u32 id;             /* +0x20                                        */
    u32 kind;           /* +0x24                                        */
};

typedef struct {
    u32 id;
    u32 flags;
    u32 value;
} ZvcProp;

typedef struct {
    const ZvcProp *items;
    u32 count;
} ZvcProps;

typedef struct {
    u32 magic;
    u32 version;
    u32 set_root_calls;
    u32 enter_calls;
    u32 last_menu;
    u32 last_node;
    u32 installed;    /* 1 once our rows are attached */
    u32 root_node;
    u32 target_page;
    u32 target_index; /* 1-based index of the first appended row */
    u32 fn_open_view; /* M8.4 运行期填：libObj + 0x140DDC | 1 */
    u32 view_id;      /* ViewCreativeStyle 的视图号；A7C 实测 0x20
                       * （蓝本 ZV-E10 用 0x21，A7C 的 0x21 是 ViewCustomWB） */
    u32 open_calls;   /* 「微调量」被确认（武装面板）的次数 */
    u32 enter_consumed;
    u32 panel_lv_delta; /* 面板 LvState 相对 ctx 的字节偏移；0 = 不门控 */
    u32 fn_patch_rows;  /* 面板 blob 的 lv_patch_rows 运行期地址；0 = 未填 */
    u32 panel_armed_off; /* 面板 LvState.armed 偏移（M8.6，安装器填）；0 = 不门控 */
    u32 stock_page_kids; /* 原厂页 kids 数组指针（M8.6 修复：undo 还原用） */
    u32 stock_kid_count; /* 原厂页 kid_count（M8.6 修复：undo 还原用） */

    ZvcProp row1_items[4];
    ZvcProp row2_items[4];
    ZvcProp opt_off_items[2];
    ZvcProp opt_on_items[2];
    ZvcProp opt_adjust_items[2];
    ZvcProp opt_cancel_items[2];
    ZvcProps row1_props;
    ZvcProps row2_props;
    ZvcProps opt_off_props;
    ZvcProps opt_on_props;
    ZvcProps opt_adjust_props;
    ZvcProps opt_cancel_props;

    ZvcNode row1, row2;
    ZvcNode opt_off, opt_on, opt_adjust, opt_cancel;

    ZvcNode *row1_kids[2];
    ZvcNode *row2_kids[2];
    ZvcNode *page_kids[9];   /* stock rows + ours (+ guard slack) */

    /* ---- append-only：以上 0x23C 偏移不变，以下字段只许追加 ---- */
    u32 fn_reload;           /* 面板 lv_reload_bundle 运行期地址；0 = 未接入 */
    ZvcProp row3_items[4];
    ZvcProps row3_props;
    ZvcNode row3;

    /* row2 兜底子项（R5 回归修复）：row3 占用了原 opt_adjust/opt_cancel，
     * 这里另建两个节点，保证「LUT选择」仍是一行有子项的节点（kid_count>0），
     * 原厂菜单才会派发确认事件到 menu_before_enter。 */
    ZvcProp fbk_adjust_items[2];
    ZvcProp fbk_cancel_items[2];
    ZvcProps fbk_adjust_props;
    ZvcProps fbk_cancel_props;
    ZvcNode fbk_adjust, fbk_cancel;
} ZvcMenuCtx;

/* 部署器按固定偏移写 ctx（menu_install.py）。布局漂移必须在这里编译期拦住。 */
_Static_assert(__builtin_offsetof(ZvcMenuCtx, fn_open_view) == 0x28, "ctx fn_open_view offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, view_id) == 0x2C, "ctx view_id offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, panel_lv_delta) == 0x38, "ctx panel_lv_delta offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, fn_patch_rows) == 0x3C, "ctx fn_patch_rows offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, panel_armed_off) == 0x40, "ctx panel_armed_off offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, stock_page_kids) == 0x44, "ctx stock_page_kids offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, stock_kid_count) == 0x48, "ctx stock_kid_count offset");
/* menu_install.py 的 CTX_PAGE_KIDS_OFF 硬编码了这个值（undo 端算悬空判定用）。 */
_Static_assert(__builtin_offsetof(ZvcMenuCtx, page_kids) == 0x23C, "ctx page_kids offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, fn_reload) == 0x260, "ctx fn_reload offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, row3_items) == 0x264, "ctx row3_items offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, row3_props) == 0x294, "ctx row3_props offset");
_Static_assert(__builtin_offsetof(ZvcMenuCtx, row3) == 0x29C, "ctx row3 offset");

/* Membership designators are needed because nodes point at the arrays and
 * property tables around them.  Every such pointer is an R_ARM_ABS32 site and
 * is fixed up by the installer.  The magic/version initialiser keeps .ctx in
 * the file and marks the context valid. */
__attribute__((section(".ctx"), used))
ZvcMenuCtx payload_ctx = {
    .magic = ZVC_MENU_MAGIC,
    .version = ZVC_MENU_VERSION,
    .view_id = 0x20,

    .row1_items = {
        { 0x00, 0, RID_STYLE },
        { 0x06, 0, RID_BLANK },
        { 0x0B, 1, 2 },          /* value row */
        { 0x0C, 1, 0 },
    },
    .row1_props = { payload_ctx.row1_items, 4 },

    .row2_items = {
        { 0x00, 0, RID_FINE },
        { 0x06, 0, RID_BLANK },
        { 0x0B, 1, 2 },
        { 0x0C, 1, 0 },
    },
    .row2_props = { payload_ctx.row2_items, 4 },

    .opt_off_items = { { 0x00, 0, RID_OFF }, { 0x06, 0, RID_BLANK } },
    .opt_on_items = { { 0x00, 0, RID_ON }, { 0x06, 0, RID_BLANK } },
    .opt_adjust_items = { { 0x00, 0, RID_CLOSE }, { 0x06, 0, RID_BLANK } },
    .opt_cancel_items = { { 0x00, 0, RID_CANCEL }, { 0x06, 0, RID_BLANK } },
    .opt_off_props = { payload_ctx.opt_off_items, 2 },
    .opt_on_props = { payload_ctx.opt_on_items, 2 },
    .opt_adjust_props = { payload_ctx.opt_adjust_items, 2 },
    .opt_cancel_props = { payload_ctx.opt_cancel_items, 2 },

    .row1 = {
        .kids = payload_ctx.row1_kids, .kid_count = 2, .props = &payload_ctx.row1_props,
        .layer = 4, .selected = 1, .srnum = 7, .id = 7, .kind = 2,
    },
    .row2 = {
        .kids = payload_ctx.row2_kids, .kid_count = 2, .props = &payload_ctx.row2_props,
        .layer = 4, .selected = 1, .srnum = 8, .id = 8, .kind = 2,
    },
    .row3_items = {
        { 0x00, 0, RID_RELOAD },
        { 0x06, 0, RID_BLANK },
        { 0x0B, 1, 2 },
        { 0x0C, 1, 0 },
    },
    .row3_props = { payload_ctx.row3_items, 4 },
    .row3 = {
        .kid_count = 2, .props = &payload_ctx.row3_props,
        .layer = 4, .selected = 1, .srnum = 9, .id = 9, .kind = 2,
    },
    .opt_off = {
        .props = &payload_ctx.opt_off_props, .parent = &payload_ctx.row1,
        .layer = 0, .selected = -1, .srnum = 1, .id = 1, .kind = 1,
    },
    .opt_on = {
        .props = &payload_ctx.opt_on_props, .parent = &payload_ctx.row1,
        .layer = 0, .selected = -1, .srnum = 2, .id = 2, .kind = 1,
    },
    .opt_adjust = {
        .props = &payload_ctx.opt_adjust_props,
        .layer = 0, .selected = -1, .srnum = 5, .id = 5, .kind = 1,
    },
    .opt_cancel = {
        .props = &payload_ctx.opt_cancel_props,
        .layer = 0, .selected = -1, .srnum = 6, .id = 6, .kind = 1,
    },

    .row1_kids = { &payload_ctx.opt_off, &payload_ctx.opt_on },
    .row2_kids = { &payload_ctx.fbk_adjust, &payload_ctx.fbk_cancel },

    .fbk_adjust_items = { { 0x00, 0, RID_ADJUST }, { 0x06, 0, RID_BLANK } },
    .fbk_cancel_items = { { 0x00, 0, RID_CANCEL }, { 0x06, 0, RID_BLANK } },
    .fbk_adjust_props = { payload_ctx.fbk_adjust_items, 2 },
    .fbk_cancel_props = { payload_ctx.fbk_cancel_items, 2 },
    .fbk_adjust = {
        .props = &payload_ctx.fbk_adjust_props, .parent = &payload_ctx.row2,
        .layer = 0, .selected = -1, .srnum = 3, .id = 3, .kind = 1,
    },
    .fbk_cancel = {
        .props = &payload_ctx.fbk_cancel_props, .parent = &payload_ctx.row2,
        .layer = 0, .selected = -1, .srnum = 4, .id = 4, .kind = 1,
    },
};

/* The blob lives in a read-only mapping of viewUnified2.  Both the UI and this
 * payload write into the nodes (vtable / parent / kid_count), so each entry
 * makes the blob's page RWX first (ARM EABI mprotect = syscall 125).  The page
 * is derived from the ctx pointer the trampoline passes in, which avoids any
 * absolute-address relocation in the code. */
static void mprotect_rwx(u32 addr, u32 len)
{
    register u32 r0 __asm__("r0") = addr;
    register u32 r1 __asm__("r1") = len;
    register u32 r2 __asm__("r2") = 7u;
    register u32 r7 __asm__("r7") = 125u;
    __asm__ volatile ("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
}

/* 菜单 blob 与面板 blob 在同一个 r-xp 映射里、但不一定同页：除 ctx 页外，
 * 武装面板还要写 LvState.armed，所以按 panel_lv_delta 单独放开面板页。 */
static void cave_rwx(ZvcMenuCtx *ctx)
{
    mprotect_rwx((u32)ctx & 0xFFFFF000u, 0x2000u);
    if (ctx->panel_lv_delta)
        mprotect_rwx(((u32)ctx + ctx->panel_lv_delta) & 0xFFFFF000u, 0x1000u);
}

/* 入口门控（M8.6）：确认自定义「微调量」行时把面板 LvState.armed 置 1，
 * 用户随后进入原厂「创意风格」视图（view_id=0x20）即由面板接管。
 * 注意：这里不动 LvState.active —— 原厂「创意风格」入口与本面板共用同一视图，
 * 只有 armed 置位的那次进入才接管，面板退出时自行清 armed，原厂入口始终干净。
 * 面板未部署（magic 不是 LUT2）、安装器没填偏移（delta/armed_off==0）或
 * patch 函数不在面板 cave 内时保持原厂，返回 -1。 */
static int arm_panel(ZvcMenuCtx *c)
{
    u32 lv;

    if (!c->panel_lv_delta || !c->panel_armed_off) return -1;
    lv = (u32)c + c->panel_lv_delta;
    if (*(volatile u32 *)lv != 0x4C555432u) return -1; /* LvState.magic == "LUT2" */
    /* armed 偏移必须在 LvState 合理范围内（防止安装器错填成野指针写）。 */
    if (c->panel_armed_off >= 0x4000u) return -1;
    /* lv_patch_rows 必须落在面板 blob 内：菜单/面板两个 blob 版本错配时
     * 这里指向野地址，宁可不武装也不能跳过去。 */
    if (!c->fn_patch_rows || c->fn_patch_rows < lv + 0x100u ||
        c->fn_patch_rows >= lv + 0x2EE0u)
        return -1;
    *(volatile u32 *)(lv + c->panel_armed_off) = 1u;   /* LvState.armed */
    return 0;
}

static void set_vtables(ZvcMenuCtx *c, void **vt)
{
    c->row1.vtable = vt;
    c->row2.vtable = vt;
    c->row3.vtable = vt;
    c->opt_off.vtable = vt;
    c->opt_on.vtable = vt;
    c->opt_adjust.vtable = vt;
    c->opt_cancel.vtable = vt;
    c->fbk_adjust.vtable = vt;
    c->fbk_cancel.vtable = vt;
}

/* Title resource id of a page, taken from property id 0. */
static u32 prop_title(const ZvcProps *p)
{
    if (!p || !p->items || !p->count) return 0;
    if (p->items[0].id != 0) return 0;
    return p->items[0].value;
}

/* Append our two rows to the sparse target page.  Idempotent: the guard
 * below also covers a page rebuild that re-installs the same page object. */
static void install_rows(ZvcMenuCtx *c, ZvcNode *root)
{
    ZvcNode *tab, *page;
    i32 n, i;

    if (root->kid_count <= TGT_TAB || !root->kids) return;
    tab = root->kids[TGT_TAB];
    if (!tab || tab->kid_count <= TGT_PAGE || !tab->kids) return;
    page = tab->kids[TGT_PAGE];
    if (!page || !page->props) return;

    if (page->kids == c->page_kids) {
        c->installed = 1;
        return;
    }
    n = page->kid_count;
    /* The page must still be the sparse one we measured (title) and must have
     * at most 4 rows, so ours fit into the 6 painted slots.  Anything else is
     * left untouched so a layout change degrades to "no extra rows". */
    /* 原厂 3 行 + 我们 2 行（「LUT包」行暂不挂）= 5 个绘制槽；
     * n 超过 3 就放弃，避免越界。 */
    if (n < 0 || n > 3 || !page->kids) return;
    if (prop_title(page->props) != TGT_TITLE) return;

    /* M8.6 修复：先记下原厂 kids 指针与行数。undo 时必须先把它写回 page，
     * 再清 cave；否则 page->kids 悬空指向被清零的 page_kids[]，按 MENU
     * 渲染第 13 页会解引用 NULL 而重启（2026-11-30 事故根因）。 */
    c->stock_page_kids = (u32)page->kids;
    c->stock_kid_count = (u32)n;

    for (i = 0; i < n; i++) c->page_kids[i] = page->kids[i];

    /* 临时停用：首行「LUT包」无功能，不再挂到页面上（节点与子项仍保留）。
     * 恢复时取消下面注释，并把 row2/row3 的序号与 kid_count 改回 +3。 */
    /* c->row1.parent = page;
    c->row1.srnum = (u32)n + 1;
    c->row1.id = (u32)n + 1; */
    c->row2.parent = page;
    c->row2.srnum = (u32)n + 1;
    c->row2.id = (u32)n + 1;
    c->row3.parent = page;
    c->row3.srnum = (u32)n + 2;
    c->row3.id = (u32)n + 2;
    c->row3.kids = &c->page_kids[6];
    c->page_kids[6] = &c->opt_adjust;
    c->page_kids[7] = &c->opt_cancel;
    c->opt_adjust.parent = &c->row3;
    c->opt_cancel.parent = &c->row3;

    /* c->page_kids[n] = &c->row1; */
    c->page_kids[n] = &c->row2;
    c->page_kids[n + 1] = &c->row3;

    page->kids = c->page_kids;
    page->kid_count = n + 2;

    c->installed = 1;
    c->target_page = (u32)page;
    c->target_index = (u32)n + 1;
}

/* Trampoline contract: r0 = menu, r1 = stock root node, r2 = &payload_ctx.
 * Return 0 to keep the stock root, or a replacement node address. */
u32 menu_before_set_root(u32 menu, u32 root, ZvcMenuCtx *ctx)
{
    ZvcNode *node;

    if (!ctx || ctx->magic != ZVC_MENU_MAGIC) return 0;
    cave_rwx(ctx);
    ctx->set_root_calls++;
    ctx->last_menu = menu;
    ctx->last_node = root;
    if (!root) return 0;

    node = (ZvcNode *)root;
    if (!node->vtable || node->kid_count < 1) return 0;
    ctx->root_node = root;
    set_vtables(ctx, node->vtable);
    install_rows(ctx, node);
    return 0;
}

/* 「刷新LUT」确认：调用面板引擎并把返回值映射成弹层标题 resid
 * （docs/archive/60-M8M10-热加载与刷新/26-LUT热加载-菜单刷新与结果弹层-方案与验收.md §6.4）。
 * fn_reload 未接入时保持「LUT刷新」标题，无副作用。 */
/* 私有 rid 连续：RELOAD+1 刷新成功、+2 已是最新、+3 未找到、（-2/-3/-4 共
 * 用）+4 包错误、+5 模块拒绝、+6 读包失败。用算术映射而非查表：数组下标会
 * 让编译器生成指向 .rodata 的 movw/movt 绝对地址，而安装器只回放 ABS32。 */
static u32 reload_rid(ZvcMenuCtx *c)
{
    int rc;

    if (!c->fn_reload)
        return RID_RELOAD;
    rc = ((int (*)(void))c->fn_reload)();
    /* 0 成功 / 1 已是最新（见 docs/archive/60-M8M10-热加载与刷新/
     * 26-LUT热加载-菜单刷新与结果弹层-方案与验收.md §8 返回码表）。 */
    if (rc >= 0 && rc <= 1)
        return RID_RELOAD + 1u + (u32)rc;
    if (rc < 0 && rc >= -6) {
        u32 d;
        if (rc == -1)
            d = 3;                       /* 未找到包 */
        else if (rc <= -5)
            d = (u32)(-rc);              /* -5 模块拒绝 / -6 读写 IO */
        else
            d = 4;                       /* -2/-3/-4 包错误 */
        return RID_RELOAD + d;
    }
    return RID_BAD;
}

/* Trampoline contract: r0 = menu, r1 = leaf node, r2 = &payload_ctx.
 * Return < 0 to fall through to the stock handler, >= 0 when consumed.
 *
 * 一步模型（对齐蓝本 lv_before_enter）：确认自定义「微调量」行（row2, layer 4）
 * 时武装面板 armed=1，随后直接请求原生 ViewCreativeStyle（ctx->view_id），
 * 返回 0 消费本次确认；trampoline 见 >=0 即 bx lr 直接返回。
 * 运行期指针未填（或面板 blob 不在位）时退回原厂弹层，即旧的两步路径。 */
int menu_before_enter(u32 menu, u32 leaf, ZvcMenuCtx *ctx)
{
    ZvcNode *node;

    if (!ctx || ctx->magic != ZVC_MENU_MAGIC) return -1;
    cave_rwx(ctx);
    ctx->enter_calls++;
    ctx->last_menu = menu;
    ctx->last_node = leaf;
    if (!leaf) return -1;

    node = (ZvcNode *)leaf;
    /* 第三行「LUT刷新」：同步执行热加载，改写本行标题为结果，返回 -1 放行
     * 原厂二级弹层（标题同源，选项为「关闭」「取消」）。 */
    if (node->props == &ctx->row3_props && node->layer == 4) {
        ctx->row3_items[0].value = reload_rid(ctx);
        return -1;
    }
    /* 第三行的结果文案由弹层标题显示；setText 桩在显示结果时已把
     * row3_items[0].value 复位为「LUT刷新」。这里再兜底一次，避免任何
     * 漏网路径让第三行标题停留在上一次结果上。 */
    if (ctx->row3_items[0].value != RID_RELOAD)
        ctx->row3_items[0].value = RID_RELOAD;
    if (node->props != &ctx->row2_props || node->layer != 4) return -1;

    if (arm_panel(ctx) != 0)
        return -1;                       /* 面板未就位：保留原厂弹层 */
    ctx->open_calls++;

    if (!ctx->fn_open_view)
        return -1;                       /* 指针未填：退回两步武装 */

    /* pre-open 改写 19 行行表在 A7C 上一律崩机（只改名、只清结构、以及
     * 蓝本式「清结构 + 写名」组合三种都已实测），蓝本路线在 A7C 上不可行，
     * 已放弃。这里只武装面板并直接请求原生 ViewCreativeStyle；行文本改由
     * 视图构造完成之后处理。 */
    ((void (*)(int, int))ctx->fn_open_view)((int)ctx->view_id, 0);
    ctx->enter_consumed++;
    return 0;                            /* 消费本次确认，不再开原厂弹层 */
}
