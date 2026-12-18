/* wifi_shell 遗留 v6 宿主适配（仅为旧 v6 `.7CM` 兼容视图保留，docs/40-UI与菜单/42 §17）。
 *
 * 新模块不再使用这些类型/入口：`wifi_shell` 已迁到通用 FS+IPC 服务，快照
 * 解析逻辑在 `src/mods/wifi_shell/wifi_snap.c`。此处函数仍由宿主 v6 兼容
 * 视图（200 B）引用，保证未重编的 v6 模块可继续运行；不再新增字段/能力。 */
#pragma once

#include <stdint.h>

#define A7C_WIFI_SSID_MAX     33u  /* 32 字节 SSID + NUL */
#define A7C_WIFI_MAX_SCAN     32u
#define A7C_WIFI_MAX_PROFILES 16u

#define A7C_WIFI_FLAG_ONLINE    1u /* 守护进程存活 */
#define A7C_WIFI_FLAG_PRESENT   2u /* wlan0 存在 */
#define A7C_WIFI_FLAG_CONNECTED 4u /* wpa_state=COMPLETED 且 operstate=up */
#define A7C_WIFI_FLAG_STALE_IP  8u /* 断开后残留旧 IPv4 */
#define A7C_WIFI_SCAN_SECURED   1u /* flags 含 WPA/RSN/SAE/WEP/WAPI */

#define A7C_WIFI_OK          0
#define A7C_WIFI_ERR_ARG    (-1)   /* 参数非法 */
#define A7C_WIFI_ERR_DAEMON (-2)   /* 守护进程不可达/无响应 */
#define A7C_WIFI_ERR_REJECT (-3)   /* 守护进程拒绝命令 */

typedef struct A7cWifiSnap {
    uint32_t schema;   /* 0 = 无快照 */
    uint32_t seq;      /* 状态快照序号 */
    uint32_t flags;    /* A7C_WIFI_FLAG_* */
    int32_t  freq;     /* MHz */
    int32_t  signal;   /* dBm */
    int32_t  prefix;   /* IPv4 前缀长度 */
    uint32_t job_seq;  /* 关联快照序号（信息） */
    char ssid[A7C_WIFI_SSID_MAX];
    char bssid[20];
    char ip[20];
    char gw[20];
    char wpa_state[16];
    char operstate[12];
    char job_name[12];
    char job_state[10]; /* idle/queued/running/done/error */
    char job_error[28]; /* 错误码（如 external_supplicant） */
} A7cWifiSnap;

typedef struct A7cWifiScanEnt {
    char ssid[A7C_WIFI_SSID_MAX];
    char bssid[20];
    int32_t  freq;
    int32_t  signal;
    uint32_t flags; /* A7C_WIFI_SCAN_* */
    int32_t  reserved;
} A7cWifiScanEnt;

typedef struct A7cWifiScan {
    uint32_t schema; /* 0 = 无快照 */
    uint32_t seq;
    uint32_t state;  /* 1 = done */
    uint32_t count;  /* <= A7C_WIFI_MAX_SCAN */
    A7cWifiScanEnt items[A7C_WIFI_MAX_SCAN];
} A7cWifiScan;

typedef struct A7cWifiProfile {
    char ssid[A7C_WIFI_SSID_MAX];
    char key_mgmt[10];
    uint32_t has_psk;
    uint32_t reserved;
} A7cWifiProfile;

typedef struct A7cWifiProfiles {
    uint32_t count; /* <= A7C_WIFI_MAX_PROFILES */
    uint32_t reserved;
    A7cWifiProfile items[A7C_WIFI_MAX_PROFILES];
} A7cWifiProfiles;

#if defined(__arm__) && !defined(ZVC_PACK_HOST)
_Static_assert(sizeof(A7cWifiSnap) == 200u, "A7cWifiSnap ABI size");
_Static_assert(sizeof(A7cWifiScanEnt) == 72u, "A7cWifiScanEnt ABI size");
_Static_assert(sizeof(A7cWifiScan) == 2320u, "A7cWifiScan ABI size");
_Static_assert(sizeof(A7cWifiProfile) == 52u, "A7cWifiProfile ABI size");
_Static_assert(sizeof(A7cWifiProfiles) == 840u, "A7cWifiProfiles ABI size");
#endif

int32_t a7c_ui_wifi_host_status(A7cWifiSnap *out);
int32_t a7c_ui_wifi_host_scan(A7cWifiScan *out);
int32_t a7c_ui_wifi_host_profiles(A7cWifiProfiles *out);
int32_t a7c_ui_wifi_host_cmd(const char *cmd);

/* 为 v6 遗留兼容视图（200 B）偏移 184..199 填 4 个遗留适配器指针。
 * 仅 ARM 目标写入；非 ARM 主机测试保持 0（不执行旧模块代码）。 */
void a7c_ui_wifi_fill_v6_view(uint8_t *view);

/* 主机单测注入点（非 ARM 构建有效；默认无 I/O 能力）。 */
#if !defined(__arm__)
extern int (*a7c_wifi_test_read_file)(const char *path, char *buf, uint32_t cap);
extern int (*a7c_wifi_test_pid_alive)(int pid);
extern int (*a7c_wifi_test_post)(const char *frame, uint32_t len,
                                 char *reply, uint32_t rcap);
#endif
