/* Freestanding ARM boot guard/loader for the A7C (ILCE-7C) 2.02.
 *
 * M4 scope (no injection yet):
 *   M4.1  boot.guard: 28-byte record, pending_cnt >= 2 fuse, last_stage
 *   M4.2  per-artifact exact length + CRC32, flat /setting/zvc/ install
 *   M4.3  poll /proc for im.elf, viewUnified2.so, libObj.so bases
 *   M4.4  gate_sites(): factory bytes in the av-cam image (4 windows)
 *         gate_ui():     factory bytes in viewUnified2.so (7 windows)
 *   M4.5  SIGSTOP + every-tid "State:T " poll (no ptrace)
 *   M4.6  journal (UndoWrite[24]) + reverse rollback, stay frozen on failure
 *   M4.7  atomic write: tmp(0600) -> fsync -> read back -> rename -> dir fsync
 *
 * A7C divergence from the ZV-E10 blueprint: av-cam.bin lives in the kernel
 * direct map, not in im.elf, so gate bytes are read from /dev/mem at
 * phys = VA - 0x60000000. /dev/mem is never probed with kernel VAs.
 */
#include "build/boot_cfg.h"
#include "zvc_guard.h"

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

static inline long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

/* ARM EABI pread64/pwrite64: 64-bit offset in even register pair r4:r5. */
static inline long pread64_(long fd, void *buf, u32 n, u32 off)
{
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)n;
    register long r3 __asm__("r3") = 0;
    register long r4 __asm__("r4") = (long)off;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 180; /* __NR_pread64 */
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

static inline long pwrite64_(long fd, const void *buf, u32 n, u32 off)
{
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)n;
    register long r3 __asm__("r3") = 0;
    register long r4 __asm__("r4") = (long)off;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 181; /* __NR_pwrite64 */
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

#define SYS_EXIT        1
#define SYS_READ        3
#define SYS_WRITE       4
#define SYS_OPEN        5
#define SYS_CLOSE       6
#define SYS_UNLINK      10
#define SYS_RENAME      38
#define SYS_KILL        37
#define SYS_FLOCK       143
#define SYS_FSYNC       118
#define SYS_INIT_MODULE 128
#define SYS_NANOSLEEP   162
#define SYS_GETDENTS64  217
#define SYS_CLOCK_GETTIME 263

/* M10.4: persist the look bundle across boots by feeding it to zvc_fl4's fd
 * catalog channel right after the module is resident. Same envelope as the
 * host loader (ZVLOOK01 / 20-byte header / 2156-byte entries / trailing CRC32). */
#define ZVC_LOOKS_PATH    "/setting/zvc/a7c_looks.bin"
#define ZVC_FD_LOAD       0x7E5Cu
#define ZVC_FD_CATALOG    0x7E5Eu
#define ZVC_CATALOG_COMMIT 0x100u
#define ZVC_CATALOG_ABORT  0x101u
#define ZVC_CATALOG_MATCH  0x102u
#define ZVC_LOOK_ENTRY    2156u
/* v2 entries append base/Δ1/Δ2 (48 B) after the v1 body and are fed to the
 * module as the 2096-byte ZvcLookSlotPacket24. v1 stays supported so old
 * bundles keep working. */
#define ZVC_LOOK_ENTRY_V2 2204u
#define ZVC_LOOK_MAX      18u
#define ZVC_LOOK_PKT      2048u
#define ZVC_LOOK_PKT_V2   2096u

/* v2 bundles carry base/Δ1/Δ2, so the loader also enables the module's
 * tri-group mode. This is the persistent switch: zvc_boot re-applies it on
 * every boot, and /setting/zvc/a7c.notri opts out (keeps the plain 4-route
 * mask) when the file exists. */
#define ZVC_FD_MASK       0x7E58u
#define ZVC_MASK_ROUTES   0x0Fu
#define ZVC_MASK_TRIGROUP 0x20u
#define ZVC_NOTRI_PATH    "/setting/zvc/a7c.notri"

#define ZVC_SIGSTOP 19
#define ZVC_SIGCONT 18

static long g_logfd = -1;

static u32 slen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }

static void log_s(const char *s)
{
    u32 n = slen(s);
    sc6(SYS_WRITE, 1, (long)s, n, 0, 0, 0);
    if (g_logfd >= 0)
        sc6(SYS_WRITE, g_logfd, (long)s, n, 0, 0, 0);
}

static void log_hex(u32 v)
{
    char b[11];
    b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 8; i++) {
        u32 d = (v >> (28 - 4 * i)) & 0xFu;
        b[2 + i] = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
    }
    b[10] = 0;
    log_s(b);
}

static void log_dec(u32 v)
{
    char rev[10];
    char out[11];
    int n = 0, m = 0;
    if (v == 0)
        rev[n++] = '0';
    while (v) {
        rev[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n)
        out[m++] = rev[--n];
    out[m] = 0;
    log_s(out);
}

/* P3: CLOCK_MONOTONIC in ms since kernel boot. Both the absolute start stamp
 * and the elapsed time are logged so a cold boot can be attributed to the
 * preload stall without a second (bypassed) baseline boot. */
static u32 now_ms(void)
{
    struct { long sec; long nsec; } ts;
    ts.sec = 0;
    ts.nsec = 0;
    if (sc6(SYS_CLOCK_GETTIME, 1 /* CLOCK_MONOTONIC */, (long)&ts, 0, 0, 0, 0))
        return 0;
    return (u32)(ts.sec * 1000 + ts.nsec / 1000000L);
}

static void msleep(u32 ms)
{
    struct { long sec; long nsec; } ts;
    long sec = 0;
    while (ms >= 1000u) { ms -= 1000u; sec++; }
    ts.sec = sec;
    ts.nsec = (long)(ms * 1000000u);
    sc6(SYS_NANOSLEEP, (long)&ts, 0, 0, 0, 0, 0);
}

static int memeq(const u8 *a, const u8 *b, u32 n)
{
    for (u32 i = 0; i < n; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

static void memcp(u8 *dst, const u8 *src, u32 n)
{
    for (u32 i = 0; i < n; i++) dst[i] = src[i];
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int str_contains(const char *hay, u32 hlen, const char *needle)
{
    u32 nlen = slen(needle);
    if (nlen == 0 || nlen > hlen) return 0;
    for (u32 i = 0; i + nlen <= hlen; i++) {
        u32 j = 0;
        while (j < nlen && hay[i + j] == needle[j]) j++;
        if (j == nlen) return 1;
    }
    return 0;
}

static int read_file_all(const char *path, u8 *buf, u32 max_n)
{
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd < 0)
        return (int)fd;
    u32 total = 0;
    long r = 0;
    while (total < max_n) {
        r = sc6(SYS_READ, fd, (long)(buf + total), max_n - total, 0, 0, 0);
        if (r == -4)
            continue;
        if (r <= 0)
            break;
        total += (u32)r;
    }
    if (total == max_n) {
        u8 extra;
        do {
            r = sc6(SYS_READ, fd, (long)&extra, 1, 0, 0, 0);
        } while (r == -4);
        if (r > 0)
            r = -27;
    }
    long closed = sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    if (r < 0)
        return (int)r;
    return closed < 0 ? (int)closed : (int)total;
}

static u32 udiv10(u32 n, u32 *rem)
{
    u32 q = 0;
    while (n >= 10u) { n -= 10u; q++; }
    *rem = n;
    return q;
}

static void make_proc_path(char *out, int pid, const char *suf)
{
    int i = 0;
    const char *pre = "/proc/";
    while (*pre) out[i++] = *pre++;
    char num[12];
    int k = 0;
    u32 p = (u32)pid;
    if (!p) num[k++] = '0';
    while (p) { u32 r; p = udiv10(p, &r); num[k++] = (char)('0' + r); }
    while (k) out[i++] = num[--k];
    while (*suf) out[i++] = *suf++;
    out[i] = 0;
}

static int find_im_pid(void)
{
    long fd = sc6(SYS_OPEN, (long)"/proc", 0, 0, 0, 0, 0);
    if (fd < 0) return -1;
    static u8 dbuf[4096];
    for (;;) {
        long n = sc6(SYS_GETDENTS64, fd, (long)dbuf, sizeof(dbuf), 0, 0, 0);
        if (n <= 0) break;
        long pos = 0;
        while (pos < n) {
            u16 reclen = *(u16 *)(dbuf + pos + 16);
            const char *name = (const char *)(dbuf + pos + 19);
            if (name[0] >= '1' && name[0] <= '9') {
                int pid = 0, ok = 1;
                for (int i = 0; name[i]; i++) {
                    if (name[i] < '0' || name[i] > '9') { ok = 0; break; }
                    pid = pid * 10 + (name[i] - '0');
                }
                if (ok) {
                    char p[32], comm[16];
                    make_proc_path(p, pid, "/comm");
                    int r = read_file_all(p, (u8 *)comm, 15);
                    if (r >= 6 && comm[0]=='i' && comm[1]=='m' && comm[2]=='.' &&
                        comm[3]=='e' && comm[4]=='l' && comm[5]=='f') {
                        sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
                        return pid;
                    }
                }
            }
            pos += reclen;
        }
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    return -1;
}

static u32 parse_hex_line(const char *s)
{
    u32 v = 0;
    while ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') ||
           (*s >= 'A' && *s <= 'F')) {
        v <<= 4;
        if (*s >= '0' && *s <= '9') v |= (u32)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') v |= (u32)(*s - 'a' + 10);
        else v |= (u32)(*s - 'A' + 10);
        s++;
    }
    return v;
}

static u32 find_map_base(const char *maps, u32 mlen, const char *needle, const char *perm)
{
    u32 i = 0;
    while (i < mlen) {
        u32 ls = i;
        while (i < mlen && maps[i] != '\n') i++;
        u32 ll = i - ls;
        if (i < mlen) i++;
        if (str_contains(maps + ls, ll, needle) &&
            (!perm || str_contains(maps + ls, ll, perm)))
            return parse_hex_line(maps + ls);
    }
    return 0;
}

static u32 find_preload_base(const char *maps, u32 size)
{
    static const char path[] = " " ZVC_PRELOAD_PATH;
    for (u32 start = 0, end = 0; end < size; start = ++end) {
        while (end < size && maps[end] != '\n')
            end++;
        u32 length = end - start;
        if (length >= sizeof(path) - 1 &&
            memeq((const u8 *)(maps + end - sizeof(path) + 1),
                  (const u8 *)path, sizeof(path) - 1) &&
            str_contains(maps + start, length, " r-xp 00000000 "))
            return parse_hex_line(maps + start);
    }
    return 0;
}

static int mem_rd(long mfd, u32 addr, u8 *buf, u32 n)
{
    return pread64_(mfd, buf, n, addr) == (long)n ? 0 : -1;
}

/* Chunked so any payload size works: the panel blob is 8600 B and an 8 KiB
 * read-back buffer used to reject it with -2, which also made rollback of the
 * journaled copy fail and left the UI frozen. */
static int mem_wr_verify(long mfd, u32 addr, const u8 *buf, u32 n)
{
    static u8 back[1024];
    for (u32 done = 0; done < n; ) {
        u32 m = n - done;
        if (m > sizeof(back))
            m = sizeof(back);
        if (pwrite64_(mfd, buf + done, m, addr + done) != (long)m) return -1;
        if (pread64_(mfd, back, m, addr + done) != (long)m) return -3;
        if (!memeq(back, buf + done, m)) return -4;
        done += m;
    }
    return 0;
}

/* ---- M4.2: artifact validation (exact length + CRC32) ---- */

static u8 modbuf[ZVC_KO_SIZE + 1u];
/* page7 shim bundle: five region images concatenated in manifest order. */
static u8 p7_img[ZVC_P7_SIZE + 1u];
static u8 view_img[ZVC_VIEW_SIZE + 1u];

static int check_image(const char *path, u8 *buf, u32 len, u32 crc)
{
    int n = read_file_all(path, buf, len);
    if (n == -27) {
        log_s(path); log_s(": file exceeds expected size "); log_hex(len); log_s("\n");
        return n;
    }
    if (n < 0) {
        log_s(path); log_s(": read failed, errno "); log_hex((u32)-n); log_s("\n");
        return n;
    }
    if ((u32)n != len) {
        log_s(path); log_s(": size "); log_hex((u32)n);
        log_s(", expected "); log_hex(len); log_s("\n");
        return -22;
    }
    u32 observed = zvc_crc32(buf, len);
    if (observed == crc)
        return 0;
    log_s(path); log_s(": CRC "); log_hex(observed);
    log_s(", expected "); log_hex(crc); log_s("\n");
    return -22;
}

static int load_images(void)
{
    const char *module = "/setting/zvc/zvc_fl4.ko";
    const char *menu = "/setting/zvc/page7.bin";
    const char *view = "/setting/zvc/lut_view.bin";

    if (!ZVC_PAYLOAD_READY) {
        log_s("M4: no release payload linked\n");
        return -2;
    }
    int rc = check_image(module, modbuf, ZVC_KO_SIZE, ZVC_KO_CRC);
    if (!rc)
        rc = check_image(menu, p7_img, ZVC_P7_SIZE, ZVC_P7_CRC);
    if (!rc)
        rc = check_image(view, view_img, ZVC_VIEW_SIZE, ZVC_VIEW_CRC);
    if (rc == -2) {
        log_s(module); log_s(": missing\n");
    }
    return rc;
}

/* ---- M4.7: atomic write (tmp -> fsync -> readback -> rename -> dir fsync) ---- */

static int sync_directory(const char *dir)
{
    long fd = sc6(SYS_OPEN, (long)dir, 0x4000, 0, 0, 0, 0); /* O_DIRECTORY */
    if (fd < 0)
        return (int)fd;
    long rc = sc6(SYS_FSYNC, fd, 0, 0, 0, 0, 0);
    long closed = sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    return rc ? (int)rc : (int)closed;
}

static int atomic_write_verified(const char *path, const char *tmp,
                                 const u8 *buf, u32 n, const char *dir)
{
    u8 back[64];
    if (!n || n > sizeof(back))
        return -22;
    long fd = sc6(SYS_OPEN, (long)tmp, 0x241, 0600, 0, 0, 0); /* O_WRONLY|O_CREAT|O_TRUNC */
    if (fd < 0)
        return (int)fd;
    u32 wrote = 0;
    while (wrote < n) {
        long w = sc6(SYS_WRITE, fd, (long)(buf + wrote), n - wrote, 0, 0, 0);
        if (w == -4)
            continue;
        if (w <= 0)
            break;
        wrote += (u32)w;
    }
    int failed = wrote != n || sc6(SYS_FSYNC, fd, 0, 0, 0, 0, 0);
    failed |= sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0) != 0;
    if (!failed && read_file_all(tmp, back, n) == (int)n && memeq(back, buf, n) &&
        !sync_directory(dir) &&
        !sc6(SYS_RENAME, (long)tmp, (long)path, 0, 0, 0, 0))
        return sync_directory(dir);
    sc6(SYS_UNLINK, (long)tmp, 0, 0, 0, 0, 0);
    return -5;
}

static int file_exists(const char *path)
{
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd >= 0) { sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0); return 1; }
    return 0;
}

/* ---- M4.1: boot.guard ---- */

static void guard_read(ZvcBootGuard *g)
{
    u8 raw[sizeof(ZvcBootGuard)];
    if (read_file_all(ZVC_GUARD_PATH, raw, sizeof(raw)) == (int)sizeof(raw)) {
        memcp((u8 *)g, raw, sizeof(raw));
        if (zvc_guard_valid(g))
            return;
    }
    zvc_guard_init(g);
}

static int guard_save(ZvcBootGuard *g)
{
    zvc_guard_seal(g);
    return atomic_write_verified(ZVC_GUARD_PATH, ZVC_GUARD_TMP,
                                 (const u8 *)g, (u32)sizeof(*g), ZVC_PERSIST_DIR);
}

/* ---- M4.6: undo journal + reverse rollback ---- */

/* page7 injection needs 21 entries: 5 shard regions + P7Cfg + 2 rect slots +
 * panel blob + 5 panel stubs + 2 LvState words + setText + CautionConfig +
 * 3 view hooks. Byte total is 15297 (6661 shim + 8508 panel + 128 wired). */
#define ZVC_JOURNAL_ENTRIES 24u
#define ZVC_JOURNAL_BYTES 24576u

typedef struct {
    u32 va, n, offset;
} UndoWrite;

static UndoWrite undo[ZVC_JOURNAL_ENTRIES];
static u8 original[ZVC_JOURNAL_BYTES];
static u32 undo_count, undo_bytes;

static void journal_reset(void)
{
    undo_count = 0;
    undo_bytes = 0;
}

static int journal_write(long fd, u32 va, const u8 *buf, u32 n)
{
    if (undo_count >= ZVC_JOURNAL_ENTRIES || n > ZVC_JOURNAL_BYTES - undo_bytes ||
        mem_rd(fd, va, original + undo_bytes, n))
        return -5;
    undo[undo_count].va = va;
    undo[undo_count].n = n;
    undo[undo_count].offset = undo_bytes;
    undo_count++;
    undo_bytes += n;
    return mem_wr_verify(fd, va, buf, n);
}

#if ZVC_HAVE_INJECT
#include "build/ui_plan.h"

/* A09: cold-boot injection of the page7 shim (five sharded holes) and the LUT
 * view panel into the frozen im.elf. Every write goes through the journal, so
 * a failed step hands the exact pre-image back to rollback(). All holes are
 * zero-filled dead space in the shipped viewUnified2.so and every hook window
 * still holds the stock bytes, both re-checked at run time before any write. */

static u32 g_ui_view;
static u32 g_ui_touched;

static int region_zero(long fd, u32 va, u32 n)
{
    static u8 chunk[128];
    for (u32 done = 0; done < n; ) {
        u32 m = n - done;
        if (m > sizeof(chunk))
            m = sizeof(chunk);
        if (mem_rd(fd, va + done, chunk, m))
            return -1;
        for (u32 i = 0; i < m; i++)
            if (chunk[i])
                return 0;
        done += m;
    }
    return 1;
}

static int region_zero_fill(long fd, u32 va, u32 n)
{
    static const u8 zero[128];
    for (u32 done = 0; done < n; ) {
        u32 m = n - done;
        if (m > sizeof(zero))
            m = sizeof(zero);
        if (mem_wr_verify(fd, va + done, zero, m))
            return -1;
        done += m;
    }
    return 0;
}

static u32 rd32(const u8 *p, u32 off)
{
    return (u32)p[off] | (u32)p[off + 1] << 8 | (u32)p[off + 2] << 16 |
           (u32)p[off + 3] << 24;
}

static void wr32(u8 *p, u32 off, u32 v)
{
    p[off] = (u8)v;
    p[off + 1] = (u8)(v >> 8);
    p[off + 2] = (u8)(v >> 16);
    p[off + 3] = (u8)(v >> 24);
}

/* Longest hook window we install is 16 B (set_root). */
static int window_is(long fd, u32 va, const u8 *stock, u32 n)
{
    static u8 w[16];
    if (n > sizeof(w) || mem_rd(fd, va, w, n))
        return 0;
    return memeq(w, stock, n);
}

static int inject_ui(long fd, u32 view, u32 libobj)
{
    u8 cfg[ZVC_UI_P7_CFG_LEN];
    u8 word[4];

    if (view != ZVC_UI_VIEW_BASE_EXPECT) {
        log_s("ui inject: view base "); log_hex(view);
        log_s(" != "); log_hex(ZVC_UI_VIEW_BASE_EXPECT); log_s(", skipped\n");
        return 1;
    }
    /* Every baked absolute target (open_view, LvState, reload) and the setText
     * entry offset below assume this libObj base. */
    if (libobj != ZVC_UI_LIB_OBJ_BASE_EXPECT) {
        log_s("ui inject: libObj base "); log_hex(libobj);
        log_s(" != "); log_hex(ZVC_UI_LIB_OBJ_BASE_EXPECT); log_s(", skipped\n");
        return 1;
    }
    u32 vbase = view + ZVC_UI_CAVE_VIEW;
    u32 ebase = libobj + ZVC_UI_SETTEXT_ENTRY_OFF;

    /* Any non-stock byte means the window was already patched (or a stale
     * image is resident): skip the whole UI injection rather than stack hooks. */
    if (!window_is(fd, ebase, zvc_ui_settext_orig, ZVC_UI_SETTEXT_LEN) ||
        !window_is(fd, ZVC_UI_P7_CC_VA, zvc_p7_cc_stock, ZVC_UI_P7_CC_LEN)) {
        log_s("ui inject: setText/CautionConfig window is not stock, skipped\n");
        return 1;
    }
    for (u32 i = 0; i < ZVC_UI_P7_HOOK_COUNT; i++) {
        const ZvcP7Hook *h = &zvc_p7_hooks[i];
        if (!window_is(fd, view + h->off, h->stock, h->n)) {
            log_s("ui inject: "); log_s(h->name);
            log_s(" window is not stock, skipped\n");
            return 1;
        }
    }
    /* All dead space must still be zero: the five shard holes, the two rect
     * slots and the panel cave. */
    for (u32 i = 0; i < ZVC_UI_P7_REGION_COUNT; i++) {
        const ZvcP7Region *r = &zvc_p7_regions[i];
        if (region_zero(fd, view + r->off, r->hole) != 1) {
            log_s("ui inject: "); log_s(r->name);
            log_s(" hole is not zero, skipped\n");
            return 1;
        }
    }
    for (u32 i = 0; i < ZVC_UI_P7_RECT_COUNT; i++) {
        if (region_zero(fd, view + zvc_p7_rects[i].off,
                        zvc_p7_rects[i].n) != 1) {
            log_s("ui inject: rect slot is not zero, skipped\n");
            return 1;
        }
    }
    if (region_zero(fd, vbase, ZVC_UI_VIEW_LEN) != 1) {
        log_s("ui inject: panel cave is not zero, skipped\n");
        return 1;
    }

    g_ui_view = view;
    g_ui_touched = 1;

    /* 1) page7 shim: one slice per hole. The bundle is fixed-VA ET_EXEC linked
     *    at the hole VAs, so no relocation is applied here. */
    for (u32 i = 0; i < ZVC_UI_P7_REGION_COUNT; i++) {
        const ZvcP7Region *r = &zvc_p7_regions[i];
        if (journal_write(fd, view + r->off, p7_img + r->img_off, r->n))
            return -1;
    }
    /* 2) P7Cfg: the magic is compiled into rd, the five runtime pointers are
     *    filled here before anything can read them. */
    wr32(cfg, 0, ZVC_UI_P7_CFG_OPEN_VIEW);
    wr32(cfg, 4, ZVC_UI_P7_CFG_LV_VA);
    wr32(cfg, 8, ZVC_UI_P7_CFG_PATCH_ROWS);
    wr32(cfg, 12, ZVC_UI_P7_CFG_ARMED_OFF);
    wr32(cfg, 16, ZVC_UI_P7_CFG_RELOAD);
    if (journal_write(fd, view + ZVC_UI_P7_CFG_OFF + 4, cfg, ZVC_UI_P7_CFG_LEN))
        return -1;
    /* 3) tab-row layout slots the stock build never fills. */
    for (u32 i = 0; i < ZVC_UI_P7_RECT_COUNT; i++) {
        if (journal_write(fd, view + zvc_p7_rects[i].off,
                          zvc_p7_rects[i].bytes, zvc_p7_rects[i].n))
            return -1;
    }
    /* 4) LUT panel blob, its five entry stubs and the LvState seed. */
    if (journal_write(fd, vbase, view_img, ZVC_UI_VIEW_LEN))
        return -1;
    for (u32 i = 0; i < ZVC_UI_VIEW_PATCH_COUNT; i++) {
        const ZvcUiViewPatch *p = &zvc_ui_view_patches[i];
        if (journal_write(fd, view + p->off, p->bytes, p->n))
            return -1;
    }
    wr32(word, 0, 1u);
    if (journal_write(fd, vbase + ZVC_UI_LV_ACTIVE_OFF, word, 4))
        return -1;
    wr32(word, 0, ZVC_UI_LV_NUM_SLOTS);
    if (journal_write(fd, vbase + ZVC_UI_LV_NUM_SLOTS_OFF, word, 4))
        return -1;
    /* 5) Private resids only render through the setText stub, so it lands
     *    before the rows can be built. */
    if (journal_write(fd, ebase, zvc_ui_settext_patch, ZVC_UI_SETTEXT_LEN))
        return -1;
    /* 6) CautionConfig delayed commit, then the hook table in order; set_root
     *    is last because raising the tab count is what walks the new widgets. */
    if (journal_write(fd, ZVC_UI_P7_CC_VA, zvc_p7_cc_patch, ZVC_UI_P7_CC_LEN))
        return -1;
    for (u32 i = 0; i < ZVC_UI_P7_HOOK_COUNT; i++) {
        const ZvcP7Hook *h = &zvc_p7_hooks[i];
        if (journal_write(fd, view + h->off, h->patch, h->n))
            return -1;
    }
    log_s("ui inject: page7 shim + panel + setText installed\n");
    return 0;
}
#endif

static int rollback(long fd)
{
    int failed = 0;
    /* Restore every attempted write, including a short write. */
    while (undo_count) {
        const UndoWrite *w = &undo[--undo_count];
        if (mem_wr_verify(fd, w->va, original + w->offset, w->n))
            failed = 1;
    }
#if ZVC_HAVE_INJECT
    /* Every hole is verified all-zero before injection, so force them back to
     * zero even if one of the writes never reached the journal. */
    if (g_ui_touched) {
        for (u32 i = 0; i < ZVC_UI_P7_REGION_COUNT; i++)
            if (region_zero_fill(fd, g_ui_view + zvc_p7_regions[i].off,
                                 zvc_p7_regions[i].hole))
                failed = 1;
        if (region_zero_fill(fd, g_ui_view + ZVC_UI_CAVE_VIEW, ZVC_UI_VIEW_LEN))
            failed = 1;
        g_ui_touched = 0;
    }
#endif
    return failed;
}

/* ---- M4.4: factory-byte gates in the av-cam kernel image ---- */

static long g_devmem = -1;

static int dev_mem_open(void)
{
    g_devmem = sc6(SYS_OPEN, (long)"/dev/mem", 0, 0, 0, 0, 0);
    return g_devmem < 0 ? -1 : 0;
}

static int phys_rd(u32 va, u8 *buf, u32 n)
{
    if (g_devmem < 0)
        return -1;
    u32 phys = va - ZVC_IMG_PHYS_DELTA;
    return pread64_(g_devmem, buf, n, phys) == (long)n ? 0 : -1;
}

static int gate_sites(void)
{
    u8 cur[16];
    for (u32 i = 0; i < ZVC_GATE_COUNT; i++) {
        const ZvcGateSite *g = &zvc_gates[i];
        if (g->n > sizeof(cur))
            return -22;
        if (phys_rd(g->va, cur, g->n) || !memeq(cur, g->bytes, g->n)) {
            log_s("gate "); log_s(g->name); log_s(" mismatch @ "); log_hex(g->va);
            log_s("\n");
            return -22;
        }
    }
    return 0;
}

/* UI hook windows live in viewUnified2.so (process image), so they are read
 * through /proc/<pid>/mem at the runtime view base. A mismatch only disables
 * the menu/panel injection: the imaging pipelines stay usable. */
static int gate_ui(long mfd, u32 view)
{
    u8 cur[16];
    int bad = 0;
    for (u32 i = 0; i < ZVC_UI_GATE_COUNT; i++) {
        const ZvcUiGateSite *g = &zvc_ui_gates[i];
        if (g->n > sizeof(cur) || mem_rd(mfd, view + g->off, cur, g->n) ||
            !memeq(cur, g->bytes, g->n)) {
            log_s("ui gate "); log_s(g->name); log_s(" mismatch or unreadable @ ");
            log_hex(view + g->off); log_s("\n");
            bad++;
        }
    }
    return bad;
}

/* ---- M4.5: freeze and confirm every thread is stopped ---- */

static int stop_status(int tid)
{
    char path[32];
    u8 status[4096];
    make_proc_path(path, tid, "/status");
    int n = read_file_all(path, status, sizeof(status));
    if (n < 0)
        return n;
    return str_contains((const char *)status, (u32)n, "State:\tT ");
}

static int all_threads_stopped(int pid)
{
    char path[32];
    make_proc_path(path, pid, "/task");
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd < 0)
        return 0;
    static u8 buffer[4096];
    int seen = 0, stopped = 1;
    while (stopped) {
        long n = sc6(SYS_GETDENTS64, fd, (long)buffer, sizeof(buffer), 0, 0, 0);
        if (n <= 0) {
            stopped = n == 0;
            break;
        }
        for (long pos = 0; pos + 20 <= n;) {
            u32 reclen = (u32)buffer[pos + 16] | (u32)buffer[pos + 17] << 8;
            if (reclen < 20 || pos + (long)reclen > n) {
                stopped = 0;
                break;
            }
            int tid = 0;
            for (u32 i = 19; i < reclen && buffer[pos + i] >= '0' && buffer[pos + i] <= '9'; i++)
                tid = tid * 10 + buffer[pos + i] - '0';
            if (tid) {
                seen = 1;
                if (stop_status(tid) != 1) {
                    stopped = 0;
                    break;
                }
            }
            pos += (long)reclen;
        }
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    return seen && stopped;
}

/* ---- M5: hand zvc_fl4.ko to the kernel (already validated into modbuf) ---- */

static int module_present(void)
{
    static u8 mbuf[4096];
    int n = read_file_all("/proc/modules", mbuf, sizeof(mbuf));
    if (n <= 0)
        return 0;
    return str_contains((const char *)mbuf, (u32)n, "zvc_fl4 ");
}

/* ui_ok == 0 means the 7 UI windows match factory bytes, so menus/panel may be
 * installed; otherwise injection must skip the UI and keep imaging only.
 * M5 only auto-loads the pass-through module; menu/panel blobs land later. */
static int install_payload(long fd, u32 view, u32 libobj, int ui_ok)
{
    static const char no_args[] = "";
    (void)fd; (void)view; (void)libobj; (void)ui_ok;

    if (module_present()) {
        log_s("zvc_fl4 already loaded\n");
        return 0;
    }
    long rc = sc6(SYS_INIT_MODULE, (long)modbuf, (long)ZVC_KO_SIZE,
                  (long)no_args, 0, 0, 0);
    if (rc < 0) {
        log_s("init_module failed, errno "); log_hex((u32)-rc); log_s("\n");
        return -1;
    }
    if (!module_present()) {
        log_s("init_module returned 0 but zvc_fl4 is absent\n");
        return -1;
    }
    log_s("zvc_fl4 loaded, gate sites patched\n");
    return 0;
}

/* Best-effort: a missing or corrupt bundle must never block boot, so failures
 * only log. The module seals the catalog after the first commit, so a second
 * boot-time feed in the same boot is rejected and reported as sealed. */
#if ZVC_HAVE_INJECT
/* Number of visible rows includes the leading "off" row. Keep the panel in
 * sync with what the module can actually select: 1 row without a bundle. */
static void set_ui_slots(long mfd, u32 view, u32 slots)
{
    u8 word[4];
    wr32(word, 0, slots);
    if (mem_wr_verify(mfd, view + ZVC_UI_CAVE_VIEW + ZVC_UI_LV_NUM_SLOTS_OFF,
                      word, 4))
        log_s("ui slots: write failed\n");
    else {
        log_s("ui slots="); log_hex(slots); log_s("\n");
    }
}

/* The release blob ships with an empty name table; write the installed
 * bundle's names into the panel state at boot so the title follows the
 * filter config without rebuilding the panel. Hot-imported bundles only
 * take effect after they are persisted and the camera restarts. */
static void feed_names(long mfd, u32 view, u32 cnt, u32 esz, const u8 *bundle)
{
    u8 row[ZVC_UI_LV_NAMES_STRIDE];
    u32 base = view + ZVC_UI_CAVE_VIEW + ZVC_UI_LV_NAMES_OFF;
    u32 written = 0;

    if (esz < 96u)
        return;
    for (u32 i = 1u; i < ZVC_UI_LV_NAMES_COUNT && i <= cnt; i++) {
        const u8 *name = bundle + 20u + (i - 1u) * esz + 32u;
        u32 len = 0, cut;
        while (len < 63u && name[len])
            len++;
        cut = len;
        if (cut > ZVC_UI_LV_NAMES_STRIDE - 1u) {
            cut = ZVC_UI_LV_NAMES_STRIDE - 1u;
            /* keep whole UTF-8 characters: drop a partial trailing char */
            while (cut > 0u && (name[cut] & 0xC0u) == 0x80u)
                cut--;
            if (cut > 0u && name[cut] >= 0xC0u)
                cut--;
        }
        if (!cut)
            continue;
        for (u32 k = 0; k < ZVC_UI_LV_NAMES_STRIDE; k++)
            row[k] = k < cut ? name[k] : 0u;
        if (mem_wr_verify(mfd, base + i * ZVC_UI_LV_NAMES_STRIDE, row,
                          ZVC_UI_LV_NAMES_STRIDE))
            break;
        written++;
    }
    log_s("names loaded="); log_hex(written); log_s("\n");
}
#endif

/* Persist the v2 tri-group mode across boots: the module starts with the
 * four route bits only, so after a v2 catalog is live we set the extra bit
 * through the fd channel.  /setting/zvc/a7c.notri turns the tri-group off
 * without downgrading the bundle (the base look still renders). */
static void apply_trigroup_switch(int v2)
{
    if (!v2)
        return;
    u8 probe;
    int opt_out = read_file_all(ZVC_NOTRI_PATH, &probe, 1) >= 0;
    u32 mask = opt_out ? ZVC_MASK_ROUTES
                       : (ZVC_MASK_ROUTES | ZVC_MASK_TRIGROUP);
    if (sc6(SYS_WRITE, ZVC_FD_MASK, 0, (long)mask, 0, 0, 0)) {
        log_s("catalog: mask write failed\n");
        return;
    }
    log_s("catalog: mask=");
    log_hex(mask);
    log_s(opt_out ? " (trigroup off)\n" : " (trigroup on)\n");
}

/* Catalog identity. The bundle's trailing CRC32 is content independent: every
 * entry ends with its own CRC, so the CRC residue only depends on the header
 * (v1/18 slots -> 0x5c6715ff, v2/18 -> 0xbf02c312, regardless of content).
 * Derive the digest from the header fields plus each entry's stored CRC word
 * instead, so a repacked look set no longer MATCHes the committed one.
 * Extra cost per import: 12 + 4*cnt bytes of CRC (84 B for 18 slots). */
static u32 looks_digest(const u8 *looks, u32 cnt, u32 esz)
{
    u8 buf[12u + 4u * ZVC_LOOK_MAX];
    memcp(buf, looks + 8u, 12u);
    for (u32 i = 0; i < cnt; i++)
        memcp(buf + 12u + 4u * i, looks + 20u + i * esz + esz - 4u, 4u);
    return zvc_crc32(buf, 12u + 4u * cnt);
}

static void feed_catalog(long mfd, u32 view, int ui_injected)
{
    static u8 looks[65536];
    static u8 pkt[ZVC_LOOK_PKT_V2];
    static const char magic[8] = {'Z','V','L','O','O','K','0','1'};
#if !ZVC_HAVE_INJECT
    (void)mfd; (void)view; (void)ui_injected;
#endif

    int n = read_file_all(ZVC_LOOKS_PATH, looks, sizeof(looks));
    if (n <= 0) {
        log_s("catalog: no bundle\n");
#if ZVC_HAVE_INJECT
        if (ui_injected)
            set_ui_slots(mfd, view, 1u);
#endif
        return;
    }
    for (int i = 0; i < 8; i++) {
        if (looks[i] != (u8)magic[i]) {
            log_s("catalog: bad magic\n");
#if ZVC_HAVE_INJECT
            if (ui_injected)
                set_ui_slots(mfd, view, 1u);
#endif
            return;
        }
    }
    u32 ver = rd32(looks, 8), cnt = rd32(looks, 12), esz = rd32(looks, 16);
    int v2 = (ver == 2u && esz == ZVC_LOOK_ENTRY_V2);
    if (!((ver == 1u && esz == ZVC_LOOK_ENTRY) || v2) ||
        cnt == 0u || cnt > ZVC_LOOK_MAX || (u32)n != 20u + cnt * esz + 4u) {
        log_s("catalog: bad header\n");
#if ZVC_HAVE_INJECT
        if (ui_injected)
            set_ui_slots(mfd, view, 1u);
#endif
        return;
    }
    if (zvc_crc32(looks, (u32)n - 4u) != rd32(looks, (u32)n - 4u)) {
        log_s("catalog: bad crc\n");
#if ZVC_HAVE_INJECT
        if (ui_injected)
            set_ui_slots(mfd, view, 1u);
#endif
        return;
    }
#if ZVC_HAVE_INJECT
    if (ui_injected) {
        u32 rows = cnt + 1u;
        if (rows > ZVC_UI_LV_NUM_SLOTS)
            rows = ZVC_UI_LV_NUM_SLOTS;
        set_ui_slots(mfd, view, rows);
        feed_names(mfd, view, cnt, esz, looks);
    }
#endif
    u32 digest = looks_digest(looks, cnt, esz);
    if (!sc6(SYS_WRITE, ZVC_FD_CATALOG, (long)digest, ZVC_CATALOG_MATCH, 0, 0, 0)) {
        log_s("catalog: already matches\n");
        apply_trigroup_switch(v2);
        return;
    }
    if (sc6(SYS_WRITE, ZVC_FD_CATALOG, 0, (long)cnt, 0, 0, 0)) {
        log_s("catalog: sealed or busy\n");
        return;
    }
    u32 loaded = 0;
    u32 plen = v2 ? ZVC_LOOK_PKT_V2 : ZVC_LOOK_PKT;
    for (u32 i = 0; i < cnt; i++) {
        const u8 *e = looks + 20u + i * esz;
        if (zvc_crc32(e, esz - 4u) != rd32(e, esz - 4u))
            continue;
        for (u32 k = 0; k < plen; k++)
            pkt[k] = 0;
        wr32(pkt, 0, i);                                   /* slot_idx */
        wr32(pkt, 4, (rd32(e, 100u) & 1u) ? 1u : 0u);      /* grid_enabled */
        memcp(pkt + 8, e + 112u, 18u);                      /* matrix */
        memcp(pkt + 26, e + 132u, 16u);                     /* coef */
        memcp(pkt + 44, e + 148u, 384u);                    /* gamma96 */
        memcp(pkt + 428, e + 532u, 1620u);                  /* grid1620 */
        if (v2)
            memcp(pkt + 2048u, e + 2152u, 48u);             /* base/Δ1/Δ2 */
        if (sc6(SYS_WRITE, ZVC_FD_LOAD, (long)pkt, (long)plen, 0, 0, 0))
            break;
        loaded++;
    }
    log_s("catalog loaded="); log_hex(loaded); log_s("\n");
    if (loaded == cnt &&
        !sc6(SYS_WRITE, ZVC_FD_CATALOG, (long)digest, ZVC_CATALOG_COMMIT, 0, 0, 0)) {
        apply_trigroup_switch(v2);
        return;
    }
    sc6(SYS_WRITE, ZVC_FD_CATALOG, 0, ZVC_CATALOG_ABORT, 0, 0, 0);
    log_s("catalog: commit failed\n");
}

static int activate(int pid, u32 view, u32 libobj, ZvcBootGuard *guard)
{
    journal_reset();

    guard->pending_cnt++;
    guard->last_stage = 1u;
    if (guard_save(guard)) {
        log_s("could not save boot.guard before activation\n");
        return 1;
    }
    if (sc6(SYS_KILL, pid, ZVC_SIGSTOP, 0, 0, 0, 0)) {
        log_s("SIGSTOP failed\n");
        return 1;
    }

    int frozen = 0;
    for (int i = 0; i < 30 && !frozen; i++) {
        frozen = all_threads_stopped(pid);
        if (!frozen)
            msleep(20);
    }
    if (!frozen) {
        /* Nothing was written yet, so resuming cannot expose a half patch. */
        log_s("threads did not reach State:T; resuming\n");
        sc6(SYS_KILL, pid, ZVC_SIGCONT, 0, 0, 0, 0);
        return 1;
    }

    char memp[32];
    make_proc_path(memp, pid, "/mem");
    long fd = sc6(SYS_OPEN, (long)memp, 2, 0, 0, 0, 0); /* O_RDWR */
    /* main() closes /dev/mem after the pre-check, so the frozen re-check
     * must reopen it instead of reading through a -1 fd. */
    int reopen = dev_mem_open();
    int rc = 1;
    if (fd < 0) {
        log_s("im.elf mem unavailable\n");
    } else if (reopen) {
        log_s("/dev/mem reopen failed under freeze\n");
    } else if (gate_sites()) {
        log_s("gate recheck failed under freeze\n");
    } else {
        int ui_bad = gate_ui(fd, view);
        if (ui_bad) {
            log_s("ui gates failed under freeze: "); log_hex((u32)ui_bad);
            log_s(" of "); log_hex((u32)ZVC_UI_GATE_COUNT);
            log_s(", imaging only\n");
        }
        rc = 0;
        int ui_injected = 0;
#if ZVC_HAVE_INJECT
        if (!ui_bad) {
            int inj = inject_ui(fd, view, libobj);
            if (inj < 0) {
                log_s("ui injection failed\n");
                rc = 1;
            } else if (inj > 0) {
                log_s("ui injection skipped\n");
            } else {
                ui_injected = 1;
            }
        }
#endif
        if (!rc)
            rc = install_payload(fd, view, libobj, ui_bad == 0);
        if (!rc)
            feed_catalog(fd, view, ui_injected);
        if (!rc) {
            guard->last_stage = 0xFFu;
            guard->pending_cnt = 0u;
            rc = guard_save(guard) ? 1 : 0;
        }
    }
    if (g_devmem >= 0) {
        sc6(SYS_CLOSE, g_devmem, 0, 0, 0, 0, 0);
        g_devmem = -1;
    }
    if (rc) {
        if (fd < 0 || rollback(fd)) {
            log_s("rollback could not be verified; UI remains stopped\n");
            return 2; /* deliberately no SIGCONT */
        }
        log_s("release installation failed; stock UI restored\n");
    }
    if (sc6(SYS_KILL, pid, ZVC_SIGCONT, 0, 0, 0, 0))
        return 2;
    log_s(rc ? "stock UI resumed\n" : "release active\n");
    return rc;
}

/* ---- L2 self test: guard, atomic write, journal rollback ---- */

static int run_selftest(void)
{
    ZvcBootGuard g;
    zvc_guard_init(&g);
    if (!zvc_guard_valid(&g) || zvc_guard_should_skip(&g))
        return 1;
    g.pending_cnt = ZVC_GUARD_MAX_PENDING;
    zvc_guard_seal(&g);
    if (!zvc_guard_should_skip(&g))
        return 2;
    g.pending_cnt = 0;
    g.disabled = 1u;
    zvc_guard_seal(&g);
    if (!zvc_guard_should_skip(&g))
        return 3;
    zvc_guard_init(&g);
    g.crc32 ^= 1u;
    if (zvc_guard_valid(&g) || zvc_guard_should_skip(&g))
        return 4;
    log_s("selftest: guard layout + pending fuse ok\n");

    zvc_guard_init(&g);
    if (atomic_write_verified("/tmp/zvc_guard.selftest", "/tmp/zvc_guard.selftest.new",
                              (const u8 *)&g, (u32)sizeof(g), "/tmp"))
        return 5;
    ZvcBootGuard back;
    if (read_file_all("/tmp/zvc_guard.selftest", (u8 *)&back, sizeof(back)) != (int)sizeof(back) ||
        !memeq((const u8 *)&back, (const u8 *)&g, sizeof(g)) || !zvc_guard_valid(&back))
        return 6;
    sc6(SYS_UNLINK, (long)"/tmp/zvc_guard.selftest", 0, 0, 0, 0, 0);
    log_s("selftest: atomic write + readback ok\n");

    static u8 probe[16] = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f
    };
    u8 saved[16], patched[16];
    memcp(saved, probe, sizeof(probe));
    for (u32 i = 0; i < sizeof(patched); i++)
        patched[i] = (u8)(0xA0u + i);

    long fd = sc6(SYS_OPEN, (long)"/proc/self/mem", 2, 0, 0, 0, 0);
    if (fd < 0)
        return 7;
    journal_reset();
    u32 addr = (u32)(uintptr_t)probe;
    if (journal_write(fd, addr, patched, sizeof(patched)) ||
        !memeq(probe, patched, sizeof(probe))) {
        sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
        return 8;
    }
    if (rollback(fd) || !memeq(probe, saved, sizeof(probe))) {
        sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
        return 9;
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    log_s("selftest: journal write/rollback ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    int recon = argc > 1 && streq(argv[1], "--recon");
    int selftest = argc > 1 && streq(argv[1], "--selftest");

    long lock = sc6(SYS_OPEN, (long)"/tmp/zvc.boot.lock", 0x42, 0600, 0, 0, 0);
    if (lock < 0 || sc6(SYS_FLOCK, lock, 6, 0, 0, 0, 0))
        return 1;
    g_logfd = sc6(SYS_OPEN, (long)ZVC_LOG_PATH, 0x241, 0644, 0, 0, 0);

    if (selftest)
        return run_selftest();

    u32 t0 = now_ms();
    log_s("boot start t="); log_dec(t0); log_s("ms\n");

    if (!recon && file_exists(ZVC_DISABLE_PATH)) {
        log_s("disabled by " ZVC_DISABLE_PATH "\n");
        return 0;
    }

    ZvcBootGuard guard;
    guard_read(&guard);
    if (!recon && zvc_guard_should_skip(&guard)) {
        log_s("boot.guard blocks activation, pending "); log_hex(guard.pending_cnt);
        log_s(", disabled "); log_hex(guard.disabled); log_s("\n");
        return 0;
    }

    int have_images = 0;
    if (ZVC_PAYLOAD_READY) {
        if (!load_images()) {
            log_s("verified install /setting/zvc/\n");
            have_images = 1;
        } else {
            log_s("payload set present but failed validation\n");
        }
    } else {
        log_s("M4: no release payload linked\n");
    }

    if (!have_images && !recon)
        return 0;

    static char maps[131072];
    int pid = -1;
    u32 view = 0, libobj = 0, preload = 0;
    for (int i = 0; i < 40; i++) {
        pid = find_im_pid();
        if (pid > 0) {
            char path[32];
            make_proc_path(path, pid, "/maps");
            int size = read_file_all(path, (u8 *)maps, sizeof(maps));
            if (size > 0) {
                view = find_map_base(maps, (u32)size, ZVC_LIB_VIEW, "r-xp");
                libobj = find_map_base(maps, (u32)size, ZVC_LIB_OBJ, "r-xp");
                preload = find_preload_base(maps, (u32)size);
                if (view && libobj)
                    break;
            }
        }
        msleep(500);
    }
    if (pid <= 0) {
        log_s("im.elf process not found\n");
        return 1;
    }
    log_s("im.elf pid "); log_hex((u32)pid);
    log_s(" view "); log_hex(view);
    log_s(" libObj "); log_hex(libobj);
    log_s(" preload "); log_hex(preload); log_s("\n");
    if (!view || !libobj) {
        log_s("UI library mappings unavailable\n");
        return 1;
    }

    if (dev_mem_open()) {
        log_s("/dev/mem open failed\n");
        return 1;
    }
    int gates = gate_sites();
    sc6(SYS_CLOSE, g_devmem, 0, 0, 0, 0, 0);
    g_devmem = -1;
    if (gates)
        return 1;
    log_s("gate_sites ok, "); log_hex((u32)ZVC_GATE_COUNT); log_s(" sites\n");

    char memp[32];
    make_proc_path(memp, pid, "/mem");
    long mfd = sc6(SYS_OPEN, (long)memp, 0, 0, 0, 0, 0);
    if (mfd < 0) {
        log_s("im.elf mem unavailable for UI gates\n");
        return 1;
    }
    int ui_bad = gate_ui(mfd, view);
    sc6(SYS_CLOSE, mfd, 0, 0, 0, 0, 0);
    if (ui_bad) {
        log_s("ui gates failed: "); log_hex((u32)ui_bad);
        log_s(" of "); log_hex((u32)ZVC_UI_GATE_COUNT); log_s(" mismatch\n");
        /* recon is a diagnostic: report the mismatch; activation re-checks
         * under freeze and installs imaging only when gate_ui() fails. */
        if (recon)
            return 1;
    } else {
        log_s("ui gates ok, "); log_hex((u32)ZVC_UI_GATE_COUNT); log_s(" sites\n");
    }

    if (recon || !ZVC_HAVE_INJECT) {
        log_s("M4: read-only checks passed; activation path disabled\n");
        return 0;
    }
    int rc = activate(pid, view, libobj, &guard);
    u32 t1 = now_ms();
    log_s("boot done t="); log_dec(t1); log_s("ms dt=");
    log_dec(t1 - t0); log_s("ms rc="); log_dec((u32)rc); log_s("\n");
    return rc;
}

__attribute__((used)) void zvc_start(long *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)&sp[1];
    sc6(SYS_EXIT, main(argc, argv), 0, 0, 0, 0, 0);
    for (;;) { }
}

__attribute__((naked)) void _start(void)
{
    __asm__ volatile(
        "mov r0, sp\n"
        "bl zvc_start\n"
        "mov r7, #1\n"
        "svc 0\n"
    );
}
