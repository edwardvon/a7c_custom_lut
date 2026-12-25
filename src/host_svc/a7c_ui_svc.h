/* 通用服务注册表实现（Host ABI v7，docs/40-UI与菜单/41 §11）。
 *
 * 服务按数字 ID 注册为只读 static const 表；新增服务/升版本不改
 * A7cUiHost、不升 ABI。缺失/版本不足返回 NULL，模块判空降级。
 * 设备侧只使用裸 syscall（无 libc）；主机单测经 a7c_ui_svc_test_* 注入。 */
#pragma once

#include <stdint.h>
#include "../ui_core/a7c_ui_mod.h"

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version);

/* 查询当前进程 va 所在页的保护位（1=R 2=W 4=X）；设备侧解析 /proc/self/maps，
 * 失败或非 ARM 返回 -1。供 MEM.write 与声明式原生钩子恢复原页权限复用。 */
int32_t a7c_ui_os_page_prot(uint32_t va, uint32_t *prot);

#if !defined(__arm__)
/* 主机单测注入点（非 ARM 构建有效；默认无 I/O/时间/IPC 能力）。 */
extern int32_t (*a7c_ui_svc_test_fs_stat)(const char *path, A7cUiFsStat *out);
extern int32_t (*a7c_ui_svc_test_fs_list)(const char *path, A7cUiFsEnt *out,
                                          uint32_t cap, uint32_t *count);
extern int32_t (*a7c_ui_svc_test_fs_read)(const char *path, uint32_t off,
                                          void *buf, uint32_t cap,
                                          uint32_t *out_len);
extern uint32_t (*a7c_ui_svc_test_uptime_ms)(void);
extern uint32_t (*a7c_ui_svc_test_wall_s)(void);
extern void (*a7c_ui_svc_test_log)(uint32_t level, const char *msg);
extern int32_t (*a7c_ui_svc_test_ipc_send)(uint32_t chan, const void *req,
                                           uint32_t len);
extern int32_t (*a7c_ui_svc_test_ipc_poll)(uint32_t chan, void *reply,
                                           uint32_t cap, uint32_t *out_len);
extern int32_t (*a7c_ui_svc_test_ipc_status)(uint32_t chan, uint32_t *flags,
                                             uint32_t *seq);
extern int32_t (*a7c_ui_svc_test_fs_write)(const char *path, const void *buf,
                                           uint32_t len);
extern int32_t (*a7c_ui_svc_test_fs_remove)(const char *path);
extern int32_t (*a7c_ui_svc_test_fs_replace)(const char *path, const char *tmp,
                                             const void *buf, uint32_t len);
extern int32_t (*a7c_ui_svc_test_fs_mkdir)(const char *path);
extern int32_t (*a7c_ui_svc_test_fs_sync)(const char *path);
extern int32_t (*a7c_ui_svc_test_sd_mounted)(void);
extern int32_t (*a7c_ui_svc_test_sd_list)(const char *dir, A7cUiSdEnt *out,
                                          uint32_t cap, uint32_t *count);
extern int32_t (*a7c_ui_svc_test_sd_stat)(const char *path, uint32_t *size);
extern int32_t (*a7c_ui_svc_test_sd_read)(const char *path, uint32_t off,
                                          void *buf, uint32_t cap,
                                          uint32_t *out_len);
extern int32_t (*a7c_ui_svc_test_sd_write)(const char *path, const void *buf,
                                           uint32_t len);
extern int32_t (*a7c_ui_svc_test_sd_remove)(const char *path);
extern int32_t (*a7c_ui_svc_test_kmod_load)(const char *path);
extern int32_t (*a7c_ui_svc_test_kmod_loaded)(const char *name);
extern int32_t (*a7c_ui_svc_test_kmod_ctrl)(uint32_t fd, uint32_t a, uint32_t b);
extern void *(*a7c_ui_svc_test_mem_alloc)(uint32_t bytes);
extern void (*a7c_ui_svc_test_mem_free)(void *p, uint32_t bytes);
extern int32_t (*a7c_ui_svc_test_mem_read)(uint32_t va, void *buf, uint32_t len);
extern int32_t (*a7c_ui_svc_test_mem_write)(uint32_t va, const void *buf,
                                            uint32_t len);
extern int32_t (*a7c_ui_svc_test_mem_protect)(uint32_t va, uint32_t len,
                                              uint32_t prot);
extern int32_t (*a7c_ui_svc_test_mem_base)(const char *name, uint32_t *base);
extern int32_t (*a7c_ui_svc_test_proc_spawn)(const char *path,
                                             const char *const *argv,
                                             const char *const *envp,
                                             int32_t *out_pid);
extern int32_t (*a7c_ui_svc_test_proc_alive)(int32_t pid);
extern int32_t (*a7c_ui_svc_test_proc_kill)(int32_t pid, int32_t sig);
extern int32_t (*a7c_ui_svc_test_proc_chmod)(const char *path, uint32_t mode);
extern int32_t (*a7c_ui_svc_test_touch_poll)(A7cUiTouchRaw *out);
extern int32_t (*a7c_ui_svc_test_net_listen)(uint32_t port);
extern int32_t (*a7c_ui_svc_test_net_accept)(int32_t lfd);
extern int32_t (*a7c_ui_svc_test_net_recv)(int32_t cfd, void *buf,
                                           uint32_t cap);
extern int32_t (*a7c_ui_svc_test_net_send)(int32_t cfd, const void *buf,
                                           uint32_t len);
extern int32_t (*a7c_ui_svc_test_net_close)(int32_t fd);
extern int32_t (*a7c_ui_svc_test_net_local_ip)(char *buf, uint32_t cap);
extern int32_t (*a7c_ui_svc_test_net_status)(int32_t fd, uint32_t *flags);
extern int32_t (*a7c_ui_svc_test_pm_install)(void);
extern int32_t (*a7c_ui_svc_test_pm_inhibit)(void);
extern int32_t (*a7c_ui_svc_test_pm_release)(void);
#endif
