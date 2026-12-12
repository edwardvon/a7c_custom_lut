/* Freestanding ARM hot-loader: ZVLOOK01 bundle -> zvc_fl4.ko (fd 0x7E5C..0x7E5E).
 *
 * Run on the camera once the module is resident; it only feeds the catalog
 * channel, never touches flash. Bundle format is shared with the ZV-E10
 * project: 20-byte header, `count` x 2156-byte entries, trailing CRC32 digest.
 * v2 bundles (version 2, 2204-byte entries) append base/Δ1/Δ2 at entry+2152
 * and are sent as the 2096-byte ZvcLookSlotPacket24.
 * A committed catalog is sealed until the next boot, so re-running against a
 * sealed module exits non-zero instead of overwriting live slots.
 */
#include <stdint.h>
#include "dyn_look.h"

#define SYS_EXIT  1
#define SYS_READ  3
#define SYS_WRITE 4
#define SYS_OPEN  5
#define SYS_CLOSE 6

typedef uint8_t u8;
typedef uint32_t u32;

static inline long sc6(long n, long a, long b, long c, long d, long e, long f) {
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    return r0;
}

static void out_s(const char *s) {
    long n = 0; while (s[n]) n++;
    sc6(SYS_WRITE, 1, (long)s, n, 0, 0, 0);
}

static void out_hex(u32 v) {
    char b[10]; b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 8; i++) {
        u32 d = (v >> (28 - i * 4)) & 0xFu;
        b[2 + i] = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
    }
    sc6(SYS_WRITE, 1, (long)b, 10, 0, 0, 0);
}

static void memcp(u8 *d, const u8 *s, u32 n) { for (u32 i = 0; i < n; i++) d[i] = s[i]; }
static u32 get32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u32 crc32_calc(const u8 *buf, u32 len) {
    u32 c = 0xFFFFFFFFu;
    for (u32 i = 0; i < len; i++) {
        c ^= buf[i];
        for (int b = 0; b < 8; b++) c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
    }
    return c ^ 0xFFFFFFFFu;
}

/* Catalog identity: the trailing CRC32 is content independent because every
 * entry ends with its own CRC (CRC residue depends only on the header). Use
 * the header fields plus each entry's stored CRC word instead, mirroring
 * zvc_boot.c / lut_view.c. Costs 12 + 4*cnt bytes of CRC (84 B at 18 slots). */
static u32 bundle_digest(const u8 *b, u32 cnt, u32 esz) {
    static u8 dbuf[12u + 4u * ZVC_VISIBLE_LOOKS];
    memcp(dbuf, b + 8u, 12u);
    for (u32 i = 0; i < cnt; i++)
        memcp(dbuf + 12u + 4u * i, b + 20u + i * esz + esz - 4u, 4u);
    return crc32_calc(dbuf, 12u + 4u * cnt);
}

__attribute__((used)) static void loader_main(long *sp) {
    static u8 bbuf[65536];
    const char *path = (sp[0] > 1) ? (const char *)sp[2]
                                   : "/tmp/jiritsu/a7c_looks.bin";
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd < 0) { out_s("open fail\n"); sc6(SYS_EXIT, 1, 0, 0, 0, 0, 0); }
    long tot = 0;
    while (tot < (long)sizeof(bbuf)) {
        long r = sc6(SYS_READ, fd, (long)(bbuf + tot), (long)sizeof(bbuf) - tot, 0, 0, 0);
        if (r == -4) continue;
        if (r < 0) sc6(SYS_EXIT, 1, 0, 0, 0, 0, 0);
        if (r == 0) break;
        tot += r;
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);

    static const u8 magic[8] = {'Z','V','L','O','O','K','0','1'};
    for (int i = 0; i < 8; i++) if (bbuf[i] != magic[i]) { out_s("bad magic\n"); sc6(SYS_EXIT, 2, 0, 0, 0, 0, 0); }
    u32 ver = get32(bbuf + 8), cnt = get32(bbuf + 12), esz = get32(bbuf + 16);
    u32 is_v2;
    if (ver == 1u && esz == 2156u)
        is_v2 = 0;
    else if (ver == 2u && esz == 2204u)
        is_v2 = 1;
    else {
        out_s("bad hdr\n"); sc6(SYS_EXIT, 3, 0, 0, 0, 0, 0);
    }
    if (cnt == 0u || cnt > ZVC_VISIBLE_LOOKS || (u32)tot != 20u + cnt * esz + 4u) {
        out_s("bad hdr\n"); sc6(SYS_EXIT, 3, 0, 0, 0, 0, 0);
    }
    if (crc32_calc(bbuf, (u32)tot - 4u) != get32(bbuf + tot - 4)) {
        out_s("bad crc\n"); sc6(SYS_EXIT, 4, 0, 0, 0, 0, 0);
    }
    u32 digest = bundle_digest(bbuf, cnt, esz);
    if (!sc6(SYS_WRITE, ZVC_FD_CATALOG, digest, ZVC_CATALOG_MATCH, 0, 0, 0))
        sc6(SYS_EXIT, 0, 0, 0, 0, 0, 0);
    if (sc6(SYS_WRITE, ZVC_FD_CATALOG, 0, cnt, 0, 0, 0)) {
        out_s("catalog is sealed or busy; cold boot required\n");
        sc6(SYS_EXIT, 5, 0, 0, 0, 0, 0);
    }
    u32 loaded = 0;
    for (u32 i = 0; i < cnt; i++) {
        const u8 *e = bbuf + 20u + i * esz;
        if (crc32_calc(e, esz - 4u) != get32(e + esz - 4)) continue;
        ZvcLookSlotPacket24 pkt;
        pkt.fixed.slot_idx = i;
        pkt.fixed.grid_enabled = (get32(e + 100u) & 1u) ? 1u : 0u;
        pkt.fixed.pad0 = 0u;
        memcp((u8 *)pkt.fixed.matrix, e + 112u, 18u);
        memcp((u8 *)pkt.fixed.coef, e + 132u, 16u);
        memcp((u8 *)pkt.fixed.gamma96, e + 148u, 384u);
        memcp((u8 *)pkt.fixed.grid1620, e + 532u, 1620u);
        for (u32 j = 0; j < 24u; j++)
            pkt.coef24[j] = 0;
        if (is_v2)
            memcp((u8 *)pkt.coef24, e + 2152u, 48u);
        u32 plen = is_v2 ? (u32)sizeof(pkt) : (u32)sizeof(pkt.fixed);
        if (sc6(SYS_WRITE, ZVC_FD_LOAD, (long)&pkt, plen, 0, 0, 0))
            break;
        loaded++;
    }
    out_s("loaded="); out_hex(loaded); out_s("\n");
    if (loaded == cnt && !sc6(SYS_WRITE, ZVC_FD_CATALOG, digest, ZVC_CATALOG_COMMIT, 0, 0, 0))
        sc6(SYS_EXIT, 0, 0, 0, 0, 0, 0);
    sc6(SYS_WRITE, ZVC_FD_CATALOG, 0, ZVC_CATALOG_ABORT, 0, 0, 0);
    sc6(SYS_EXIT, 5, 0, 0, 0, 0, 0);
}

/* The kernel passes argc/argv on the initial stack; forward the raw sp so the
 * optional bundle path can be supplied as argv[1] (L2: /tmp/jiritsu). */
__attribute__((naked, noinline)) void _start(void) {
    __asm__ volatile("mov r0, sp\n\tb loader_main\n");
}
