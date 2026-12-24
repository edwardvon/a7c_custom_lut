/* wifi_shell 7CM 内嵌后端：解压落盘到 /tmp/wifi_shell/wifi_shell 并按需拉起 daemon。
 *
 * 经 Host ABI v7 通用服务实现：FS v2（写/原子替换/建目录）、MEM v1（解压工作区）、
 * PROC v1（detached spawn）。任一服务缺失时静默降级（返回 0，不影响页面使用）。 */
#pragma once

#include <stdint.h>

/* 显式启动内嵌后端（解压落盘并拉起 daemon）；成功/已运行返回 1，缺服务或失败返回 0。
 * 后台默认不启动：仅后台服务页行 0 OK 开启时调用；UI enter/refresh 不自动调用。
 * 若 state/daemon_off 存在（用户显式关闭标记），直接返回 0。 */
int wifi_embed_ensure(void);

/* 后台服务开关（持久标记 /tmp/wifi_shell/state/daemon_off）：1=启用（默认）。 */
int wifi_embed_enabled(void);
int wifi_embed_set_enabled(int on);

/* 请求后端优雅退出：停止自有 supplicant/pump 后结束 daemon/worker。 */
void wifi_embed_stop(void);
