/* wifi_shell.h -- shared declarations for the standalone no-libc wifi_shell
 *
 * Build: see NOTES.md / PLAN_WIFI_SHELL.md. Pure syscalls, no libc, no PLT.
 */
#ifndef WIFI_SHELL_H
#define WIFI_SHELL_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef signed int s32;

/* ---- ARM EABI syscall numbers (asm/unistd-eabi.h) ---- */
#define NR_exit       1
#define NR_fork       2
#define NR_read       3
#define NR_write      4
#define NR_open       5
#define NR_close      6
#define NR_unlink     10
#define NR_execve     11
#define NR_chmod      15
#define NR_lseek      19
#define NR_getpid     20
#define NR_access     33
#define NR_kill       37
#define NR_rename     38
#define NR_mkdir      39
#define NR_ioctl      54
#define NR_dup2       63
#define NR_getppid    64
#define NR_setsid     66
#define NR_gettimeofday 78
#define NR_waitpid    114   /* wait4(pid,status,options,rusage) */
#define NR_nanosleep  162
#define NR_poll       168
#define NR_getdents64 217
#define NR_socket     281
#define NR_bind       282
#define NR_connect    283
#define NR_listen     284
#define NR_accept     285
#define NR_socketpair 288
#define NR_send       289
#define NR_sendto     290
#define NR_recv       291
#define NR_recvfrom   292
#define NR_setsockopt 294

#define WS_VERSION "0.2.0"

/* ---- device paths ---- */
#define WS_DIR        "/tmp/wifi_shell"
#define WS_CONF       "/tmp/wifi_shell/wifi_shell.conf"
#define WS_PROFILES   "/tmp/wifi_shell/profiles.conf"
#define WS_PID        "/tmp/wifi_shell/wifi_shell.pid"
#define WS_PORTFILE   "/tmp/wifi_shell/wifi_shell.port"
#define WS_BINDFILE   "/tmp/wifi_shell/wifi_shell.bind"
#define WS_LASTSSID   "/tmp/wifi_shell/last_ssid"
#define WS_RESTART_REQ "/tmp/wifi_shell/.restart_req"
#define WS_RESTART_RES "/tmp/wifi_shell/.restart_res"
#define WS_LOGF       "/tmp/wifi_shell/wifi_shell.log"
#define WS_WPID       "/tmp/wifi_shell/wifi_shell.worker.pid"
#define WS_OWNED      "/tmp/wifi_shell/owned_sup.pid"
#define WS_STATE_DIR  "/tmp/wifi_shell/state"
#define WS_ST_STATUS  "/tmp/wifi_shell/state/status"
#define WS_ST_SCAN    "/tmp/wifi_shell/state/scan"
#define WS_ST_JOB     "/tmp/wifi_shell/state/job"
/* 休眠协调（宿主 PM 钩子与 daemon 的握手文件） */
#define WS_PM_REQ     "/tmp/wifi_shell/state/pm_suspend"
#define WS_PM_ACK     "/tmp/wifi_shell/state/pm_suspend_ack"

/* wifi_shell-owned wpa_supplicant instance (isolated from im.elf runtime) */
#define WS_WPA_CTRL   "/tmp/wifi_shell/wpa/wlan0"
#define WS_WPA_DIR    "/tmp/wifi_shell/wpa"
#define WS_WPA_CONF   "/tmp/wifi_shell/bss.conf"
#define WS_SUP_PID    "/tmp/wifi_shell/sup.pid"
#define WS_LINK       "/tmp/wifi_shell/state/link"
/* paths of the im.elf-managed stack: detect/record only, never send commands */
#define WS_EXT_CTRL   "/tmp_network/run/wpa_supplicant/wlan0"
#define WS_EXT_SUP_PID "/tmp_network/sup_pid"

/* ---- syscall wrappers ---- */
static inline s32 sc0(int n) {
    register s32 r7 asm("r7") = n;
    register s32 r0 asm("r0");
    asm volatile("svc 0" : "=r"(r0) : "r"(r7) : "memory");
    return r0;
}
static inline s32 sc1(int n, s32 a) {
    register s32 r7 asm("r7") = n;
    register s32 r0 asm("r0") = a;
    asm volatile("svc 0" : "+r"(r0) : "r"(r7) : "memory");
    return r0;
}
static inline s32 sc2(int n, s32 a, s32 b) {
    register s32 r7 asm("r7") = n;
    register s32 r0 asm("r0") = a;
    register s32 r1 asm("r1") = b;
    asm volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1) : "memory");
    return r0;
}
static inline s32 sc3(int n, s32 a, s32 b, s32 c) {
    register s32 r7 asm("r7") = n;
    register s32 r0 asm("r0") = a;
    register s32 r1 asm("r1") = b;
    register s32 r2 asm("r2") = c;
    asm volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
    return r0;
}
static inline s32 sc4(int n, s32 a, s32 b, s32 c, s32 d) {
    register s32 r7 asm("r7") = n;
    register s32 r0 asm("r0") = a;
    register s32 r1 asm("r1") = b;
    register s32 r2 asm("r2") = c;
    register s32 r3 asm("r3") = d;
    asm volatile("svc 0" : "+r"(r0)
                 : "r"(r7), "r"(r1), "r"(r2), "r"(r3) : "memory");
    return r0;
}
static inline s32 sc5(int n, s32 a, s32 b, s32 c, s32 d, s32 e) {
    register s32 r7 asm("r7") = n;
    register s32 r0 asm("r0") = a;
    register s32 r1 asm("r1") = b;
    register s32 r2 asm("r2") = c;
    register s32 r3 asm("r3") = d;
    register s32 r4 asm("r4") = e;
    asm volatile("svc 0" : "+r"(r0)
                 : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4) : "memory");
    return r0;
}
static inline s32 sc6(int n, s32 a, s32 b, s32 c, s32 d, s32 e, s32 f) {
    register s32 r7 asm("r7") = n;
    register s32 r0 asm("r0") = a;
    register s32 r1 asm("r1") = b;
    register s32 r2 asm("r2") = c;
    register s32 r3 asm("r3") = d;
    register s32 r4 asm("r4") = e;
    register s32 r5 asm("r5") = f;
    asm volatile("svc 0" : "+r"(r0)
                 : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5)
                 : "memory");
    return r0;
}

/* ---- minimal libc ---- */
void *memset(void *d, int c, u32 n);
void *memcpy(void *d, const void *s, u32 n);
void *memmove(void *d, const void *s, u32 n);

int s_len(const char *s);
int s_eq(const char *a, const char *b);
int s_pref(const char *s, const char *p);
int s_ncmp(const char *a, const char *b, int n);
int u2s(char *p, u32 v);
int i2s(char *p, s32 v);
s32 parse_i(const char *s);
void sleep_ms(int ms);
u32 now_ms(void);

int read_file(const char *path, char *buf, int cap);
int write_file(const char *path, const char *data, int len, int mode);
int write_atomic(const char *path, const char *data, int len, int mode);
int exists(const char *p);
int ensure_dir(const char *p, int mode);
s32 read_int_file(const char *path);
int proc_alive(s32 pid);
int ws_lock(const char *name, int timeout_ms);
void ws_unlock(const char *name);
void ws_log(const char *tag, const char *detail);

/* ---- JSON builder ---- */
typedef struct { char *b; int cap; int n; int over; } jb_t;
void jb_init(jb_t *j, char *buf, int cap);
void jb_ch(jb_t *j, char c);
void jb_raw(jb_t *j, const char *s);
void jb_int(jb_t *j, s32 v);
void jb_str(jb_t *j, const char *s);
void jb_bool(jb_t *j, int v);

/* ---- wpa_supplicant control ---- */
int wpa_cmd(const char *cmd, char *out, int cap, int timeout_ms);
int wpa_kv(const char *buf, const char *key, char *out, int cap);

/* ---- wifi status / operations ---- */
typedef struct {
    int present;
    char driver[16];
    char operstate[16];
    char wpa_state[24];
    char ssid[68];
    char bssid[24];
    int freq;
    int signal;
    char ip[20];
    int prefix;
    char gw[20];
    int connected;
    int stale_ip;
} wifi_status_t;

int wifi_collect_status(wifi_status_t *st);
int wifi_collect_status_ex(wifi_status_t *st, int do_ioctl);
void wifi_status_json(jb_t *j, const wifi_status_t *st);
int wifi_op_up(char *err, int ecap, int *started);
int wifi_op_down(char *err, int ecap, int *stopped);
int wifi_op_suspend_stop(char *err, int ecap, int *stopped);
int wifi_op_scan(char *arr, int arrcap, char *err, int ecap);
int wifi_op_connect(const char *ssid, const char *psk, char *err, int ecap);
int wifi_op_disconnect(char *err, int ecap);

/* ---- config ---- */
typedef struct {
    char port[8];
    char bind[20];
    int wifi_mgmt;      /* 1=允许 Wi-Fi 管理操作，0=只读状态（默认 1） */
    int shell;          /* 1=允许旧版 RUN/PULL/PUSH 帧（默认 1） */
    int save_psk;       /* 1=允许保存密码（默认 1） */
    int auto_reconnect; /* 1=断线自动重连上次已保存网络（默认 0） */
    int allow_sleep;    /* 1=连接后允许相机正常休眠（默认 1）；0=连接期间禁止自动关机 */
    int autostart;      /* 1=首次进入菜单加载 boot 模块时自动拉起 daemon，且豁免 60s 未连接自动关闭（默认 0）；进入页面/刷新不因此拉起 */
} ws_conf_t;
void conf_load(ws_conf_t *c);
int conf_save(const ws_conf_t *c);

/* ---- profiles ---- */
#define WS_PROF_MAX 16
typedef struct { char ssid[68]; char psk[68]; char key_mgmt[12]; } ws_prof_t;
int prof_load(ws_prof_t *arr, int max);
int prof_save(const ws_prof_t *arr, int n);
int hex_enc(const char *in, int len, char *out, int cap);
int hex_dec(const char *in, int len, char *out, int cap);

#endif
