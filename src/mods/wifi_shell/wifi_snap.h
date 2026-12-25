/* wifi_shell 模块私有后端：经通用 FS/IPC 服务访问外部 wifi_agent（Host ABI v7）。
 *
 * 快照格式与 wifi_shell daemon 的 state/* schema=1、profiles.conf 一致；
 * 模块不直接做文件/网络 I/O，也不使用已迁出的 Host v6 wifi 字段。 */
#pragma once

#include <stdint.h>
#include "../../ui_core/a7c_ui_mod.h"

/* 模块视图 ABI 与通用服务依赖声明（docs/40-UI与菜单/41 §11.7 Phase 4 门禁核对）。 */
#define A7C_UI_MOD_REQUIRED_ABI 7u
#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_IPC, 1u}, {A7C_UI_SVC_MEM, 1u}, {A7C_UI_SVC_PROC, 1u}, {A7C_UI_SVC_WIDGET, 1u}, {A7C_UI_SVC_PM, 1u}}

#define A7C_WIFI_SSID_MAX     33u
#define A7C_WIFI_MAX_SCAN     32u
#define A7C_WIFI_MAX_PROFILES 16u

#define A7C_WIFI_FLAG_ONLINE    1u
#define A7C_WIFI_FLAG_PRESENT   2u
#define A7C_WIFI_FLAG_CONNECTED 4u
#define A7C_WIFI_FLAG_STALE_IP  8u
#define A7C_WIFI_SCAN_SECURED   1u

#define A7C_WIFI_OK          0
#define A7C_WIFI_ERR_ARG    (-1)
#define A7C_WIFI_ERR_DAEMON (-2)
#define A7C_WIFI_ERR_REJECT (-3)

#define WIFI_SNAP_READ_BUF 8192u

typedef struct A7cWifiSnap {
    uint32_t schema;
    uint32_t seq;
    uint32_t flags;
    int32_t  freq;
    int32_t  signal;
    int32_t  prefix;
    uint32_t job_seq;
    char ssid[A7C_WIFI_SSID_MAX];
    char bssid[20];
    char ip[20];
    char gw[20];
    char wpa_state[16];
    char operstate[12];
    char job_name[12];
    char job_state[10];
    char job_error[28];
} A7cWifiSnap;

typedef struct A7cWifiScanEnt {
    char ssid[A7C_WIFI_SSID_MAX];
    char bssid[20];
    int32_t  freq;
    int32_t  signal;
    uint32_t flags;
    int32_t  reserved;
} A7cWifiScanEnt;

typedef struct A7cWifiScan {
    uint32_t schema;
    uint32_t seq;
    uint32_t state;
    uint32_t count;
    A7cWifiScanEnt items[A7C_WIFI_MAX_SCAN];
} A7cWifiScan;

typedef struct A7cWifiProfile {
    char ssid[A7C_WIFI_SSID_MAX];
    char key_mgmt[10];
    uint32_t has_psk;
    uint32_t reserved;
} A7cWifiProfile;

typedef struct A7cWifiProfiles {
    uint32_t count;
    uint32_t reserved;
    A7cWifiProfile items[A7C_WIFI_MAX_PROFILES];
} A7cWifiProfiles;

typedef struct A7cWifiConf {
    char port[8];        /* wifi_shell.conf: port（后端已归一化，默认 "7778"） */
    char bind[20];       /* wifi_shell.conf: bind（默认 "0.0.0.0"） */
    char active_port[8]; /* wifi_shell.port（daemon 生效值；缺失为空） */
    char active_bind[20];/* wifi_shell.bind */
    uint32_t wifi_mgmt;
    uint32_t shell;
    uint32_t save_psk;
    uint32_t auto_reconnect;
    uint32_t allow_sleep; /* 1=连接后允许休眠（默认 1）；0=连接期间禁止自动关机 */
    uint32_t autostart;   /* 1=首次进菜单加载 boot 模块时自动拉起后台且豁免 60s 自动关闭（默认 0） */
    uint32_t has_active;
} A7cWifiConf;

typedef struct WifiBackend {
    const A7cUiFsVt *fs;
    const A7cUiFsV2Vt *fs2; /* FS v2（缺失=NULL，仅内嵌落盘需要） */
    const A7cUiIpcVt *ipc;
    const A7cUiMemVt *mem;  /* MEM v1（缺失=NULL，仅内嵌落盘需要） */
    const A7cUiProcVt *proc;/* PROC v1（缺失=NULL，仅内嵌拉起需要） */
    const A7cUiPmVt *pm;    /* PM v1（缺失=NULL，自动关机抑制降级为不处理） */
} WifiBackend;

/* 解析服务注册表（缺失/低版本对应字段为 NULL）；返回 fs && ipc。 */
int wifi_backend_open(WifiBackend *be);
int32_t wifi_backend_status(const WifiBackend *be, char *rd, uint32_t rcap,
                            A7cWifiSnap *out);
int32_t wifi_backend_scan(const WifiBackend *be, char *rd, uint32_t rcap,
                          A7cWifiScan *out);
int32_t wifi_backend_profiles(const WifiBackend *be, char *rd, uint32_t rcap,
                              A7cWifiProfiles *out);
int32_t wifi_backend_config(const WifiBackend *be, char *rd, uint32_t rcap,
                            A7cWifiConf *out);
/* 后端未运行时经 FS v2 原子写 wifi_shell.conf（仅用于切换 autostart）：
 * 已有文件只替换/追加 autostart 行，保留其它键值/注释；缺失时才生成默认配置。 */
int wifi_backend_write_conf(const WifiBackend *be, char *buf, uint32_t cap,
                            const A7cWifiConf *c, uint32_t autostart);
int32_t wifi_backend_cmd(const WifiBackend *be, const char *cmd);
void wifi_backend_poll(const WifiBackend *be);
