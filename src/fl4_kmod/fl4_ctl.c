/* Freestanding writer for the zvc_fl4 fd control channel (M5.6/M5.7 probe).
 *
 * Uses raw write(2) on fd 0x7E57..0x7E5E; the count carries the packed payload
 * for the setters and is unused by "stat". Prints the syscall return value so
 * the caller can tell -EPERM / -EINVAL apart from success.
 */
#include <stdint.h>
#include "dyn_look.h"

#define SYS_EXIT  1
#define SYS_WRITE 4

static inline long sc3(long n, long a, long b, long c)
{
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
    return r0;
}

static void out_s(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    sc3(SYS_WRITE, 1, (long)s, n);
}

static void out_hex(uint32_t v)
{
    char b[11];
    b[0] = '0';
    b[1] = 'x';
    for (int i = 0; i < 8; i++) {
        uint32_t d = (v >> (28 - i * 4)) & 0xfu;
        b[2 + i] = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
    }
    b[10] = '\n';
    sc3(SYS_WRITE, 1, (long)b, 11);
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static uint32_t parse_hex(const char *s)
{
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    uint32_t v = 0;
    for (; *s; s++) {
        char c = *s;
        uint32_t d;
        if (c >= '0' && c <= '9')
            d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = (uint32_t)(c - 'A' + 10);
        else
            break;
        v = (v << 4) | d;
    }
    return v;
}

static uint32_t parse_dec(const char *s)
{
    uint32_t v = 0;
    for (; *s >= '0' && *s <= '9'; s++)
        v = v * 10u + (uint32_t)(*s - '0');
    return v;
}

/* mask/sel accept both decimal and 0x-prefixed hex, so the documented
 * "mask 0x3" form cannot silently turn into 0. */
static uint32_t parse_num(const char *s)
{
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        return parse_hex(s);
    return parse_dec(s);
}

static void usage(void)
{
    out_s("usage: fl4_ctl stat|mask N|adj HEX|tone HEX|sel N|raw FD COUNT|apply PACKED SEL\n");
}

void fl4_main(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)&sp[1];
    uint32_t fd = 0;
    uint32_t packed = 0;
    unsigned long count = 0;

    if (argc < 2) {
        usage();
        sc3(SYS_EXIT, 2, 0, 0);
    }
    if (streq(argv[1], "stat")) {
        fd = ZVC_FD_STAT;
    } else if (argc < 3) {
        usage();
        sc3(SYS_EXIT, 2, 0, 0);
    } else if (streq(argv[1], "mask")) {
        fd = ZVC_FD_MASK;
        count = parse_num(argv[2]);
    } else if (streq(argv[1], "sel")) {
        fd = ZVC_FD_SEL;
        count = parse_num(argv[2]);
    } else if (streq(argv[1], "adj")) {
        fd = ZVC_FD_ADJ;
        count = parse_hex(argv[2]);
    } else if (streq(argv[1], "tone")) {
        fd = ZVC_FD_TONE;
        count = parse_hex(argv[2]);
    } else if (streq(argv[1], "apply")) {
        if (argc < 4) {
            usage();
            sc3(SYS_EXIT, 2, 0, 0);
        }
        fd = ZVC_FD_APPLY;
        packed = parse_hex(argv[2]); /* FD_APPLY 把 packed 放在 r1 */
        count = parse_dec(argv[3]);
    } else if (streq(argv[1], "raw")) {
        if (argc < 4) {
            usage();
            sc3(SYS_EXIT, 2, 0, 0);
        }
        fd = parse_hex(argv[2]);
        count = parse_hex(argv[3]);
    } else {
        usage();
        sc3(SYS_EXIT, 2, 0, 0);
    }

    long rc = sc3(SYS_WRITE, (long)fd, (long)packed, (long)count);
    out_s("rc=");
    out_hex((uint32_t)rc);
    sc3(SYS_EXIT, rc == 0 ? 0 : 1, 0, 0);
}

__attribute__((naked)) void _start(void)
{
    __asm__ volatile(
        "mov r0, sp\n"
        "b fl4_main\n"
    );
}
