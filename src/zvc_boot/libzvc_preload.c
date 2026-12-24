/* A7C freestanding preload shim (/setting/zvc/libzvc_preload.so), loaded via /etc/ld.so.preload.
 * Zero glibc dependencies (raw ARM EABI syscalls only).
 *
 * Boot anchor (M3.5 scheme A): every dynamically linked process that loads this
 * preload runs the gate below.  The first one to pass it starts zvc_boot.elf:
 *   1. /proc/uptime <= 45 s            else return   (im.elf at 1.02 s is too early:
 *                                                     /etc is mounted later, so preload
 *                                                     cannot be active then; the earliest
 *                                                     observed loader is at ~21 s)
 *   2. /tmp_network is a tmpfs mount   else return   (tmpfs is the only per-boot storage)
 *   3. O_EXCL create zvc.claim         else return   (once per boot; tmpfs is cleared on reset)
 *   4. /setting/zvc/zvc_boot.elf opens else unlink claim and return (let a later process retry)
 *   5. /setting/zvc/a7c.disable absent else return   (kill switch)
 *   6. double fork + setsid + execve zvc_boot.elf    (never blocks the host process)
 *
 * /tmp is a vfat on nflasha10 and survives power loss, so it must never be used
 * as a per-boot marker.  /proc/sys/kernel/random/boot_id is also useless here:
 * two cold boots on this body were measured with an identical value.
 */
typedef unsigned int u32;

static inline long sc(long n, long a, long b, long c, long d) {
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r7) : "memory");
    return r0;
}

#define SYS_EXIT    1
#define SYS_FORK    2
#define SYS_READ    3
#define SYS_OPEN    5
#define SYS_CLOSE   6
#define SYS_UNLINK 10
#define SYS_EXECVE 11
#define SYS_SETSID 66

#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT  0x40
#define O_EXCL   0x80

#define ZVC_BOOT_PATH    "/setting/zvc/zvc_boot.elf"
#define ZVC_DISABLE_PATH "/setting/zvc/a7c.disable"
#define ZVC_UPTIME_PATH  "/proc/uptime"
#define ZVC_MOUNTS_PATH  "/proc/mounts"
#define ZVC_CLAIM_PATH   "/tmp_network/zvc.claim"
#define ZVC_UP_WINDOW_S  45

static int zvc_has(const char *buf, long n, const char *needle) {
    long nl = 0;
    while (needle[nl]) nl++;
    for (long i = 0; i + nl <= n; i++) {
        long j = 0;
        while (j < nl && buf[i + j] == needle[j]) j++;
        if (j == nl) return 1;
    }
    return 0;
}

static long zvc_uptime_seconds(void) {
    char buf[32];
    long fd = sc(SYS_OPEN, (long)ZVC_UPTIME_PATH, O_RDONLY, 0, 0);
    if (fd < 0) return -1;
    long n = sc(SYS_READ, fd, (long)buf, 31, 0);
    sc(SYS_CLOSE, fd, 0, 0, 0);
    if (n <= 0) return -1;
    long v = 0, i = 0;
    while (i < n && buf[i] >= '0' && buf[i] <= '9') {
        v = v * 10 + (buf[i] - '0');
        i++;
    }
    return i ? v : -1;
}

/* tmpfs storage exists only if /proc/mounts shows /tmp_network with type tmpfs.
 * 流式按行扫描（栈上 384 B 读块 + 192 B 行缓冲），不再占 4 KB 常驻 .bss。 */
static int zvc_tmpfs_network_ready(void) {
    char buf[384];
    char line[192];
    long ll = 0;
    long fd = sc(SYS_OPEN, (long)ZVC_MOUNTS_PATH, O_RDONLY, 0, 0);
    if (fd < 0) return 0;
    int hit = 0;
    for (;;) {
        long n = sc(SYS_READ, fd, (long)buf, (long)sizeof(buf), 0);
        if (n <= 0) break;
        for (long i = 0; i < n; i++) {
            char ch = buf[i];
            if (ch != '\n') {
                if (ll < (long)sizeof(line) - 1)
                    line[ll++] = ch;
                continue;
            }
            if (zvc_has(line, ll, "/tmp_network ") &&
                zvc_has(line, ll, "tmpfs")) {
                hit = 1;
                break;
            }
            ll = 0;
        }
        if (hit) break;
    }
    if (!hit && ll > 0 &&
        zvc_has(line, ll, "/tmp_network ") && zvc_has(line, ll, "tmpfs"))
        hit = 1;
    sc(SYS_CLOSE, fd, 0, 0, 0);
    return hit;
}

static int zvc_path_opens(const char *path) {
    long fd = sc(SYS_OPEN, (long)path, O_RDONLY, 0, 0);
    if (fd < 0) return 0;
    sc(SYS_CLOSE, fd, 0, 0, 0);
    return 1;
}

/* ui_core：在 im.elf 早期安装帧泵跳板并自启 boot 模块（仅本进程生效）。 */
extern void zvc_ui_boot_early(void);

static void zvc_preload_gate(void) {
    long up = zvc_uptime_seconds();
    if (up < 0 || up > ZVC_UP_WINDOW_S) return;
    if (!zvc_tmpfs_network_ready()) return;
    long fd = sc(SYS_OPEN, (long)ZVC_CLAIM_PATH, O_WRONLY | O_CREAT | O_EXCL, 0600, 0);
    if (fd < 0) return;
    sc(SYS_CLOSE, fd, 0, 0, 0);
    if (!zvc_path_opens(ZVC_BOOT_PATH)) {
        /* /setting not ready yet (or payload absent): release the claim so a
         * later process in the same boot can try again. */
        sc(SYS_UNLINK, (long)ZVC_CLAIM_PATH, 0, 0, 0);
        return;
    }
    if (zvc_path_opens(ZVC_DISABLE_PATH)) return;
    long pid = sc(SYS_FORK, 0, 0, 0, 0);
    if (pid == 0) {
        /* Double-fork so init reaps the grandchild (zero zombies in the host) */
        sc(SYS_SETSID, 0, 0, 0, 0);
        long pid2 = sc(SYS_FORK, 0, 0, 0, 0);
        if (pid2 == 0) {
            char *argv[2] = { ZVC_BOOT_PATH, (char *)0 };
            char *envp[1] = { (char *)0 };
            sc(SYS_EXECVE, (long)ZVC_BOOT_PATH, (long)argv, (long)envp, 0);
            sc(SYS_EXIT, 1, 0, 0, 0);
        }
        sc(SYS_EXIT, 0, 0, 0, 0);
    }
}

__attribute__((visibility("default")))
void zvc_preload_init(void) {
    zvc_preload_gate();
    zvc_ui_boot_early();
}
