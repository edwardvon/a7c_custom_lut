# DLNA RAW 补丁实现路径（原 `dlna_raw` / `DLNARAW.7CM`，已合并进 PHONELINK）

> 面向 ILCE-7C 固件 2.02。**2026-12-27 合并说明**：独立 `DLNARAW.7CM` 已移除，钩子与补丁状态机迁入
> `src/mods/phonelink/phonelink_dlna.c`（原命令页开关改为会话自动 arm/disarm）。**2026-12-28 路线 B 更新**：
> `PHONELINK.7CM` 改为 boot 常驻并新增 BLE 写入自动触发（见 [BT_TRIGGER_PLAN.md](BT_TRIGGER_PLAN.md)）。
> 文中 `dlna_raw.c` / `dlna_patch.h` / 命令页 / `zvc_mod_dlna_raw` 等旧名称仅作背景存档，现行实现以
> `phonelink_internal.h`、`phonelink_dlna.c/.h`、`ui_phonelink.c` 为准；`pl_dlna_arm/poll/disarm` 即现行接口。
> 模块规格见 [README.md](README.md)，协议侧细节见 `sony_ptp_ip/docs/DLNA_MEDIASERVER_NOTES.md` §7。
> 本文只讲「补丁是怎么落地的」：从固件定位、方案取舍、模块调用链到端到端验证与回退。

## 0. 一句话

不改任何固件/库文件，也不用刷写 flash：`PHONELINK.7CM`（boot 装载，由 page7「手机直连」或 BLE 写入触发会话）在会话开启时 arm，经 **MEM v2 服务**在 `libInfraDlnaControl.so` 被固件加载后自动写两处 **L3 运行时内存补丁**，让 DLNA MediaServer 的 `/ORG_<name>.ARW` 从 404 变为 200，返回原生 ARW（与相机 FTP 推送原件 SHA256 一致）。补丁只驻留内存，相机重启即复原。

## 1. 为什么需要补丁

原厂 DLNA MediaServer 的行为（详见协议笔记 §7.1/§7.2）：

1. `ContentDirectory` 只把照片合并成 `.JPG` 条目，资源只有 `image/jpeg`；直接请求 `/ORG_<name>.ARW?...` 固定返回 404。
2. `ContentHandlerFactoryImpl::CreateContentHandler` 按扩展名分派时，`.ARW` 分支落到 `ErrorHandlerImpl("404")`，而 `.JPG`/`.MPO` 走 `ContentHandlerPhotoImpl`。
3. `ContentHandlerPhotoImpl::Open` 其实已有 `.ARW` 分支（类型 3），但拼装文件路径时读的是 `profile+0x174`（`MpoInfo` 文件名），正确的 `RawInfo` 文件名在 `profile+0xcc`（疑似从 `.MPO` 分支复制后漏改偏移）。

因此只要修掉「工厂分派」和「文件名偏移」两处，固件自带的 `.ARW` 处理路径就能跑通。

## 2. 实现路线：L3 运行时补丁 + 7CM 模块 + 打开事件钩子

| 路线 | 做法 | 取舍 |
|---|---|---|
| L4 flash 改写 | 直接修改 `av-cam` 分区里的 DLNA 库字节，持久生效 | 需备份/校验/审核，风险高；固件升级即失效；**未采用** |
| **L3 运行时补丁（本实现）** | 7CM 模块在 `im.elf` 进程内用 MEM v2 写两处内存字节；开关只记录意图；声明式原生钩子挂在 im.elf 模块打开入口，固件加载 DlnaControl 时事件触发自动补丁 | 零 flash 库改写、重启复原、可随时撤销、有门禁与回滚；无轮询 |

路线可行的前提与关键修正：

- `libzvc_preload.so` 已注入 `im.elf`（基址固定 `0x8000`），UI 核心与 `DLNA RAW` 模块都运行在 `im.elf` 进程内，与 DLNA 控制库同进程，可按运行期 VA 读写其代码段。
- **`libInfraDlnaControl.so` 不是开机常驻库**：干净开机 `/proc/pid/maps` 无该库，固件在进入 Send to Smartphone 时经 IMDB 模块 `0x940021` → im.elf `0xb7b0(id, a1, a2)` 按需 `dlopen`；且运行期基址随加载顺序变化（热点模式实测 `0x0e266000`，手动 dlopen 实测 `0x0fd14000`）。因此模块不能写死基址，且必须在库加载后才写补丁。
- 合并后 `PHONELINK.7CM` 是 boot 常驻的 `PAGE` 模块（不是原 `DLNARAW.7CM` 的 on_demand CMD 命令页形态）；DLNA RAW 不再单独开关，随 `pl_session_start()` 会话自动 arm、会话停止（手动/原厂视图退出/超时）时 disarm。

## 3. 固件定位路径（两处补丁、门禁与打开入口）

定位手段：真机 `/proc/<im.elf>/maps` 确认库加载后的基址形态（`r-xp ... 00000000` 行）、`im.elf` 固定基址 `0x8000`；静态分析 `libInfraDlnaControl.so` 得到分派与 `Open` 两段代码，静态分析 `im.elf` 得到同步 API `0x940021` 的模块打开分支（`0x9890: bl 0xb7b0`）；并用离线脚本 `sony_ptp_ip/examples/offline_test_dlna_arw_patch.py` 逐项验证补丁效果。

| 名称 | 地址/偏移 | 原字节 | 改为 | 含义 |
|---|---|---|---|---|
| 工厂分派 | 库内 `+0x3bd58` | `11 20`（`movs r0,#0x11`） | `ef e7`（`b 0x3bd3a`） | `.ARW` 命中后不再进 404 错误分支，改走 `ContentHandlerPhotoImpl` 创建分支 |
| ARW 文件名偏移 | 库内 `+0x3d530` | `04 f5 35 73`（`add.w r3,r4,#0x2d4` → `profile+0x174`，`MpoInfo` 文件名） | `04 f5 0b 73`（`add.w r3,r4,#0x22c` → `profile+0xcc`，`RawInfo` 文件名） | `.ARW` 路径改用 `RawInfo` 文件名拼装 |
| 门禁窗口 | 库内 `+0x3bd4c` | 12 B：`c1 49 28 46 79 44 f0 f7 4e ee b8 b1` | 只校验不修改 | 确认库确实属于目标版本后再允许写入 |
| 模块打开入口 | im.elf `0xb7b0` | 12 B：`2d e9 f0 43 83 b0 00 af 00 23 16 46` | 核心生成的 8 B `ldr.w pc` 跳转（REPLACE） | 固件打开 `0x141`（DlnaControl）后、返回前触发补丁 |

常量集中在 [phonelink_dlna.h](phonelink_dlna.h) / [phonelink_internal.h](phonelink_internal.h)：

```c
#define DLNA_RAW_LIB_NAME        "libInfraDlnaControl.so"
#define DLNA_RAW_OFF_GATE        0x3bd4cu
#define DLNA_RAW_GATE_LEN        12u
#define DLNA_RAW_OFF_PATCH1      0x3bd58u
#define DLNA_RAW_OFF_PATCH2      0x3d530u
#define DLNA_RAW_PATCH1_LEN      2u
#define DLNA_RAW_PATCH2_LEN      4u
#define DLNA_RAW_IM_OPEN_VA      0x0000b7b0u
#define DLNA_RAW_IM_OPEN_LEN     12u
#define DLNA_RAW_IMDB_ID_DLNA    0x00000141u
```

`0xb7b0` 序言 12 B 覆盖 5 条完整 Thumb 指令：`push.w {r4,r5,r6,r7,r8,sb,lr}`、`sub sp,#0xc`、`add r7,sp,#0`、`movs r3,#0`、`mov r6,r2`。钩子包装按 4 参转发原寄存器（r0=模块号），经回放桩执行原函数后，在返回前检查 `id==0x141`。

验证顺序（离线真机脚本已实证）：只打工厂分派仍 404（因为 `.ARW` 路径读错文件名偏移）；两处都打后 `/ORG_DSC00450.ARW?...` 返回 200、24,910,592 B、头 `II*\0`（`Content-Type` 仍是沿用 RAW 模板的 `image/jpeg`，客户端需按扩展名/TIFF 魔数判断）。

## 4. 模块内实现路径

### 4.1 模块内落点（现行 `PHONELINK.7CM`）

- 容器声明：`A7C_UI_MOD_REQUIRED_ABI = 7`、`A7C_UI_MOD_POLICY = 1u`（boot，冷开机首帧由核心装载）；服务依赖 `FS v2 / SD v1 / TIME v1 / MEM v2 / NET v1 / PM v1 / HOOK v1`。
- 导出 `zvc_mod_phonelink`：id `phonelink`，kind `PAGE`，页面「手机直连」；`a7c_mod_page7` 仅保留这一条 page7 入口（order 25，标题暂复用 `ZVC_TXT_WEB_TITLE`）。原 `zvc_mod_dlna_raw` 命令页与 `a7c_mod_cmds` 已删除。
- 导出 `a7c_mod_hooks`：1 条声明式原生钩子（`BASE_ABS offset=0xb7b0`、`orig_len=12`、`MODE_REPLACE`、handler 为模块内 `pl_dlna_im_open_hook`）；装载器在 `a7c_mod_init` 前安装并校验目标运行期字节等于 `orig`。
- 导出 `a7c_mod_init`：`pl_dlna_init()` 取回放桩（缺失返回 -1 整模块回滚），`pl_bt_init()` 初始化路线 B 钩子状态，并注册常驻 `FRAME_PUMP`（`pl_pump_cb`）。
- 会话启动（page7 OK 或 BLE 写入 pending）时 `pl_session_start()` 调 `pl_dlna_arm()` 置 `g_armed=1` 并尝试一次补丁；会话停止时 `pl_dlna_disarm()` 清意图并还原当前基址；帧泵 `pl_dlna_poll()` 兜底轮询（库重载新基址自动重打）。

### 4.2 服务获取

```text
pl_dlna_mem()      → a7c_ui_service_get(A7C_UI_SVC_MEM, 2u)（要求 read/write/module_base）
pl_dlna_hook_svc() → a7c_ui_service_get(A7C_UI_SVC_HOOK, 1u)（a7c_mod_init 取回放桩）
```

所有读写都走 MEM v2 `A7cUiMemVt.read/write`（宿主负责页写权限并在写后校验；`read` 先查 `/proc/self/maps` 可读区间，未映射返回 -1 不解引用），模块自身不直接碰 `/proc/<pid>/mem`；基址由 MEM v2 `module_base("libInfraDlnaControl.so", &base)` 解析。

### 4.3 状态机 `pl_dlna_state_at(mem, base)`

```text
读 base+0x3bd4c 12 B 门禁
  ├─ 失败或字节不符            → UNLOADED(0)「未加载」
  └─ 读两处补丁点
       ├─ p1=ef e7 且 p2=04 f5 0b 73        → ENABLED(2)「已启用」
       ├─ p1=11 20 且 p2=04 f5 35 73        → ORIGINAL(1)「原版」
       └─ 其他（半套/未知字节）              → UNLOADED(0)「未加载」
```

### 4.4 施加补丁 `pl_dlna_apply_at(mem, base)`

1. 已 ENABLED → 幂等返回 0；非 ORIGINAL → 返回 -1（不写）。
2. 先写 `patch1`（工厂分派）：`.ARW` 分支只有先被路由到 `ContentHandlerPhotoImpl` 才会执行 `Open` 里的第二处逻辑。
3. 再写 `patch2`（文件名偏移）；若 `patch2` 写失败 → 把 `patch1` 回写为原字节 `11 20` 后返回 -1。
4. 写后重新执行状态检查，若结果不是 ENABLED（例如回读校验不符）→ 两处都回写原字节，返回 -1。

### 4.5 撤销补丁 `pl_dlna_restore_at(mem, base)`

1. 已 ORIGINAL → 幂等返回 0；非 ENABLED → 返回 -1（不写）。
2. 把 `patch1`、`patch2` 依次回写原字节。
3. 若 `patch2` 回写失败 → 把 `patch1` 回写回补丁态 `ef e7`，保持两处状态一致，返回 -1。
4. 回读状态不是 ORIGINAL → 返回 -1。

### 4.6 事件触发链路（原生钩子 + 帧泵兜底）

```text
会话启动（page7 手机直连 OK 或 BLE 写入 pending）
  └─ pl_session_start() → pl_dlna_arm() 置 g_armed=1（库未加载时仅记意图，并启动 7790/openView）
       └─ 原厂视图打开 0x141（DlnaControl）→ im.elf 同步 API 0x940021 分支 bl 0xb7b0
            └─ 核心已把 0xb7b0 换成跳转到 pl_dlna_im_open_hook
                 ├─ 调用 g_replay(a0,a1,a2,a3)：原 12 B 序言 → 跳回 0xb7bc 执行原模块打开
                 └─ 原函数返回（库已 dlopen + DlnaControl_init 完成）→ pl_dlna_im_open_done(a0)
                      ├─ a0 != 0x141 或 g_armed==0 → 直接返回（透传原返回值）
                      └─ module_base() 解析当前基址 → 门禁 → 与原版比对 → 打补丁
                           ├─ 门禁不符 → g_armed=0（固件/库不支持）
                           └─ 成功 → g_state=ENABLED（dlna==2，会话进入 SERVING 条件之一）
```

- 帧泵每 200 ms（STARTING）/1 s（SERVING）调 `pl_dlna_poll()` 兜底：库重载到新基址且 `g_armed` 时自动重打，库卸载/门禁失效时返回 UNLOADED/ORIGINAL。
- 会话停止（页面 OK、原厂视图退出、空闲/启动超时）调 `pl_dlna_disarm()`：清 `g_armed`，若库仍映射且为 ENABLED 则写回原字节；库已卸载则安全跳过。

### 4.7 生命周期

补丁语义绑定 `PHONELINK` 会话：会话期间生效，退出原厂视图或手动停止即自动 disarm；重启后内存补丁与状态全部消失。原厂视图卸载库后再次进入会重新解析基址并重打。

## 5. 端到端链路

```text
开机（preload → zvc_boot → ui_core）
  └─ boot 装载 PHONELINK.7CM（安装 im.elf@0xb7b0 原生钩子 + a7c_mod_init 缓存回放桩 + 注册常驻帧泵 + 安装 BLE 写入钩子）
       └─ page7「手机直连」按 OK，或手机 BLE GATT 写入触发 pending → pl_session_start()
            └─ pl_dlna_arm() 记录意图（库未加载：状态「未加载」）→ 启动 7790 → openView(0xB0)（补齐动作 14/2）
                 └─ 相机进入 Send to Smartphone（固件按需 dlopen libInfraDlnaControl.so）
                      └─ 打开模块 0x141 返回时钩子触发 → 解析基址 → 门禁 → 两处补丁
                           └─ 手机连热点（192.168.122.1）：
                                Browse(0) → PhotoRoot → Date → 日期容器 → JPG item
                                取 /ORG_<name>.JPG?... → 路径 .JPG 换 .ARW，query 原样沿用
                                GET → 200，头 II*\0，长度为该 ARW 实际大小
                                同时 7790 LUT 管理页可用
```

PC 侧配套脚本（`sony_ptp_ip/examples/`）：

- `offline_scan_dlna_raw.py`：递归 Browse 全库、对每个 item 探测 ORG JPG 基线与对应 ARW，输出汇总表与 `probe_out/raw_scan_*.json`；`--full` 可完整下载每张 ARW 并校验大小/SHA256。
- `offline_test_dlna_arw_patch.py`：最早的离线真机验证脚本（Wi-Fi shell 7777 + `/proc/<pid>/mem`，自动恢复），两处补丁与 SHA256 结论出自它。

### 4.8 实机验证记录（历史：独立 `DLNARAW.7CM` 时期，2026-12-25；合并后验证见 README 与 55 文档）

- 基座需为 MEM v2 + HOOK v1（当年 `prebuilt/libzvc_preload.so` 56012 B）；仅替换 SD 模块而沿用旧基座时，MEM v2 请求失败，开关会始终打不开、状态停在「未加载」。
- 更新基座并冷重启后：菜单「DLNA RAW」开关可直接拨到「开」，状态显示「未加载」；进入 Send to Smartphone 时 `im.elf@0xb7b0` 钩子被真实流程触发，打开 `0x141` 返回后自动解析基址并打补丁，状态转「已启用」，ARW 下载正常。
- 合并进 `PHONELINK.7CM` 后（2026-12-28）改为随会话自动 arm/disarm，实机验证见 [README.md](README.md) 与 `docs/40-UI与菜单/55-统一手机直连入口方案.md`。

## 6. 安全门禁与回退

- **钩子安装门禁**：核心安装前校验 im.elf `0xb7b0` 前 12 B 等于 `orig`（fw 2.02 原文）；不符拒绝安装并回滚整模块，不改动原厂行为。
- **回放兜底**：`a7c_mod_init` 取不到回放桩返回 -1，装载器卸载钩子并弃载模块，绝不留下无法回放原函数的钩子。
- **写入前门禁**：12 B 窗口 + 两处原字节必须全部匹配；固件/库不符时拒绝写入并解除意图，状态显示「未加载」，不会留下半套补丁。
- **未映射安全**：MEM v2 `read` 先按 `/proc/self/maps` 校验区间可读，基址未映射/不可读返回错误；`module_base` 未命中不会触发任何内存访问。
- **写中/写后回滚**：第二处失败或回读校验不通过，自动把第一处恢复为原字节；撤销失败时保持补丁态一致。
- **零持久**：补丁只存在于内存，不改任何固件/库文件；手动关机再开机即回到原厂 DLNA 行为。
- **持久化写入的边界**：部署只改 `/setting/zvc/` 载荷与 `/etc/ld.so.preload`（安装器有备份与回滚），不涉及 DLNA 库文件本身。
- 回退旧版：会话停止（页面 OK / 原厂视图退出 / 超时）会自动写回原字节；异常情况下重启相机即复原内存补丁；彻底停用走 `tools/uninstall.py`。

## 7. 固件/版本变化时如何重做

1. 从对应的固件解包产物重新定位 `libInfraDlnaControl.so`：确认 ELF 段内偏移（相对 `r-xp` 偏移 0 段基址）、工厂分派处的原字节与目标分支、`.ARW` 路径的文件名偏移读取指令、门禁窗口字节。
2. 从对应的 `im.elf` 重新确认 IMDB 模块打开入口（`0x940021` 分支的 bl 目标）与序言字节，更新 `DLNA_RAW_IM_OPEN_VA` / `DLNA_RAW_IM_OPEN_LEN` 与 `orig`；`im.elf` 为 ET_EXEC，运行期 VA 等于 ELF VA。
3. 更新 `phonelink_internal.h` / `phonelink_dlna.h` 与 `phonelink_dlna.c` 中的原/新字节表与门禁常量；固件不匹配时模块应继续拒绝写入，而不是盲写。
4. 同步更新 `tools/phonelink_host_test.c` / `tools/test_phonelink.py` 的假 MEM/HOOK/DLNA 夹具。
5. 若改动了 `src/zvc_lang.h` 静态文案或 `host_svc` 服务版本，需全链重建 `libzvc_preload.so` / `zvc_boot.elf` 并重新持久化安装，再把新的 `prebuilt/sd/7CM/` 复制到 SD 卡。

```powershell
python tools\build_ui_mod.py src\mods\phonelink
python tools\check_ui_modules.py
python tools\test_phonelink.py -v
python tools\build_all.py --prebuilt
```

## 8. 文件索引

| 文件 | 作用 |
|---|---|
| `src/mods/phonelink/phonelink_internal.h` | 模块常量、会话/补丁原型、策略与地址宏（原 `dlna_patch.h` 常量已并入） |
| `src/mods/phonelink/phonelink_dlna.c/.h` | DLNA RAW 声明式钩子、回放包装、动态基址解析与补丁/撤销状态机 |
| `src/mods/phonelink/ui_phonelink.c` | 模块描述符、page7 入口「手机直连」、会话状态机、HUD 与常驻帧泵 |
| `src/mods/phonelink/phonelink_view.c` | openView 门禁、`isInvalid` 临时补丁、动作 14/2 封装 |
| `src/mods/phonelink/phonelink_bt.c` | 路线 B：BLE 写入 pending 与 LowEnergy 服务端写入口内存钩子 |
| `src/mods/phonelink/phonelink_web.c` / `phonelink_store.c` | 7790 HTTP/JSON/token 与包库服务端逻辑 |
| `src/mods/phonelink/README.md` | 模块规格与构建部署说明 |
| `src/mods/phonelink/PATCH_PATH.md` | 本文（DLNA RAW 补丁实现路径） |
| `src/mods/phonelink/BT_TRIGGER_PLAN.md` | 路线 B 蓝牙调起方案、踩坑与实机验证记录 |
| `src/ui_core/a7c_ui_mod.h`、`src/host_svc/a7c_ui_svc.c` | MEM v2 `module_base` 与 `read` 区间校验 |
| `tools/phonelink_host_test.c`、`tools/test_phonelink.py` | 假 MEM v2 + HOOK + 打开事件/会话主机单测 |
| `sony_ptp_ip/examples/offline_test_dlna_arw_patch.py` | 真机离线补丁与 SHA256 对照脚本 |
| `sony_ptp_ip/examples/offline_scan_dlna_raw.py` | 全库扫描并确认每张 ARW 可读（`--full` 完整下载校验） |
| `sony_ptp_ip/docs/DLNA_MEDIASERVER_NOTES.md` | 协议分析、两处补丁来源与实测记录 |
