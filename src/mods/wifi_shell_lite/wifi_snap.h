/* wifi_shell_lite 模块私有后端：经通用 FS/IPC 服务访问 wifi_shell daemon（Host ABI v7）。
 *
 * 独立副本，仅提供 Wi-Fi Shell 启停/端口/开机自启；快照格式与 wifi_shell daemon 的
 * state/* schema=1、wifi_shell.conf 一致；不直接做文件/网络 I/O，不使用 WIDGET。 */
#pragma once

#include <stdint.h>
#include "../../ui_core/a7c_ui_mod.h"

/* 模块视图 ABI 与通用服务依赖声明（docs/40-UI与菜单/41 §11.7 Phase 4 门禁核对）。 */
#define A7C_UI_MOD_REQUIRED_ABI 7u
#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_IPC, 1u}, {A7C_UI_SVC_MEM, 1u}, {A7C_UI_SVC_PROC, 1u}, {A7C_UI_SVC_PM, 1u}}

#define A7C_WIFI_FLAG_ONLINE    1u

#define A7C_WIFI_OK          0
#define A7C_WIFI_ERR_ARG    (-1)
#define A7C_WIFI_ERR_DAEMON (-2)
#define A7C_WIFI_ERR_REJECT (-3)

typedef struct A7cWifiSnap {
    uint32_t schema;
    uint32_t seq;
    uint32_t flags;
    uint32_t job_seq;
} A7cWifiSnap;

typedef struct A7cWifiConf {
    char port[8];        /* wifi_shell.conf: port（后端已归一化，默认 "7778"） */
    char bind[20];       /* wifi_shell.conf: bind（默认 "0.0.0.0"） */
    char active_port[8]; /* wifi_shell.port（daemon 生效值；缺失为空） */
    uint32_t shell;
    uint32_t autostart;   /* 1=首次进菜单加载 boot 模块时自动拉起后台（默认 0） */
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
int32_t wifi_backend_config(const WifiBackend *be, char *rd, uint32_t rcap,
                            A7cWifiConf *out);
/* 后端未运行时经 FS v2 原子写 wifi_shell.conf（仅用于切换 autostart）：
 * 已有文件只替换/追加 autostart 行，保留其它键值/注释；缺失时才生成默认配置。
 * 已有文件大小达到 cap 时拒绝写入（避免截断）。 */
int wifi_backend_write_conf(const WifiBackend *be, char *buf, uint32_t cap,
                            const A7cWifiConf *c, uint32_t autostart);
int32_t wifi_backend_cmd(const WifiBackend *be, const char *cmd);
void wifi_backend_poll(const WifiBackend *be);
