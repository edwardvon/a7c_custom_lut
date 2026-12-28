/* wifi_shell_lite 7CM 内嵌后端：解压落盘到 /tmp/wifi_shell/wifi_shell 并按需拉起 daemon。
 *
 * 经 Host ABI v7 通用服务实现：FS v2（写/原子替换/建目录）、MEM v1（解压工作区）、
 * PROC v1（detached spawn）。任一服务缺失时静默降级（返回 0，不影响页面使用）。 */
#pragma once

#include <stdint.h>

/* 启动内嵌后端（解压落盘并拉起 daemon）；成功/已运行返回 1，缺服务或失败返回 0。
 * 后台默认不启动：由后台服务页行 0 OK 显式调用；配置 autostart=1（开机自启）时
 * 首次进入菜单加载 boot 模块由 a7c_mod_init 延迟调用。若 state/daemon_off 存在
 * （显式关闭标记），返回 0。 */
int wifi_embed_ensure(void);

/* 分步启动（供 UI 帧泵状态机避免一次阻塞）：
 * prepare = 解压+校验+落盘+marker（已部署/已禁用返回 0/1 语义同 ensure）；
 * spawn   = 检查存活、chmod 0755、PROC spawn 并校验 out_pid > 0。 */
int wifi_embed_prepare(void);
int wifi_embed_spawn(void);

/* 后台服务开关（持久标记 /tmp/wifi_shell/state/daemon_off）：1=启用（默认）。 */
int wifi_embed_enabled(void);
int wifi_embed_set_enabled(int on);

/* 请求后端优雅退出（spawn `wifi_shell shutdown`）；spawn 成功返回 1，失败返回 0。
 * 注意：成功只代表 shutdown 进程已启动，daemon 退出由 UI 轮询状态确认。 */
int wifi_embed_stop(void);
