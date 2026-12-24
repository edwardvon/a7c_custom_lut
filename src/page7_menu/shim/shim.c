/* page7 shim: append a pseudo 7th tab to the stock menu tab row.
 *
 * Runs inside viewUnified2.so's process (im.elf) from the P1 sharded holes
 * (see build.py).  Freestanding: no libc, no GOT/PLT, fixed VA.
 *
 * Five hooks: set_root, row_draw, setText, CautionConfig delayed commit and
 * enter.  Every trampoline (shim_hook.S) replays the stock window verbatim, so
 * menu semantics outside the pseudo tab are unchanged.
 *
 * 该 shim 只做原厂菜单适配：入口文案/token 由核心 zvc_ui_page7_entries 提供，
 * 每次 set_root 都重查以支持 SD 热插拔，最多渲染 PAGE7_ROWS=3 行动态入口
 * （无模块时核心返回一行 armed=0 的提示）。按 OK 时把核心返回的 token 写入
 * LvState.armed 并调 openView(0x20,0)，后续路由与返回由核心处理；armed=0 的
 * 提示行直接消费确认。
 */
typedef struct Page7Node {
    void **vtable;          /* +0x00 */
    void **children;        /* +0x04 */
    int child_count;        /* +0x08 */
    void *props;            /* +0x0c */
    void *parent;           /* +0x10 */
    unsigned int layer_depth; /* +0x14 */
    int selected_idx;       /* +0x18 */
    unsigned int s1c;       /* +0x1c */
    unsigned int s20;       /* +0x20 */
    unsigned int s24;       /* +0x24 */
} Page7Node;

#define PAGE7_VTAB_LEN 72
#define PAGE7_LAYER_DEPTH 2u
#define PAGE7_LABEL_RESID 7u

/* CmnViewSettingProperties is {const Item *items; int count;} and each item is
 * 12 bytes {int id; int pad; unsigned value}; the stock accessors read the
 * value from item+8.  The stock row template (page 6, first row) is copied
 * verbatim so the pseudo row keeps every native property, then id 0 (the text
 * resid) is swapped for a private resid that page7_settext_override resolves. */
typedef struct P7Prop {
    int id;
    int pad;
    unsigned int value;
} P7Prop;

typedef struct P7Props {
    const P7Prop *items;
    int count;
} P7Props;

/* 私有 resid：只有伪页签的节点会用，page7_settext_override 无条件解析。 */
#define P7_RESID_TITLE 0x0204FFF1u      /* "扩展模块"：页签/页面标题、行标题兜底 */
#define P7_RESID_TAB_ICON 0x0205CB1Bu   /* 页签图标：image_cmn_43 四宫格（105x66） */
#define P7_RESID_ROW0 0x0204FFF2u       /* 第 0 行动态文案 */
#define P7_RESID_ROW1 0x0204FFF3u       /* 第 1 行动态文案 */
#define P7_RESID_ADJUST 0x0204FFF4u     /* "调整"（弹层兜底项） */
#define P7_RESID_CLOSE 0x0204FFF5u      /* "关闭" */
#define P7_RESID_CANCEL 0x0204FFF6u     /* "取消" */
#define P7_RESID_ROW2 0x0204FFF7u       /* 第 2 行动态文案（专用 resid，避免中间态） */
#define P7_RESID_BLANK 0x0204E003u
#define P7_SETTEXT_DIRECT 0x064EF56Eu
#define P7_ROW0_WIDGET_OFF 0x9350u
#define P7_ROW_STRIDE 0x1118u
#define P7_TITLE_LABEL_OFF 0x5470u
#define P7_ROW_LABEL_OFF 0x7C8u
#define P7_ROW_VALUE_OFF 0xB60u
/* 当前最多 3 行动态入口（rd 容量优化后仍保持 PAGE7_ROWS=3；扩行需先评估
 * 节点/属性表预算），每行两个子项：
 * 有子项的行才会收到原厂确认派发（notes/03 §二）。 */
#define PAGE7_ROWS 3
#define PAGE7_OPTS 2
/* 只读常量（文案与属性表）放进 rc 代码洞：rd 只剩可写数据，省下的空间留给
 * 第二行节点。固定 VA 的 ET_EXEC 里这些常量直接以绝对地址引用。 */
#define P7_RODATA __attribute__((section(".rcdata"), used))
/* 这三个函数单独成节，好让它们在 rc 洞里落脚：内联进 on_enter 会把 ra 撑爆
 * （ra 只放 on_enter 与节点取值器）。 */
#define P7_NOINLINE __attribute__((noinline))

/* 诊断开关：默认 0（发布），只保留 fatal 一行故障日志；置 1 恢复逐事件
 * trace/ucontext 取证（占用更多代码与 rd .bss）。 */
#ifndef PAGE7_DIAG
#define PAGE7_DIAG 0
#endif

/* Tab-row widget arrays inside the menu view object: array A (icons) at
 * view+0xb9c, array B (labels) at view+0x1a7c, stride 0x220.  Stock builds and
 * lays out only as many slots as the tab count, so with six stock tabs the
 * seventh widget slot is never constructed.  The tab-row refresher 0x16d2a250
 * then dereferences [slot] and calls [vptr+0x108] for every slot with no null
 * check, which faults the moment we raise the tab count to seven. */
#define PAGE7_SLOT_STRIDE 0x220u
#define PAGE7_A_OFF 0xb9cu
#define PAGE7_B_OFF 0x1a7cu
#define PAGE7_RECT1_VA 0x16F29430u
#define PAGE7_RECT2_VA 0x16F294B0u
#define PAGE7_LAYOUT_VA 0x16D28AC6u
/* Tab-count -> separator background image table (index = tab count; index 7
 * defaults to the generic frame whose dividers are spaced for another layout).
 * Point index 7 at the stock 6-tab frame (same 7-slot geometry) so the divider
 * lines line up with our seven tab widgets. */
#define PAGE7_TAB_BG_SLOT7_VA 0x16F291C0u
#define PAGE7_TAB_BG_WRONG 0x0205CB44u
#define PAGE7_TAB_BG_6TAB 0x020CC146u

/* T4: replace row 0's label with fixed text on the pseudo page only.  The view
 * keeps the root tab-row node pointer at +0x18400+0x2ac; row widgets start at
 * view+0x9350 with stride 0x1118, and each row widget embeds its GEN_Label at
 * +0x7c8.  GEN_Label::setTextDirect is an external import; call the in-library
 * Thumb entry (0x064ef56e | 1).  The .plt veneer at 0x166ab1f0 is ARM code and
 * must not be given the Thumb bit. */
#define PAGE7_VIEW_ROOT_OFF 0x186ACu
#define PAGE7_ROW_LABEL_OFF 0x7c8u
/* Row 0's inline GEN_Label.  Row widgets start at view+0x9350 (stride 0x1118)
 * and embed their name label at +0x7c8, so row 0's label is view+0x9b18. */
#define PAGE7_ROW0_LABEL_OFF 0x9B18u

/* Function pointers stored in the node vtable must carry the Thumb bit. */
#define PAGE7_FN(f) ((void *)(((unsigned int)(f)) | 1u))

int page7_node_ret0(void);
int page7_node_ret1(void);
int page7_node_child_count(Page7Node *n, int *out);
int page7_node_child(Page7Node *n, int idx1, void **out);
int page7_node_cur_child(Page7Node *n, void **out);
int page7_node_cur_idx(Page7Node *n, int *out);
int page7_node_int_prop(Page7Node *n, int prop, int *out);
int page7_node_resid_prop(Page7Node *n, int prop, unsigned int *out);
int page7_node_is_disabled(Page7Node *n, unsigned char *out);
int page7_root_cur_child(Page7Node *n, void **out);
int page7_cur_child(Page7Node *n, void **out);

static void *g_vtable[PAGE7_VTAB_LEN];
static Page7Node g_tab;
static Page7Node g_page;
static Page7Node g_row[PAGE7_ROWS];
static Page7Node g_opt[PAGE7_ROWS * PAGE7_OPTS];
static void *g_root_children[7];
static void *g_tab_children[1];
static void *g_page_children[PAGE7_ROWS];
static void *g_row_children[PAGE7_ROWS][PAGE7_OPTS];
static Page7Node *g_orig_tab5;
static Page7Node *g_root;
static void **g_stock_vtable;
/* 核心 page7 入口表快照（模块成功加载后由 zvc_ui_page7_entries 给出）：
 * 最多 PAGE7_ROWS 行；无模块时核心返回一行 armed=0 的提示（g_row_n == 1）；
 * g_row_n == 0 仅表示核心入口表未接入，不挂伪页签。 */
typedef struct ZvcPage7Item {
    const char *label;
    unsigned int armed;
} ZvcPage7Item;
static const char *g_row_label[PAGE7_ROWS];
static unsigned int g_row_armed[PAGE7_ROWS];
static unsigned int g_row_n;

/* G2：运行期地址表。安装器（G5 的 zvc_boot inject_ui 或 deploy）在 set_root
 * 之前把地址填进来；全 0 = 面板/page7 入口未接入，不挂伪页签。
 * magic 由构建期写入，安装器只改地址字段。 */
typedef struct P7Cfg {
    unsigned int magic;            /* P7_CFG_MAGIC（历史值 "LUT7"，保持稳定） */
    unsigned int fn_open_view;     /* libObj+0x140DDC|1：openView(0x20,0) */
    unsigned int panel_state_va;   /* 通用路由状态运行期地址，0 = 未部署 */
    unsigned int panel_armed_off;  /* 路由状态 armed 字段偏移（固定 0） */
    unsigned int fn_page7_entries; /* 核心 page7 入口表查询函数 */
} P7Cfg;
#define P7_CFG_MAGIC 0x4C555437u
/* volatile：表由安装器在运行期填写，编译器不得把这里的零初值折进调用点
 * （否则 fn_open_view/fn_page7_entries 会被当成常量 0 直接优化掉）。 */
static volatile P7Cfg g_cfg __attribute__((used)) = {P7_CFG_MAGIC, 0, 0, 0, 0};

P7_RODATA static const char g_text_title[] = "扩展模块";
P7_RODATA static const char g_text_adjust[] = "调整";
P7_RODATA static const char g_text_close[] = "关闭";
P7_RODATA static const char g_text_cancel[] = "取消";
P7_RODATA static const char g_text_blank[] = "";
P7_RODATA static const char g_path_log[] = "/tmp/page7.log";
#if PAGE7_DIAG
P7_RODATA static const char g_path_uptime[] = "/proc/uptime";
#endif

/* 页面/子项的属性表是常量，不必占 rd。子项文案顺序：0 调整 / 1 关闭 / 2 取消。 */
P7_RODATA static const P7Prop k_page_items[2] = {
    {0, 0, P7_RESID_TITLE},
    {6, 0, P7_RESID_BLANK},
};
P7_RODATA static const P7Props k_page_props = {k_page_items, 2};
P7_RODATA static const P7Prop k_opt_items[3][2] = {
    {{0, 0, P7_RESID_ADJUST}, {6, 0, P7_RESID_BLANK}},
    {{0, 0, P7_RESID_CLOSE}, {6, 0, P7_RESID_BLANK}},
    {{0, 0, P7_RESID_CANCEL}, {6, 0, P7_RESID_BLANK}},
};
P7_RODATA static const P7Props k_opt_props[3] = {
    {k_opt_items[0], 2}, {k_opt_items[1], 2}, {k_opt_items[2], 2},
};
P7_RODATA static const unsigned char k_row_opt[PAGE7_ROWS][PAGE7_OPTS] = {
    {0, 2},   /* 兜底弹层：调整 / 取消 */
    {1, 2},   /* 兜底弹层：关闭 / 取消 */
    {0, 2},   /* 兜底弹层：调整 / 取消 */
};
/* 各行都是自建值行：OK 走 hook5 → page7_on_enter，把核心给的 token 写入
 * 通用路由状态 armed 再调 fn_open_view(0x20,0)，然后消费本次确认。行文案由核心入口
 * 表动态提供，每行使用独立 resid，避免第三行先命中前一行标签造成中间态。
 * 三行属性表放 .rcdata（rc 洞）：rd 只留可写数据，且这些表只读。 */
#define P7_ROW_ITEMS(resid) \
    { {0, 0, resid}, {6, 0, P7_RESID_BLANK}, {0x0B, 1, 2}, {0x0C, 1, 0} }
P7_RODATA static const P7Prop k_row0_items[4] = P7_ROW_ITEMS(P7_RESID_ROW0);
P7_RODATA static const P7Props k_row0_props = {k_row0_items, 4};
P7_RODATA static const P7Prop k_row1_items[4] = P7_ROW_ITEMS(P7_RESID_ROW1);
P7_RODATA static const P7Props k_row1_props = {k_row1_items, 4};
P7_RODATA static const P7Prop k_row2_items[4] = P7_ROW_ITEMS(P7_RESID_ROW2);
P7_RODATA static const P7Props k_row2_props = {k_row2_items, 4};
P7_RODATA static const P7Props *const k_row_props[PAGE7_ROWS] = {
    &k_row0_props, &k_row1_props, &k_row2_props,
};
static int g_bound;
/* 根节点 sel 自愈：CautionConfig 重建根子项列表（0x17D90C6A，parent==0）会把
 * selected_idx 清成 -1，原厂随后的恢复写入（value<7）被 page7_cc_skip 当成回弹
 * 拦掉，sel 就永久停在 -1 —— 页面空白、7→1 切不动（2026-12-13 干净启动复现）。
 * 这里记住最后一次合法页签，看到 -1 就当场写回。 */
static int g_recover_idx = 1;
static int (*g_stock_cur_child)(Page7Node *n, void **out);

/* ---- raw-syscall fault/diagnostic log (no libc) ---- */
extern int p7_sys(int n, unsigned int a, unsigned int b, unsigned int c,
                  unsigned int d);

static int g_log_fd;

#if PAGE7_DIAG
/* Hot-path log budgets are deliberately tiny.  Every line is a write to the
 * vfat-backed /tmp log, and the row-draw / count-chain calls happen at frame
 * rate.  Earlier builds kept these at 40..160 with O_SYNC, which stalled the
 * render/input thread long enough to starve input (keys dead) or trip the
 * watchdog (instant reboot on MENU).  Drain them in the first frame or two,
 * then stay silent; structural events (E/R/N/S/L/G/K/P/W) carry the session. */
static int g_clog_left = 6;
static int g_wlog_left = 40;
static int g_qlog_left = 6;
static int g_last_sel = -1;
static int g_hlog_left = 20;
static int g_elog_left = 20;
static int g_ylog_left = 40;
static int g_e2log_left = 24;   /* G2 probe: caller LR of those 14/15 reads */
static int g_nlog_left = 24;    /* G2 probe: vtable[23] 包装层是否真的被调用 */
#endif

static void p7_write(const char *p, int n)
{
    if (g_log_fd <= 0)
        return;
    p7_sys(4, (unsigned int)g_log_fd, (unsigned int)p, (unsigned int)n, 0);
}

static void p7_raw(char c)
{
    p7_write(&c, 1);
}

static void p7_hexv(unsigned int v)
{
    char b[8];
    int i;
    for (i = 0; i < 8; i++) {
        unsigned int d = (v >> (28 - 4 * i)) & 0xfu;
        b[i] = (char)(d < 10u ? '0' + d : 'a' + d - 10u);
    }
    p7_write(b, 8);
}

static void p7_tag(char c)
{
    p7_raw(c);
    p7_raw(' ');
}

static void p7_nl(void)
{
    p7_raw('\n');
}

static void p7_open(void)
{
    int fd;
    if (g_log_fd != 0)
        return;
    /* O_WRONLY|O_CREAT|O_TRUNC = 0x241.  Deliberately NO O_SYNC: the row-draw
     * and count-chain hooks log at frame rate, and forcing a vfat flush on every
     * line starved the render/input thread (keys dead) and tripped the watchdog
     * (instant reboot on MENU, log lost to the abrupt reset).  Durability is
     * provided by p7_sync() at the low-frequency structural points instead. */
    fd = p7_sys(5, (unsigned int)g_path_log, 0x241u, 0644u, 0);
    g_log_fd = fd > 0 ? fd : -1;
}

/* Flush the log once, at a low-frequency boundary (menu open / OK dispatch), so
 * the structural lines survive an abrupt reset without paying a per-frame fsync
 * on the rendering path. */
static void p7_sync(void)
{
    if (g_log_fd > 0)
        p7_sys(118, (unsigned int)g_log_fd, 0u, 0u, 0u);   /* fsync */
}

#if PAGE7_DIAG
/* Kernel uptime in whole seconds.  Tells us whether set_root ran at boot or at
 * the MENU press (the two are minutes apart). */
static unsigned int p7_uptime(void)
{
    char b[24];
    int fd, n, i;
    unsigned int v = 0;

    fd = p7_sys(5, (unsigned int)g_path_uptime, 0u, 0u, 0);
    if (fd <= 0)
        return 0;
    n = p7_sys(3, (unsigned int)fd, (unsigned int)b, 16u, 0);
    p7_sys(6, (unsigned int)fd, 0u, 0u, 0);
    if (n <= 0)
        return 0;
    for (i = 0; i < n && b[i] >= '0' && b[i] <= '9'; i++)
        v = v * 10u + (unsigned int)(b[i] - '0');
    return v;
}
#endif

/* ---- fatal-signal forensics ---- */
/* ARM kernel struct sigaction: handler, flags, restorer, 8-byte mask. */
struct p7_sigaction {
    void *handler;
    unsigned int flags;
    void *restorer;
    unsigned int mask[2];
};

static struct p7_sigaction g_sa;
static int g_fault_armed;

extern void p7_sigreturn(void);

#if PAGE7_DIAG
static void p7_words(const unsigned int *w, int from, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        p7_hexv(w[from + i]);
        p7_raw(i + 1 == count ? '\n' : ' ');
    }
}
#endif

/* SA_SIGINFO handler.  Then exit_group so the camera reboots deterministically
 * instead of looping.  Release builds keep a single-line fault record; the
 * full ucontext dump is compiled in only with PAGE7_DIAG=1 (Header layouts
 * differ by one word between kernel/glibc definitions, so the dump is matched
 * offline). */
static void page7_fatal(int sig, void *si, void *uc)
{
#if PAGE7_DIAG
    const unsigned int *w = (const unsigned int *)uc;

    p7_tag('F');
    p7_hexv((unsigned int)sig);
    p7_raw(' ');
    p7_hexv(p7_uptime());
    p7_raw(' ');
    p7_hexv(si != 0 ? ((const unsigned int *)si)[2] : 0u);  /* si_code */
    p7_raw(' ');
    p7_hexv(si != 0 ? ((const unsigned int *)si)[3] : 0u);  /* si_addr */
    p7_nl();
    if (w != 0) {
        p7_tag('U');
        p7_words(w, 0, 16);
        p7_tag('V');
        p7_words(w, 16, 16);
        {
            /* w[21] = r13(sp) in the ARM sigcontext word layout: dump 128 words
             * from sp so return addresses into libc/native frames can be matched
             * offline (fp is unreliable in -fomit-frame-pointer builds). */
            unsigned int spv = w[21];
            if (spv >= 0x00010000u && spv < 0x80000000u && (spv & 3u) == 0u) {
                const unsigned int *sp = (const unsigned int *)(unsigned long)spv;
                int i;
                for (i = 0; i < 8; i++) {
                    p7_tag('S');
                    p7_hexv((unsigned int)(unsigned long)(sp + i * 16));
                    p7_raw(' ');
                    p7_words(sp + i * 16, 0, 16);
                }
            }
        }
    }
#else
    (void)uc;
    p7_open();
    p7_tag('F');
    p7_hexv((unsigned int)sig);
    p7_raw(' ');
    p7_hexv(si != 0 ? ((const unsigned int *)si)[2] : 0u);  /* si_code */
    p7_raw(' ');
    p7_hexv(si != 0 ? ((const unsigned int *)si)[3] : 0u);  /* si_addr */
    p7_nl();
#endif
    p7_sync();
    p7_sys(248, 1u, 0u, 0u, 0u);  /* exit_group(1) */
    for (;;)
        ;
}

static void page7_install_fault_logger(void)
{
    if (g_fault_armed)
        return;
    g_fault_armed = 1;
    g_sa.handler = PAGE7_FN(page7_fatal);
    g_sa.flags = 4u | 0x04000000u;   /* SA_SIGINFO | SA_RESTORER */
    g_sa.restorer = PAGE7_FN(p7_sigreturn);
    g_sa.mask[0] = 0;
    g_sa.mask[1] = 0;
    p7_sys(67, 4u, (unsigned int)&g_sa, 0u, 8u);   /* SIGILL */
    p7_sys(67, 6u, (unsigned int)&g_sa, 0u, 8u);   /* SIGABRT */
    p7_sys(67, 7u, (unsigned int)&g_sa, 0u, 8u);   /* SIGBUS */
    p7_sys(67, 8u, (unsigned int)&g_sa, 0u, 8u);   /* SIGFPE */
    p7_sys(67, 11u, (unsigned int)&g_sa, 0u, 8u);  /* SIGSEGV */
#if PAGE7_DIAG
    p7_tag('Z');
    p7_nl();
#endif
}

static unsigned int p7_rd(unsigned int addr)
{
    return *(volatile unsigned int *)addr;
}

static void p7_copy(unsigned int dst, unsigned int src, unsigned int n)
{
    volatile unsigned char *d = (volatile unsigned char *)dst;
    volatile const unsigned char *s = (volatile const unsigned char *)src;
    while (n--)
        *d++ = *s++;
}

/* Post-setValue row hook (page7_hook_row_draw in shim_hook.S).  The trampoline
 * first lets the stock setValue run, then calls this with the live registers.
 * Only the main page's row 0 widget is touched: the popup reuses the same
 * renderer, so matching the widget address keeps popup rows stock.  Titles and
 * values are written with setTextDirect, which is exactly what the stock
 * renderer does; writing after setValue means our text is the final state. */
static void p7_set_text(unsigned int label, const char *text)
{
    ((void (*)(unsigned int, const char *))(P7_SETTEXT_DIRECT | 1u))(label, text);
}

void page7_on_row_draw(unsigned int view, int row, unsigned int row_widget)
{
    Page7Node *root;
    const char *label;

    if (row < 0 || view < 0x00100000u || row_widget < 0x00100000u)
        return;
    /* Row widgets start at view+0x9350 with stride 0x1118 (notes/03 §二). */
    if (row_widget != view + P7_ROW0_WIDGET_OFF +
                           (unsigned int)row * P7_ROW_STRIDE)
        return;
    root = (Page7Node *)p7_rd(view + PAGE7_VIEW_ROOT_OFF);
    if (!g_bound || root != g_root || root->children == 0)
        return;
    /* 只在伪页签这一页改文案：row0/row1 的控件被六页原厂页面共用。 */
    if (root->children[6] != &g_tab || root->selected_idx < 7)
        return;
    if (row >= PAGE7_ROWS)
        return;
    if ((unsigned int)row < g_row_n && g_row_label[row] != 0)
        label = g_row_label[row];
    else
        label = g_text_blank;
    p7_set_text(row_widget + P7_ROW_VALUE_OFF, g_text_blank);
    p7_set_text(view + P7_TITLE_LABEL_OFF, g_text_title);
    p7_set_text(row_widget + P7_ROW_LABEL_OFF, label);
}

/* Called from page7_hook_settext (shim_hook.S), i.e. from *inside*
 * GEN_Label::setText, whenever the stock renderer wants to set a label's
 * resid.  Returning non-null makes the trampoline tail-call setTextDirect with
 * our text in place of the stock resid; returning null lets stock run.
 *
 * The private resids belong to the pseudo page only, so they can be mapped
 * unconditionally: this covers the page title, the popup title and the two
 * popup option rows.  The row's own label/value are written by the row-draw
 * hook after stock setValue, which is already gated on the pseudo page being
 * selected.  Do NOT match label addresses here: the title label (view+0x5470)
 * and row 0's label (view+0x9b18) are shared by every stock page, so an
 * unconditional address match rewrote all six stock tabs. */
const char *page7_settext_override(unsigned int label, unsigned int resid)
{
    (void)label;
    if (resid == P7_RESID_TITLE)
        return g_text_title;
    if (resid == P7_RESID_ROW0)
        return g_row_label[0] ? g_row_label[0] : g_text_blank;
    if (resid == P7_RESID_ROW1)
        return g_row_label[1] ? g_row_label[1] : g_text_blank;
    if (resid == P7_RESID_ROW2)
        return g_row_label[2] ? g_row_label[2] : g_text_blank;
    if (resid == P7_RESID_ADJUST)
        return g_text_adjust;
    if (resid == P7_RESID_CLOSE)
        return g_text_close;
    if (resid == P7_RESID_CANCEL)
        return g_text_cancel;
    if (resid == P7_RESID_BLANK)
        return g_text_blank;
    return 0;
}

/* ---- G2：把两行的行为接到面板与刷新件上 ---- */

/* 按下动态入口这一刻：先写核心分配的 page7 token 到 LvState.armed，再用原厂
 * viewManagerIf::openView(0x20,0) 打开 view 0x20；核心据此分发 PAGE/VIEW 入口。
 * mprotect 返回非 0 = 面板页不存在（未部署），此时不得裸写。
 * 返回 0 = 已打开；-1 = 未接入，调用方放行原厂弹层。 */
static P7_NOINLINE int p7_open_panel(unsigned int armed)
{
    unsigned int cell;

    if (g_cfg.magic != P7_CFG_MAGIC || g_cfg.fn_open_view < 0x00100000u ||
        g_cfg.panel_state_va < 0x00100000u)
        return -1;
    cell = g_cfg.panel_state_va + g_cfg.panel_armed_off;
    if (p7_sys(125, cell & ~0xFFFu, 0x1000u, 7u, 0u) != 0)
        return -1;
    *(volatile unsigned int *)cell = armed;
    ((void (*)(int, int))g_cfg.fn_open_view)(0x20, 0);
    return 0;
}

/* 面板退出后重开菜单的回页签请求：lut_view 在 lv_on_exit 清理完后把 armed
 * 写成 3 再调 openView(0xB4,0)。set_root 在菜单根上看到 3 就清零并把页签钉
 * 到 7（只消费一次；0x10+ token 与 armed=2 是面板会话，3 只是传递页签的瞬态标记）。 */
#define P7_LV_REOPEN_TAB7 3u
static P7_NOINLINE int p7_claim_reopen_tab7(void)
{
    volatile unsigned int *cell;

    if (g_cfg.magic != P7_CFG_MAGIC || g_cfg.panel_state_va < 0x00100000u)
        return 0;
    cell = (volatile unsigned int *)(g_cfg.panel_state_va + g_cfg.panel_armed_off);
    if (*cell != P7_LV_REOPEN_TAB7)
        return 0;
    *cell = 0u;
    return 1;
}

/* Enter (OK) dispatch, called from page7_hook_enter before the stock function.
 * Returns 1 = consumed (stock handler must not run), 0 = let stock run.
 * 动态行均消费：把核心 token 写入通用路由状态 armed 并 openView(0x20,0)，不再弹
 * 原厂二级弹层。我们的页签、页面与选项节点也一律消费。 */
int page7_on_enter(unsigned int view, unsigned int node)
{
    Page7Node *n = (Page7Node *)node;

#if PAGE7_DIAG
    if (g_elog_left > 0) {
        g_elog_left--;
        p7_open();
        p7_tag('N');
        p7_hexv(view);
        p7_raw(' ');
        p7_hexv(node);
        p7_raw(' ');
        p7_hexv(node >= 0x00100000u ? (unsigned int)n->layer_depth : 0u);
        p7_raw(' ');
        p7_hexv(node >= 0x00100000u ? (unsigned int)n->child_count : 0u);
        p7_raw(' ');
        p7_hexv(p7_uptime());
        p7_nl();
    }
    p7_sync();
#else
    (void)view;
#endif
    if (node < 0x00100000u)
        return 0;
    if (n == &g_tab || n == &g_page)
        return 1;
    if (n >= &g_opt[0] && n < &g_opt[PAGE7_ROWS * PAGE7_OPTS])
        return 1;
    if (n >= &g_row[0] && n < &g_row[PAGE7_ROWS]) {
        unsigned int i = (unsigned int)(n - &g_row[0]);
        if (i >= g_row_n)
            return 0;
        if (g_row_armed[i] == 0u)
            return 1;   /* 提示行（无模块）：消费确认，不弹原厂弹层 */
        return p7_open_panel(g_row_armed[i]) == 0 ? 1 : 0;
    }
    return 0;
}

/* Screen-action hook (hook6 at 0x16815470). 多轮实测（无 M 日志、无接管）表明
 * 伪页签的 OK 不经过这个动作分派器，因此这里只原样放行；保留站点是为了不改动
 * build.py 里的 manifest 与偏移断言。 */
int page7_on_activate(unsigned int view, unsigned int code, unsigned int lr)
{
    (void)view;
    (void)code;
    (void)lr;
    return 0;
}

/* CautionConfig's delayed commit (0x17d909bc) stores its pending value
 * (owner+0x20, the previously committed stock tab) into node+0x18 a few
 * seconds after a tab switch.  Right after the user switches to the pseudo tab
 * that pending value is still a stock index, so the commit rewrote
 * root->selected_idx and the page content snapped back to that stock page
 * while the tab highlight stayed on tab 7 (runtime logs 2026-12-05 sel 7->6,
 * 2026-12-10 sel 7->1).
 *
 * The earlier rebuild gated this on "selected_idx >= 7 and value 0..6", which
 * also swallowed genuine navigation: a real left/right press also arrives as a
 * 0..6 value while selected_idx is still 7 (2026-12-10 log `Y ... 00000006
 * 00000007`), so the user could not leave tab 7 at all.  Use the validated
 * docs/archive/85-UI菜单方案旧稿/13 五之五 criterion instead: the caller LR distinguishes the two paths.
 * setItemSelected's own `blx` overwrote the register LR, so the real caller LR
 * lives in the frame at [r7,#0x14].
 *   - [0x17D909EC, 0x17D90A6C): wrapper slots 47/48/49, i.e. real navigation
 *     (observed 0x17D90A29 / 0x17D90A05) -> let the stock store run;
 *   - anything else (0x16807BBx / 0x16807BCx = select_path re-selecting the
 *     stock clone every frame, plus unknown callers) -> skip the store.
 * Returns 1 = skip the stock `str`. */
int page7_cc_skip(unsigned int node, int value, unsigned int caller_lr)
{
    Page7Node *n = (Page7Node *)node;
    int skip;

    if (!g_bound || node != (unsigned int)g_root)
        return 0;
    if (n->children == 0 || n->children[6] != &g_tab)
        return 0;
    caller_lr &= ~1u;   /* frames may hold the Thumb bit */
    /* value 7 is our own tab: committing it is always correct, whichever caller
     * asks (the OK path commits it from 0x16807BCx right before the level-2
     * popup is built; skipping that left root->selected_idx at -1 so the popup
     * resolved through the stock six-entry path).  Only a stock index 1..6 can
     * snap the page back, so keep the LR criterion for those alone. */
    skip = value < 7 && !(caller_lr >= 0x17D909ECu && caller_lr < 0x17D90A6Cu);
#if PAGE7_DIAG
    if (g_ylog_left > 0) {
        g_ylog_left--;
        p7_tag(skip ? 'Y' : 'x');
        p7_hexv(node);
        p7_raw(' ');
        p7_hexv((unsigned int)value);
        p7_raw(' ');
        p7_hexv((unsigned int)n->selected_idx);
        p7_raw(' ');
        p7_hexv(caller_lr);
        p7_raw(' ');
        p7_hexv(p7_uptime());
        p7_nl();
    }
#endif
    return skip;
}

/* A widget slot is usable only when the object and its vtable[0x108] method
 * are both mapped pointers; the builder loads [slot], loads [vptr+0x108] and
 * branches to it with no null check. */
static int p7_slot_ok(unsigned int slot)
{
    unsigned int vt;

    if (slot < 0x00100000u || (slot & 3u))
        return 0;
    vt = p7_rd(slot);
    if (vt < 0x00100000u || (vt & 3u))
        return 0;
    return p7_rd(vt + 0x108u) >= 0x00100000u;
}

/* Make the 7th slot of one tab-row array usable: if it was never constructed,
 * clone the 6th slot's widget object (the arrays are sized for seven slots, so
 * the 0x220-byte copy stays inside the view), then lay it out from the patched
 * 7th rectangle.  Tags: '1' cloned, '0' source also unusable. */
static int g_bg_fixed;

/* 7th-tab separator frame fix: the stock image table indexed by tab count has
 * no count-7 entry, so the generic fallback frame's dividers drift away from
 * our 7-slot widgets.  Reuse the stock 6-tab frame (same 7-slot geometry) by
 * temporarily making the rodata page writable, then restore its R+X mapping. */
static void p7_fix_tab_bg(void)
{
    volatile unsigned int *slot = (volatile unsigned int *)PAGE7_TAB_BG_SLOT7_VA;

    if (g_bg_fixed)
        return;
    if (*slot == PAGE7_TAB_BG_6TAB) {
        g_bg_fixed = 1;
        return;
    }
    if (*slot != PAGE7_TAB_BG_WRONG)
        return;
    if (p7_sys(125, PAGE7_TAB_BG_SLOT7_VA & ~0xFFFu, 0x1000u, 3u, 0u) != 0)
        return;
    *slot = PAGE7_TAB_BG_6TAB;
    __asm__ __volatile__("" ::: "memory");
    p7_sys(125, PAGE7_TAB_BG_SLOT7_VA & ~0xFFFu, 0x1000u, 5u, 0u);
    g_bg_fixed = 1;
}

static void p7_fix_slot(unsigned int view, unsigned int base_off,
                        unsigned int rect_va, char tag)
{
    unsigned int src = view + base_off + 5u * PAGE7_SLOT_STRIDE;
    unsigned int dst = view + base_off + 6u * PAGE7_SLOT_STRIDE;
    typedef int (*layout_fn)(unsigned int, unsigned int, unsigned int,
                             unsigned int);

    if (!p7_slot_ok(dst)) {
        if (!p7_slot_ok(src)) {
#if PAGE7_DIAG
            p7_tag(tag);
            p7_raw('0');
            p7_nl();
#else
            (void)tag;
#endif
            return;
        }
        p7_copy(dst, src, PAGE7_SLOT_STRIDE);
#if PAGE7_DIAG
        p7_tag(tag);
        p7_raw('1');
        p7_nl();
#endif
    }
    ((layout_fn)(PAGE7_LAYOUT_VA | 1u))(view, dst, rect_va + 6u * 8u, 1u);
}

int page7_node_ret0(void)
{
    return 0;
}

int page7_node_ret1(void)
{
    return 1;
}

int page7_node_child_count(Page7Node *n, int *out)
{
    *out = n->child_count;
    return 1;
}

int page7_node_child(Page7Node *n, int idx1, void **out)
{
    if (idx1 >= 1 && idx1 <= n->child_count) {
        *out = n->children[idx1 - 1];
        return 1;
    }
    *out = 0;
    return 0;
}

int page7_node_cur_child(Page7Node *n, void **out)
{
    int idx = n->selected_idx;

    if (idx >= 1 && idx <= n->child_count) {
        *out = n->children[idx - 1];
        return 1;
    }
    if (n->child_count > 0) {
        *out = n->children[0];
        return 1;
    }
    *out = 0;
    return 0;
}

int page7_node_cur_idx(Page7Node *n, int *out)
{
    int idx = n->selected_idx;

    /* The level-2 popup clears the owner's selected_idx to -1 when it opens
     * (runtime log 2026-12-10: J ffffffff).  Stock's count chain copies
     * cur_idx into view+0x1f8 and then subtracts one, so leaving -1 there
     * makes the page believe no row is focused and all input is dropped.
     * Clamp to the first child while the index is out of range. */
    if (idx < 1 || idx > n->child_count)
        idx = n->child_count > 0 ? 1 : 0;
    *out = idx;
    return 1;
}

int page7_node_int_prop(Page7Node *n, int prop, int *out)
{
    int (*fn)(void *, int, int *);
    int ret;

    if (prop == 11 && n != g_root) {
        *out = 0;
        ret = 1;
    } else if (n->props != 0) {
        fn = (int (*)(void *, int, int *))g_stock_vtable[23];
        ret = fn(n, prop, out);
    } else if (g_orig_tab5 == 0) {
        ret = 0;
    } else {
        fn = (int (*)(void *, int, int *))g_orig_tab5->vtable[23];
        ret = fn(g_orig_tab5, prop, out);
    }
    /* 14/15 的逐次 'D' 日志同 't'：弹层每帧都会问，已删除。 */
    return ret;
}

#if PAGE7_DIAG
/* G2 探针：按 OK 后原厂会在建下一层弹层前逐个节点问整型属性 14/15。vtable[23]
 * 换成这一层，记录「包装层是否被调用」（n 行）与「谁问的」（e 行的返回地址），
 * 就能在 .so 里定位真正的 OK 派发点。纯诊断，不改任何行为。 */
int page7_int_prop_lr(Page7Node *n, int prop, int *out)
{
    unsigned int lr;
    int ret;

    __asm__ __volatile__("mov %0, lr" : "=r"(lr));
    if (g_nlog_left > 0) {
        g_nlog_left--;
        p7_tag('n');
        p7_hexv((unsigned int)prop);
        p7_nl();
    }
    ret = page7_node_int_prop(n, prop, out);
    if ((prop == 14 || prop == 15) && g_e2log_left > 0) {
        g_e2log_left--;
        p7_tag('e');
        p7_hexv(lr);
        p7_nl();
    }
    return ret;
}
#endif

int page7_node_resid_prop(Page7Node *n, int prop, unsigned int *out)
{
    int (*fn)(void *, int, unsigned int *);
    int ret;

    if (n->props != 0) {
        fn = (int (*)(void *, int, unsigned int *))g_stock_vtable[32];
        ret = fn(n, prop, out);
    } else if (prop == 29 || prop == 30 || prop == 31) {
        /* Tab icon: use a distinct stock four-squares glyph from image_cmn_43
         * instead of reusing another tab's icon. */
        *out = P7_RESID_TAB_ICON;
        ret = 1;
    } else if (g_orig_tab5 != 0 && prop == 2) {
        fn = (int (*)(void *, int, unsigned int *))g_orig_tab5->vtable[32];
        ret = fn(g_orig_tab5, prop, out);
    } else {
        *out = 0;
        ret = 0;
    }
    /* 曾经的 't' 逐次日志已删除：弹层每帧都会问 prop 0，同步写盘会把渲染线程
     * 拖到假死。 */
    return ret;
}

/* The level-2 popup (0x16d12c4a / 0x16d12c94) calls two *child-scoped* prop
 * accessors on the node it was handed:
 *   vtable[0x64] (node, 1-based child index, prop id, &out) -> int
 *   vtable[0x88] (node, 1-based child index, prop id, &out) -> value/resid
 * whereas the row-drawing path uses the self-scoped vtable[0x5c] / vtable[0x80]
 * (node, prop id, &out) that we already forward to the stock tables.  Slots
 * 0x64/0x88 are inherited from the tab-row class, whose implementation reads
 * stock member offsets on our 0x28-byte nodes, so the popup saw no children and
 * came up as an empty box.  Resolve the child through our own children array
 * first and only then fall back to the stock accessors. */
/* The level-2 popup (0x16d12c4a / 0x16d12c94 / 0x16d12ce8) calls two
 * *child-scoped* prop accessors on the node it was handed:
 *   vtable[0x64] and vtable[0x88]: (node, 1-based child index, prop, &out)
 * whereas the row-drawing path uses the self-scoped vtable[0x5c] / vtable[0x80]
 *   (node, prop, &out)
 * that we already forward to the stock tables.  Slots 0x64/0x88 were inherited
 * from the tab-row class, whose implementation reads stock member offsets on our
 * 0x28-byte nodes, so the popup found no children and came up as an empty box.
 * Both slots share this wrapper: prop 0x0b (the popup's highlight probe) goes to
 * the int table, everything else (0 / 0x16 / 0x17 / 0x23 = label and values)
 * goes to the resid table. */
int page7_node_child_prop(Page7Node *n, int idx1, int prop,
                          unsigned int *out)
{
    Page7Node *c = 0;

    if (n != 0 && idx1 >= 1 && idx1 <= n->child_count && n->children != 0)
        c = (Page7Node *)n->children[idx1 - 1];
    if (c == 0) {
        if (out != 0)
            *out = 0;
        return 0;
    }
    if (prop == 0x0b)
        return page7_node_int_prop(c, prop, (int *)out);
    return page7_node_resid_prop(c, prop, out);
}

int page7_node_is_disabled(Page7Node *n, unsigned char *out)
{
    if (out != 0)
        *out = 0;
    return 0;
}

/* Root cur_child override: the count chain 0x16d2990c starts here, so this is
 * the one call that tells us whether the chain runs at all and what the stock
 * root has selected at that moment.  Tag 'C' = selected_idx, stock ret, stock
 * out.  When the root says tab 7 is selected, pin the answer to our pseudo tab
 * (stock cur_child would already do that once children[6] is published, but
 * this also covers the case where the cached index drifted above 7). */
int page7_root_cur_child(Page7Node *n, void **out)
{
#if PAGE7_DIAG
    unsigned int lr;
#endif
    void *o;
    int ret;
    int idx;

#if PAGE7_DIAG
    __asm__ __volatile__("mov %0, lr" : "=r"(lr));
#endif
    idx = n->selected_idx;

#if PAGE7_DIAG
    /* Log only state transitions, so a low budget covers the whole session and
     * still shows the exact moment selected_idx gets rewritten. */
    if (g_wlog_left > 0 && idx != g_last_sel) {
        g_wlog_left--;
        p7_tag('W');
        p7_hexv((unsigned int)idx);
        p7_raw(' ');
        p7_hexv((unsigned int)g_last_sel);
        p7_raw(' ');
        p7_hexv((unsigned int)n->child_count);
        p7_nl();
        g_last_sel = idx;
    }
    if (idx >= 7 && g_qlog_left > 0) {
        g_qlog_left--;
        p7_tag('Q');
        p7_hexv((unsigned int)idx);
        p7_raw(' ');
        p7_hexv(lr);
        p7_nl();
    }
#endif

    /* sel = -1 的自愈（见 g_recover_idx 注释）：原厂恢复写入被 cc_skip 拦掉后
     * sel 永久停在 -1，页签高亮消失、页内容空白、导航 wrapper 失败还会再写一
     * 次 -1（0x17D90D82）。这里补回最后一次合法页签；只在伪页签已发布时做，
     * 避免碰原厂 6 项根。 */
    if (idx < 1 && n->children != 0 && n->child_count >= 7 &&
        n->children[6] == &g_tab) {
        int rec = g_recover_idx;

        if (rec < 1 || rec > 7)
            rec = 1;
        n->selected_idx = rec;
        idx = rec;
#if PAGE7_DIAG
        if (g_hlog_left > 0) {
            g_hlog_left--;
            p7_tag('H');
            p7_hexv((unsigned int)rec);
            p7_raw(' ');
            p7_hexv(lr);
            p7_raw(' ');
            p7_hexv(p7_uptime());
            p7_nl();
        }
#endif
    } else if (idx >= 1 && idx <= 7) {
        g_recover_idx = idx;
    }

    /* Answer the pseudo tab before running the stock method.  Stock
     * getCurrentChild clamps node+0x18 against the stock six-entry child
     * container and writes the clamped value back, so calling it first turned
     * the tab-bar focus refresh into a silent snap back to tab 6 a few seconds
     * after switching to the pseudo page. */
    if (idx >= 7 && n->child_count >= 7 &&
        n->children != 0 && n->children[6] == &g_tab) {
        o = &g_tab;
        ret = 1;
    } else {
        o = 0;
        ret = 0;
        if (g_stock_cur_child != 0)
            ret = g_stock_cur_child(n, &o);
    }
#if PAGE7_DIAG
    /* 只在预算内记：伪页签选中后本函数每帧都会被调用，早先的
     * `|| idx >= 7` 会让它每帧写一行 vfat 日志，把渲染/按键线程拖死。 */
    if (g_clog_left > 0) {
        g_clog_left--;
        p7_tag('C');
        p7_hexv((unsigned int)idx);
        p7_raw(' ');
        p7_hexv((unsigned int)ret);
        p7_raw(' ');
        p7_hexv((unsigned int)o);
        p7_raw(' ');
        p7_hexv(o == &g_tab ? 1u : 0u);
        p7_nl();
    }
#endif
    *out = o;
    return ret;
}

/* Unified slot 10 dispatcher: the root and the pseudo nodes now share one
 * vtable; the root keeps the stock-cur_child fallback/self-heal path. */
int page7_cur_child(Page7Node *n, void **out)
{
    if (n == g_root)
        return page7_root_cur_child(n, out);
    return page7_node_cur_child(n, out);
}

static void page7_bind_vtable(Page7Node *root)
{
    int i;

    if (g_bound) {
        /* A later menu open can hand set_root a fresh root object; retarget the
         * instrumented root so the stale-snap-back guard and cur_child override
         * keep applying to the live root. */
        g_root = root;
        root->vtable = g_vtable;
        return;
    }
    /* Keep the stock vtable for the cloned entry; the shared table inherits it
     * with the pseudo-node overrides applied. */
    g_stock_vtable = root->vtable;
    g_stock_cur_child = (int (*)(Page7Node *, void **))root->vtable[10];
    /* Inherit the real tab-row vtable (same node layout as ours), so methods we do
     * not implement behave like the stock node instead of returning 0 blindly.
     * Only the property accessors are redirected to the stock 6th tab. */
    for (i = 0; i < 65; i++)
        g_vtable[i] = root->vtable[i];
    for (i = 65; i < PAGE7_VTAB_LEN; i++)
        g_vtable[i] = PAGE7_FN(page7_node_ret0);
    g_vtable[4] = PAGE7_FN(page7_node_child_count);
    g_vtable[9] = PAGE7_FN(page7_node_child);
    g_vtable[10] = PAGE7_FN(page7_cur_child);
    g_vtable[12] = PAGE7_FN(page7_node_cur_idx);
#if PAGE7_DIAG
    g_vtable[23] = PAGE7_FN(page7_int_prop_lr);
#else
    g_vtable[23] = PAGE7_FN(page7_node_int_prop);
#endif
    g_vtable[25] = PAGE7_FN(page7_node_child_prop);
    g_vtable[32] = PAGE7_FN(page7_node_resid_prop);
    g_vtable[34] = PAGE7_FN(page7_node_child_prop);
    g_vtable[35] = PAGE7_FN(page7_node_ret1);
    g_vtable[40] = PAGE7_FN(page7_node_is_disabled);
    g_root = root;
    root->vtable = g_vtable;
    g_bound = 1;
}

/* r0 = root tab-row node, r1 = view/menu, r2 = set_root's caller (lr).
 * Returns 0 so the trampoline keeps r1. */
int page7_before_set_root(unsigned int root_addr, unsigned int view_addr,
                          unsigned int caller_lr)
{
    Page7Node *root;
    const ZvcPage7Item *items;
    unsigned int rn, ri;
    int i, cc;

    page7_install_fault_logger();
#if PAGE7_DIAG
    p7_open();
    p7_tag('E');
    p7_hexv(root_addr);
    p7_raw(' ');
    p7_hexv(view_addr);
    p7_raw(' ');
    p7_hexv(p7_uptime());
    p7_nl();
#endif

    if (root_addr < 0x00100000u) {
#if PAGE7_DIAG
        p7_tag('X');
        p7_raw('0');
        p7_nl();
#endif
        return 0;
    }
    p7_fix_tab_bg();
    root = (Page7Node *)root_addr;
    cc = root->child_count;
#if PAGE7_DIAG
    p7_tag('R');
    p7_hexv((unsigned int)cc);
    p7_raw(' ');
    p7_hexv((unsigned int)root->vtable);
    p7_raw(' ');
    p7_hexv((unsigned int)root->children);
    p7_raw(' ');
    p7_hexv((unsigned int)root->parent);
    p7_raw(' ');
    p7_hexv(root->layer_depth);
    p7_nl();
#endif

    if (cc != 6 && cc != 7) {
#if PAGE7_DIAG
        p7_tag('X');
        p7_raw('1');
        p7_nl();
#endif
        return 0;
    }
    if ((unsigned int)root->vtable < 0x00100000u) {
#if PAGE7_DIAG
        p7_tag('X');
        p7_raw('2');
        p7_nl();
#endif
        return 0;
    }
    if ((unsigned int)root->children < 0x00100000u) {
#if PAGE7_DIAG
        p7_tag('X');
        p7_raw('3');
        p7_nl();
#endif
        return 0;
    }

    /* 入口退出后重开菜单：消费 armed==3 标记，把菜单根的当前页签钉到 7。
     * 其余情况下不动 armed：写入只在按下动态入口时（p7_open_panel）发生，
     * 退出时由核心清零。 */
    if (p7_claim_reopen_tab7()) {
        root->selected_idx = 7;
        g_recover_idx = 7;
#if PAGE7_DIAG
        p7_tag('J');
        p7_nl();
#endif
    }

    /* 每次 set_root（重开菜单）都重查入口表：SD 热插拔后行数与文案可动态更新。 */
    items = 0;
    rn = 0;
    if (g_cfg.magic == P7_CFG_MAGIC &&
        g_cfg.fn_page7_entries >= 0x00100000u)
        items = ((const ZvcPage7Item *(*)(unsigned int *))
                 g_cfg.fn_page7_entries)(&rn);
    if (items == 0 || rn == 0u) {
#if PAGE7_DIAG
        p7_tag('E');
        p7_raw('4');
        p7_nl();
#endif
        return 0;
    }
    if (rn > PAGE7_ROWS)
        rn = PAGE7_ROWS;
    g_row_n = rn;
    for (ri = 0; ri < PAGE7_ROWS; ri++) {
        if (ri < rn) {
            g_row_label[ri] = items[ri].label ? items[ri].label : g_text_blank;
            g_row_armed[ri] = items[ri].armed;
        } else {
            g_row_label[ri] = g_text_blank;
            g_row_armed[ri] = 0u;
        }
    }

    if (root->children == g_root_children) {
        /* Already rebuilt once: just re-assert slot 6 and the child count. */
#if PAGE7_DIAG
        p7_tag('A');
        p7_nl();
#endif
        g_page.child_count = (int)g_row_n;
        g_tab.parent = root;
        g_root_children[6] = &g_tab;
        root->child_count = 7;
        if (g_bound && g_root == root)
            root->vtable = g_vtable;
        return 0;
    }
    if (cc != 6) {
#if PAGE7_DIAG
        p7_tag('X');
        p7_raw('4');
        p7_nl();
#endif
        return 0;
    }

#if PAGE7_DIAG
    p7_tag('B');
    p7_nl();
#endif
    page7_bind_vtable(root);
#if PAGE7_DIAG
    p7_tag('V');
    p7_nl();
#endif

    for (i = 0; i < 6; i++)
        g_root_children[i] = root->children[i];
    g_orig_tab5 = (Page7Node *)root->children[5];
#if PAGE7_DIAG
    p7_tag('T');
    p7_hexv((unsigned int)g_orig_tab5);
    p7_nl();
#endif

    /* Build the four-layer pseudo tree: tab(layer 2) -> page(layer 3) ->
     * row(layer 4, two option children) * N -> option(layer 0, i.e. leaf).
     * The level-2 popup (0x16d13280 -> 0x16d12e58) never reads node+0x14: it
     * derives the row count from vtable[0x10] (child_count) and every label from
     * vtable[0x88](node, idx+1, prop, &out), so the option depth is irrelevant
     * and stays at the stock leaf value 0.
     *
     * 行 props：每行都是自建值行（独立 resid，见 k_row*_items）。按 OK 走
     * enter hook：把核心 token 写入 LvState.armed 并调 openView(0x20,0)，
     * 后续路由与返回由 ui_core 处理。
     */

    /* 初始化全部 PAGE7_ROWS 行（每行两个子项，原厂菜单才会把它当可确认行
     * 派发 enter，notes/03 §二）；当前可见行数由 g_page.child_count 控制，
     * 便于 SD 热插拔改变入口数时直接复用节点。 */
    for (i = 0; i < PAGE7_ROWS; i++) {
        int j;

        g_page_children[i] = &g_row[i];
        g_row_children[i][0] = &g_opt[i * PAGE7_OPTS];
        g_row_children[i][1] = &g_opt[i * PAGE7_OPTS + 1];
        for (j = 0; j < PAGE7_OPTS; j++) {
            Page7Node *o = &g_opt[i * PAGE7_OPTS + j];

            o->vtable = g_vtable;
            o->children = 0;
            o->child_count = 0;
            o->props = (void *)&k_opt_props[k_row_opt[i][j]];
            o->parent = &g_row[i];
            o->layer_depth = 0;
            o->selected_idx = 1;
            /* s1c/s20 are the node's 1-based index among its siblings (see
             * notes/04: stock rows carry i+1, g_tab carries 7).  Using the
             * private resids here put the popup rows off-screen, which is why
             * the level-2 popup came up empty. */
            o->s1c = (unsigned int)(j + 1);
            o->s20 = (unsigned int)(j + 1);
            o->s24 = 1;
        }
        g_row[i].vtable = g_vtable;
        g_row[i].children = g_row_children[i];
        g_row[i].child_count = PAGE7_OPTS;
        g_row[i].props = (void *)k_row_props[i];
        g_row[i].parent = &g_page;
        g_row[i].layer_depth = 4;
        g_row[i].selected_idx = 1;
        g_row[i].s1c = (unsigned int)(i + 1);
        g_row[i].s20 = (unsigned int)(i + 1);
        g_row[i].s24 = 1;
    }
    g_page.vtable = g_vtable;
    g_page.children = g_page_children;
    g_page.child_count = (int)g_row_n;
    g_page.props = (void *)&k_page_props;
    g_page.parent = &g_tab;
    g_page.layer_depth = 3;
    g_page.selected_idx = 1;
    g_page.s1c = 1;
    g_page.s20 = 1;
    g_page.s24 = 1;

    g_tab_children[0] = &g_page;
    g_tab.vtable = g_vtable;
    g_tab.children = g_tab_children;
    g_tab.child_count = 1;
    g_tab.props = 0;
    g_tab.parent = root;
    g_tab.layer_depth = PAGE7_LAYER_DEPTH;
    g_tab.selected_idx = 1;
    g_tab.s1c = PAGE7_LABEL_RESID;
    g_tab.s20 = PAGE7_LABEL_RESID;
    g_tab.s24 = 1;
#if PAGE7_DIAG
    p7_tag('N');
    p7_nl();
#endif

    /* Diagnose/repair the 7th widget slots before raising the tab count, so the
     * stock builder never dereferences an unconstructed widget. */
    if (view_addr >= 0x00100000u) {
#if PAGE7_DIAG
        p7_tag('S');
        p7_hexv(p7_rd(view_addr + PAGE7_A_OFF + 5u * PAGE7_SLOT_STRIDE));
        p7_raw(' ');
        p7_hexv(p7_rd(view_addr + PAGE7_A_OFF + 6u * PAGE7_SLOT_STRIDE));
        p7_raw(' ');
        p7_hexv(p7_rd(view_addr + PAGE7_B_OFF + 5u * PAGE7_SLOT_STRIDE));
        p7_raw(' ');
        p7_hexv(p7_rd(view_addr + PAGE7_B_OFF + 6u * PAGE7_SLOT_STRIDE));
        p7_nl();
#endif
        p7_fix_slot(view_addr, PAGE7_A_OFF, PAGE7_RECT1_VA, 'A');
        p7_fix_slot(view_addr, PAGE7_B_OFF, PAGE7_RECT2_VA, 'B');
#if PAGE7_DIAG
        p7_tag('L');
        p7_nl();
#endif
    }

    /* Publish the extra child only after the pseudo tab is fully built. */
    __asm__ __volatile__("" ::: "memory");
    g_root_children[6] = &g_tab;
    root->children = g_root_children;
    root->child_count = 7;
#if PAGE7_DIAG
    p7_sync();
#endif
    return 0;
}
