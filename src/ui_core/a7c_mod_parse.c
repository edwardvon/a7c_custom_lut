/* `.7CM` 容器 / ELF32 ARM 解析、校验与镜像构建（docs/40-UI与菜单/42 §5、§6.3）。 */
#include "a7c_mod_parse.h"
#include "../zvc_crc32.h"

#define ELF_HDR_BYTES   52u
#define ELF_PH_BYTES    32u
#define ELF_SH_BYTES    40u
#define ELF_SYM_BYTES   16u

#define PT_NULL_        0u
#define PT_LOAD_        1u
#define PT_DYNAMIC_     2u
#define PT_INTERP_      3u

#define PF_X_           1u
#define PF_W_           2u

#define SHT_STRTAB_     3u
#define SHT_DYNSYM_     11u

#define DT_NULL_        0u
#define DT_NEEDED_      1u
#define DT_PLTRELSZ_    2u
#define DT_RELA_        7u
#define DT_RELASZ_      8u
#define DT_RELAENT_     9u
#define DT_REL_         17u
#define DT_RELSZ_       18u
#define DT_RELENT_      19u
#define DT_TEXTREL_     22u
#define DT_JMPREL_      23u
#define DT_RELRSZ_      35u
#define DT_RELR_        36u
#define DT_RELRENT_     37u

#define STB_GLOBAL_     1u
#define STT_OBJECT_     1u
#define STT_FUNC_       2u
#define STV_DEFAULT_    0u
#define R_ARM_RELATIVE_ 23u

static uint16_t p16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t p32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int range_ok(uint32_t off, uint32_t len, uint32_t total)
{
    return off <= total && len <= total - off;
}

static int name_eq(const uint8_t *s, uint32_t n, const char *lit)
{
    uint32_t i = 0;
    while (lit[i]) {
        if (i >= n || s[i] != (uint8_t)lit[i])
            return 0;
        i++;
    }
    return i == n;
}

static int name_prefix(const uint8_t *s, uint32_t n, const char *lit)
{
    uint32_t i = 0;
    while (lit[i]) {
        if (i >= n || s[i] != (uint8_t)lit[i])
            return 0;
        i++;
    }
    return 1;
}

/* ELF dynstr 中取 NUL 结尾字符串；越界/未终止返回 0，成功写长度。 */
static const uint8_t *elf_str(const uint8_t *pl, uint32_t str_off,
                              uint32_t str_size, uint32_t off, uint32_t *len)
{
    if (off >= str_size)
        return 0;
    const uint8_t *s = pl + str_off + off;
    uint32_t max = str_size - off;
    for (uint32_t i = 0; i < max; i++) {
        if (!s[i]) {
            *len = i;
            return s;
        }
    }
    return 0;
}

static uint32_t check_header(const uint8_t *buf, uint32_t len)
{
    static const char magic[8] = {'7', 'C', 'M', 'O', 'D', '0', '0', '1'};
    if (len < A7C_MOD_HDR_SIZE)
        return A7C_MOD_FAIL_HEADER;
    if (len > A7C_MOD_MAX_FILE)
        return A7C_MOD_FAIL_TOOBIG;
    for (uint32_t i = 0; i < 8u; i++)
        if (buf[i] != (uint8_t)magic[i])
            return A7C_MOD_FAIL_HEADER;
    if (p32(buf + 0x08) != A7C_MOD_HDR_SIZE)
        return A7C_MOD_FAIL_HEADER;
    uint32_t abi = p32(buf + 0x0c);
    if (abi < A7C_MOD_ABI_FLOOR || abi > A7C_MOD_HOST_ABI)
        return A7C_MOD_FAIL_ABI;
    uint32_t payload_size = p32(buf + 0x10);
    if (payload_size != len - A7C_MOD_HDR_SIZE)
        return A7C_MOD_FAIL_HEADER;
    if (p32(buf + 0x18) & ~A7C_MOD_FLAG_MASK) /* flags: 仅 bit0 = boot */
        return A7C_MOD_FAIL_HEADER;
    uint32_t ram = p32(buf + 0x1c);
    if (ram > A7C_MOD_MAX_ARENA_MOD)
        return A7C_MOD_FAIL_HEADER;
    for (uint32_t i = 0; i < 4u; i++)
        if (p32(buf + 0x20 + 4u * i) != 0u)
            return A7C_MOD_FAIL_HEADER;
    uint32_t crc = p32(buf + 0x14);
    if (crc != zvc_crc32(buf + A7C_MOD_HDR_SIZE, payload_size))
        return A7C_MOD_FAIL_HEADER;
    return A7C_MOD_OK;
}

static uint32_t map_vaddr_to_off(const uint8_t *pl, const A7cModPlan *plan,
                                 uint32_t vaddr, uint32_t size, uint32_t *out_off)
{
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        const A7cModSeg *s = &plan->segs[i];
        if (vaddr >= s->vaddr) {
            uint32_t d = vaddr - s->vaddr;
            if (d <= s->filesz && size <= s->filesz - d) {
                uint32_t off = s->offset + d;
                if (range_ok(off, size, plan->payload_size)) {
                    if (out_off)
                        *out_off = off;
                    return A7C_MOD_OK;
                }
            }
        }
    }
    (void)pl;
    return A7C_MOD_FAIL_ELF;
}

static uint32_t check_reloc_target(const A7cModPlan *plan, uint32_t r_offset)
{
    if (r_offset & 3u)
        return A7C_MOD_FAIL_RELOC;
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        const A7cModSeg *s = &plan->segs[i];
        if (!(s->flags & PF_W_))
            continue;
        if (r_offset >= s->vaddr) {
            uint32_t d = r_offset - s->vaddr;
            if (d <= s->memsz && s->memsz - d >= 4u)
                return A7C_MOD_OK;
        }
    }
    return A7C_MOD_FAIL_RELOC;
}

/* 指针/函数字段（文件中为链接期 vaddr）必须落在可执行 PT_LOAD 文件体内。 */
static int exec_vaddr_ok(const A7cModPlan *plan, uint32_t v)
{
    uint32_t ev = v & ~1u;
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        const A7cModSeg *seg = &plan->segs[i];
        if ((seg->flags & PF_X_) && ev >= seg->vaddr &&
            ev - seg->vaddr < seg->filesz)
            return 1;
    }
    return 0;
}

/* 函数地址（ARM 偶数或 Thumb 奇数均可）必须落在可执行 PT_LOAD 文件体内。 */
static int func_addr_ok(const A7cModPlan *plan, uint32_t v)
{
    return v != 0u && exec_vaddr_ok(plan, v);
}

/* 数据指针必须落在某个 PT_LOAD 的内存跨度内且区间 [v, v+size) 不越界。 */
static int mem_range_ok(const A7cModPlan *plan, uint32_t v, uint32_t size)
{
    if (!v)
        return 0;
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        const A7cModSeg *seg = &plan->segs[i];
        if (v >= seg->vaddr) {
            uint32_t d = v - seg->vaddr;
            if (d <= seg->memsz && size <= seg->memsz - d)
                return 1;
        }
    }
    return 0;
}

/* a7c_mod_hooks 表内容校验（与 tools/build_ui_mod.py 同规则）。 */
static uint32_t parse_hooks_table(const uint8_t *pl, const A7cModPlan *plan,
                                  uint32_t vaddr, uint32_t *out_count)
{
    uint32_t off = 0;
    if (map_vaddr_to_off(pl, plan, vaddr, (uint32_t)sizeof(A7cNativeHookDef),
                         &off) != A7C_MOD_OK)
        return A7C_MOD_FAIL_ELF;
    const uint8_t *t = pl + off;
    uint32_t magic = p32(t + 0);
    uint32_t version = p32(t + 4);
    uint32_t count = p32(t + 8);
    if (magic != A7C_NHOOK_MAGIC || version != A7C_NHOOK_VERSION ||
        count == 0u || count > A7C_NHOOK_MAX)
        return A7C_MOD_FAIL_HOOK;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = t + 12u + i * 40u;
        uint32_t base_kind = p32(e + 0);
        uint32_t offset = p32(e + 4);
        uint32_t orig_len = p32(e + 8);
        uint32_t handler = p32(e + 12);
        uint32_t mode = p32(e + 20);
        if (base_kind > A7C_NHOOK_BASE_AVCAM ||
            mode > A7C_NHOOK_MODE_WORD_PATCH)
            return A7C_MOD_FAIL_HOOK;
        if (offset == 0u || (offset & 1u) != 0u || offset >= 0x80000000u)
            return A7C_MOD_FAIL_HOOK;
        if (orig_len != 8u && orig_len != 12u && orig_len != 16u)
            return A7C_MOD_FAIL_HOOK;
        if (mode == A7C_NHOOK_MODE_WORD_PATCH && (offset & 3u) != 0u)
            return A7C_MOD_FAIL_HOOK;
        if (mode == A7C_NHOOK_MODE_REPLACE && !func_addr_ok(plan, handler))
            return A7C_MOD_FAIL_HOOK;
    }
    if (out_count)
        *out_count = count;
    return A7C_MOD_OK;
}

/* a7c_mod_cmds 表内容校验（与 tools/build_ui_mod.py 同规则）。 */
static uint32_t parse_cmds_table(const uint8_t *pl, const A7cModPlan *plan,
                                 uint32_t vaddr, uint32_t *out_count)
{
    uint32_t off = 0;
    if (map_vaddr_to_off(pl, plan, vaddr, (uint32_t)sizeof(A7cCmdDef), &off) !=
        A7C_MOD_OK)
        return A7C_MOD_FAIL_ELF;
    const uint8_t *t = pl + off;
    uint32_t count = p32(t + 0);
    if (count == 0u || count > A7C_CMD_MAX_ITEMS)
        return A7C_MOD_FAIL_CMD;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = t + 4u + i * 32u;
        uint32_t type = p32(e + 8);
        uint32_t get = p32(e + 16);
        uint32_t set = p32(e + 20);
        uint32_t opts = p32(e + 24);
        uint32_t optn = p32(e + 28);
        if (type > A7C_CMD_CYCLE)
            return A7C_MOD_FAIL_CMD;
        if (get != 0u && !func_addr_ok(plan, get))
            return A7C_MOD_FAIL_CMD;
        if (set != 0u && !func_addr_ok(plan, set))
            return A7C_MOD_FAIL_CMD;
        if (type == A7C_CMD_TOGGLE) {
            if (!get || !set)
                return A7C_MOD_FAIL_CMD;
        } else if (type == A7C_CMD_ACTION) {
            if (!set)
                return A7C_MOD_FAIL_CMD;
        } else {
            if (!get || !set)
                return A7C_MOD_FAIL_CMD;
            if (optn == 0u || optn > A7C_CMD_MAX_OPTIONS ||
                opts == 0u || (opts & 3u) != 0u ||
                !mem_range_ok(plan, opts, optn * 4u))
                return A7C_MOD_FAIL_CMD;
        }
    }
    if (out_count)
        *out_count = count;
    return A7C_MOD_OK;
}

static uint32_t parse_elf(const uint8_t *buf, A7cModPlan *plan)
{
    const uint8_t *pl = buf + A7C_MOD_HDR_SIZE;
    uint32_t plen = plan->payload_size;
    if (plen < ELF_HDR_BYTES)
        return A7C_MOD_FAIL_ELF;
    if (pl[0] != 0x7fu || pl[1] != 'E' || pl[2] != 'L' || pl[3] != 'F')
        return A7C_MOD_FAIL_ELF;
    if (pl[4] != 1u || pl[5] != 1u || pl[6] != 1u) /* class32, lsb, elf ver */
        return A7C_MOD_FAIL_ELF;
    if (p16(pl + 16) != 3u)   /* ET_DYN */
        return A7C_MOD_FAIL_ELF;
    if (p16(pl + 18) != 40u)  /* EM_ARM */
        return A7C_MOD_FAIL_ELF;
    if (p32(pl + 20) != 1u)   /* EV_CURRENT */
        return A7C_MOD_FAIL_ELF;
    if ((p32(pl + 36) & 0xff000000u) != 0x05000000u) /* EABI5 */
        return A7C_MOD_FAIL_ELF;
    if (p16(pl + 40) != ELF_HDR_BYTES)
        return A7C_MOD_FAIL_ELF;

    uint32_t phoff = p32(pl + 28);
    uint32_t shoff = p32(pl + 32);
    uint32_t phentsize = p16(pl + 42);
    uint32_t phnum = p16(pl + 44);
    uint32_t shentsize = p16(pl + 46);
    uint32_t shnum = p16(pl + 48);

    if (phentsize != ELF_PH_BYTES || phnum == 0u || phnum > 16u)
        return A7C_MOD_FAIL_ELF;
    if (!range_ok(phoff, phnum * ELF_PH_BYTES, plen))
        return A7C_MOD_FAIL_ELF;
    if (shnum > 128u || (shnum && (shentsize != ELF_SH_BYTES ||
                                   !range_ok(shoff, shnum * ELF_SH_BYTES, plen))))
        return A7C_MOD_FAIL_ELF;

    /* --- 程序头 --- */
    uint32_t dyn_off = 0, dyn_size = 0, dyn_found = 0;
    uint32_t max_end = 0;
    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t *ph = pl + phoff + i * ELF_PH_BYTES;
        uint32_t type = p32(ph + 0);
        uint32_t off = p32(ph + 4);
        uint32_t vaddr = p32(ph + 8);
        uint32_t filesz = p32(ph + 16);
        uint32_t memsz = p32(ph + 20);
        uint32_t flags = p32(ph + 24);
        if (type == PT_NULL_)
            continue;
        if (type == PT_INTERP_)
            return A7C_MOD_FAIL_ELF;
        if (type == PT_DYNAMIC_) {
            if (dyn_found || !range_ok(off, filesz, plen) || (filesz & 7u))
                return A7C_MOD_FAIL_ELF;
            dyn_off = off;
            dyn_size = filesz;
            dyn_found = 1;
            continue;
        }
        if (type != PT_LOAD_)
            continue;
        if (plan->seg_count >= A7C_MOD_MAX_SEGS)
            return A7C_MOD_FAIL_ELF;
        if (!range_ok(off, filesz, plen))
            return A7C_MOD_FAIL_ELF;
        if (filesz > memsz)
            return A7C_MOD_FAIL_ELF;
        if ((off & 0xfffu) != (vaddr & 0xfffu))
            return A7C_MOD_FAIL_ELF;
        if (vaddr > 0xffffffffu - memsz)
            return A7C_MOD_FAIL_ELF;
        uint32_t end = vaddr + memsz;
        if (end > max_end)
            max_end = end;
        A7cModSeg *seg = &plan->segs[plan->seg_count++];
        seg->vaddr = vaddr;
        seg->offset = off;
        seg->filesz = filesz;
        seg->memsz = memsz;
        seg->flags = flags;
    }
    if (plan->seg_count == 0u || max_end == 0u)
        return A7C_MOD_FAIL_ELF;
    /* PT_LOAD 段区间不得重叠（各段 vaddr+memsz 已在上面做过溢出校验）。 */
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        uint32_t a0 = plan->segs[i].vaddr;
        uint32_t a1 = a0 + plan->segs[i].memsz;
        for (uint32_t j = i + 1u; j < plan->seg_count; j++) {
            uint32_t b0 = plan->segs[j].vaddr;
            uint32_t b1 = b0 + plan->segs[j].memsz;
            if (a0 < b1 && b0 < a1)
                return A7C_MOD_FAIL_ELF;
        }
    }
    uint32_t span = (max_end + 0xfffu) & ~0xfffu;
    if (max_end > 0xffffffffu - 0xfffu || span == 0u || span > A7C_MOD_MAX_SPAN)
        return A7C_MOD_FAIL_NOMEM;
    plan->span = span;

    /* --- 动态段（只接受 DT_REL / R_ARM_RELATIVE） --- */
    uint32_t dt_rel = 0, dt_relsz = 0, dt_relent = 0;
    uint32_t has_rel = 0, has_relsz = 0, has_relent = 0;
    if (dyn_found && dyn_size) {
        uint32_t n = dyn_size / 8u;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *e = pl + dyn_off + i * 8u;
            uint32_t tag = p32(e + 0);
            uint32_t val = p32(e + 4);
            if (tag == DT_NULL_)
                break;
            if (tag == DT_NEEDED_)
                return A7C_MOD_FAIL_ELF;
            if (tag == DT_RELA_ || tag == DT_RELASZ_ || tag == DT_RELAENT_ ||
                tag == DT_TEXTREL_ || tag == DT_RELR_ || tag == DT_RELRSZ_ ||
                tag == DT_RELRENT_ || tag == DT_JMPREL_ ||
                (tag == DT_PLTRELSZ_ && val != 0u))
                return A7C_MOD_FAIL_RELOC;
            if (tag == DT_REL_) {
                dt_rel = val;
                has_rel = 1;
            } else if (tag == DT_RELSZ_) {
                dt_relsz = val;
                has_relsz = 1;
            } else if (tag == DT_RELENT_) {
                dt_relent = val;
                has_relent = 1;
            }
        }
    }
    if (has_relent && dt_relent != 8u)
        return A7C_MOD_FAIL_RELOC;
    if (has_rel != has_relsz)
        return A7C_MOD_FAIL_RELOC;
    if (has_rel && dt_relsz) {
        if (dt_relsz & 7u)
            return A7C_MOD_FAIL_RELOC;
        uint32_t count = dt_relsz / 8u;
        if (count > A7C_MOD_MAX_RELOCS)
            return A7C_MOD_FAIL_RELOC;
        uint32_t rel_off = 0;
        if (map_vaddr_to_off(pl, plan, dt_rel, dt_relsz, &rel_off) != A7C_MOD_OK)
            return A7C_MOD_FAIL_RELOC;
        plan->reloc_off = A7C_MOD_HDR_SIZE + rel_off;
        plan->reloc_count = count;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *r = pl + rel_off + i * 8u;
            uint32_t r_offset = p32(r + 0);
            uint32_t r_info = p32(r + 4);
            if ((r_info & 0xffu) != R_ARM_RELATIVE_ || (r_info >> 8) != 0u)
                return A7C_MOD_FAIL_RELOC;
            if (check_reloc_target(plan, r_offset) != A7C_MOD_OK)
                return A7C_MOD_FAIL_RELOC;
        }
    }

    /* --- dynsym：无 SHN_UNDEF，恰一个 GLOBAL DEFAULT FUNC a7c_mod_entry --- */
    uint32_t dynsym = 0xffffffffu;
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t *sh = pl + shoff + i * ELF_SH_BYTES;
        if (p32(sh + 4) == SHT_DYNSYM_) {
            if (dynsym != 0xffffffffu)
                return A7C_MOD_FAIL_ELF;
            dynsym = i;
        }
    }
    if (dynsym == 0xffffffffu)
        return A7C_MOD_FAIL_NOENTRY;
    const uint8_t *sh = pl + shoff + dynsym * ELF_SH_BYTES;
    uint32_t sym_off = p32(sh + 16);
    uint32_t sym_size = p32(sh + 20);
    uint32_t sym_link = p32(sh + 24);
    uint32_t sym_ent = p32(sh + 36);
    if (sym_ent != ELF_SYM_BYTES || (sym_size % ELF_SYM_BYTES) ||
        !range_ok(sym_off, sym_size, plen) || sym_link >= shnum)
        return A7C_MOD_FAIL_ELF;
    const uint8_t *str_sh = pl + shoff + sym_link * ELF_SH_BYTES;
    uint32_t str_off = p32(str_sh + 16);
    uint32_t str_size = p32(str_sh + 20);
    if (p32(str_sh + 4) != SHT_STRTAB_ || !range_ok(str_off, str_size, plen))
        return A7C_MOD_FAIL_ELF;

    uint32_t sym_count = sym_size / ELF_SYM_BYTES;
    if (sym_count == 0u || sym_count > 4096u)
        return A7C_MOD_FAIL_ELF;
    uint32_t entry_count = 0, entry_val = 0, entry_bad = 0;
    uint32_t p7_count = 0, p7_val = 0, p7_bad = 0;
    uint32_t init_count = 0, init_val = 0, init_bad = 0;
    uint32_t hooks_count_sym = 0, hooks_val = 0, hooks_bad = 0;
    uint32_t cmds_count_sym = 0, cmds_val = 0, cmds_bad = 0;
    for (uint32_t i = 1; i < sym_count; i++) {
        const uint8_t *s = pl + sym_off + i * ELF_SYM_BYTES;
        uint32_t st_name = p32(s + 0);
        uint32_t st_value = p32(s + 4);
        uint8_t st_info = s[12];
        uint8_t st_other = s[13];
        uint16_t st_shndx = p16(s + 14);
        uint32_t nlen = 0;
        const uint8_t *nm = elf_str(pl, str_off, str_size, st_name, &nlen);
        if (!nm)
            return A7C_MOD_FAIL_ELF;
        if (st_shndx == 0u)
            return A7C_MOD_FAIL_ELF; /* 不允许任何未解析符号 */
        if (name_prefix(nm, nlen, "__aeabi_"))
            return A7C_MOD_FAIL_ELF;
        if (name_eq(nm, nlen, "a7c_mod_entry")) {
            entry_count++;
            if ((st_info >> 4) != STB_GLOBAL_ ||
                (st_info & 0x0fu) != STT_FUNC_ ||
                (st_other & 3u) != STV_DEFAULT_)
                entry_bad = 1;
            entry_val = st_value;
        } else if (name_eq(nm, nlen, "a7c_mod_page7")) {
            p7_count++;
            if ((st_info >> 4) != STB_GLOBAL_ ||
                (st_info & 0x0fu) != STT_OBJECT_ ||
                (st_other & 3u) != STV_DEFAULT_)
                p7_bad = 1;
            p7_val = st_value;
        } else if (name_eq(nm, nlen, "a7c_mod_init")) {
            init_count++;
            if ((st_info >> 4) != STB_GLOBAL_ ||
                (st_info & 0x0fu) != STT_FUNC_ ||
                (st_other & 3u) != STV_DEFAULT_)
                init_bad = 1;
            init_val = st_value;
        } else if (name_eq(nm, nlen, "a7c_mod_hooks")) {
            hooks_count_sym++;
            if ((st_info >> 4) != STB_GLOBAL_ ||
                (st_info & 0x0fu) != STT_OBJECT_ ||
                (st_other & 3u) != STV_DEFAULT_)
                hooks_bad = 1;
            hooks_val = st_value;
        } else if (name_eq(nm, nlen, "a7c_mod_cmds")) {
            cmds_count_sym++;
            if ((st_info >> 4) != STB_GLOBAL_ ||
                (st_info & 0x0fu) != STT_OBJECT_ ||
                (st_other & 3u) != STV_DEFAULT_)
                cmds_bad = 1;
            cmds_val = st_value;
        }
    }
    if (entry_count != 1u || entry_bad || entry_val == 0u)
        return A7C_MOD_FAIL_NOENTRY;
    uint32_t ev = entry_val & ~1u;
    uint32_t ok = 0;
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        const A7cModSeg *seg = &plan->segs[i];
        if ((seg->flags & PF_X_) && ev >= seg->vaddr &&
            ev - seg->vaddr < seg->filesz) {
            ok = 1;
            break;
        }
    }
    if (!ok)
        return A7C_MOD_FAIL_NOENTRY;
    plan->entry_vaddr = entry_val;
    if (p7_count > 1u || p7_bad)
        return A7C_MOD_FAIL_ELF;
    if (p7_count == 1u) {
        uint32_t pok = 0;
        for (uint32_t i = 0; i < plan->seg_count; i++) {
            const A7cModSeg *seg = &plan->segs[i];
            /* A7cPage7Def = count + 4 * 16 B 入口（v5）。 */
            if (p7_val >= seg->vaddr &&
                p7_val - seg->vaddr + 68u <= seg->memsz) {
                pok = 1;
                break;
            }
        }
        if (!pok)
            return A7C_MOD_FAIL_ELF;
        plan->page7_vaddr = p7_val;
    }
    if (init_count > 1u || init_bad)
        return A7C_MOD_FAIL_ELF;
    if (init_count == 1u) {
        uint32_t iok = 0;
        uint32_t iv = init_val & ~1u;
        for (uint32_t i = 0; i < plan->seg_count; i++) {
            const A7cModSeg *seg = &plan->segs[i];
            if ((seg->flags & PF_X_) && iv >= seg->vaddr &&
                iv - seg->vaddr < seg->filesz) {
                iok = 1;
                break;
            }
        }
        if (!iok)
            return A7C_MOD_FAIL_ELF;
        plan->init_vaddr = init_val;
    }
    if (hooks_count_sym > 1u || hooks_bad)
        return A7C_MOD_FAIL_ELF;
    if (hooks_count_sym == 1u) {
        if ((hooks_val & 3u) != 0u ||
            !mem_range_ok(plan, hooks_val, (uint32_t)sizeof(A7cNativeHookDef)))
            return A7C_MOD_FAIL_ELF;
        uint32_t cnt = 0;
        uint32_t rc = parse_hooks_table(pl, plan, hooks_val, &cnt);
        if (rc != A7C_MOD_OK)
            return rc;
        plan->hooks_vaddr = hooks_val;
        plan->hooks_count = cnt;
    }
    if (cmds_count_sym > 1u || cmds_bad)
        return A7C_MOD_FAIL_ELF;
    if (cmds_count_sym == 1u) {
        if ((cmds_val & 3u) != 0u ||
            !mem_range_ok(plan, cmds_val, (uint32_t)sizeof(A7cCmdDef)))
            return A7C_MOD_FAIL_ELF;
        uint32_t cnt = 0;
        uint32_t rc = parse_cmds_table(pl, plan, cmds_val, &cnt);
        if (rc != A7C_MOD_OK)
            return rc;
        plan->cmds_vaddr = cmds_val;
        plan->cmds_count = cnt;
    }
    return A7C_MOD_OK;
}

uint32_t a7c_mod_parse_file(const uint8_t *buf, uint32_t len, A7cModPlan *plan)
{
    if (!buf || !plan)
        return A7C_MOD_FAIL_ELF;
    uint8_t *z = (uint8_t *)plan;
    for (uint32_t i = 0; i < (uint32_t)sizeof(*plan); i++)
        z[i] = 0;
    uint32_t rc = check_header(buf, len);
    if (rc != A7C_MOD_OK)
        return rc;
    plan->host_abi = p32(buf + 0x0c);
    plan->flags = p32(buf + 0x18);
    plan->ram_budget = p32(buf + 0x1c);
    plan->payload_off = A7C_MOD_HDR_SIZE;
    plan->payload_size = len - A7C_MOD_HDR_SIZE;
    return parse_elf(buf, plan);
}

void a7c_mod_build_image(const uint8_t *file, const A7cModPlan *plan,
                         uint8_t *image, uint32_t base_addr)
{
    if (!file || !plan || !image)
        return;
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        const A7cModSeg *s = &plan->segs[i];
        uint32_t src = plan->payload_off + s->offset;
        uint32_t j;
        for (j = 0; j < s->memsz; j++)
            image[s->vaddr + j] = 0;
        for (j = 0; j < s->filesz; j++)
            image[s->vaddr + j] = file[src + j];
    }
    for (uint32_t i = 0; i < plan->reloc_count; i++) {
        uint32_t ro = plan->reloc_off + i * 8u;
        uint32_t r_offset = p32(file + ro);
        uint32_t w = p32(image + r_offset) + base_addr;
        w32(image + r_offset, w);
    }
}
