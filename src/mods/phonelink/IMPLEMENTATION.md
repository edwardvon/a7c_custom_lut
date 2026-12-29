# PHONELINK 四大功能实现技术路径

> 适用：ILCE-7C fw 2.02 / `PHONELINK.7CM`
> 范围：只讲四个功能的实现路径——**蓝牙调起**、**热点启动**、**DLNA RAW**、**HTTP 管理服务（7790）**；不重复完整部署与历史排障细节
> 相关文档：[README.md](README.md)（模块规格）、[BT_TRIGGER_PLAN.md](BT_TRIGGER_PLAN.md)（路线 B 方案与实机记录）、[PATCH_PATH.md](PATCH_PATH.md)（DLNA RAW 补丁细节）

## 0. 总览

| 功能 | 谁发起 | 核心实现 | 是否写 flash |
|---|---|---|---|
| 蓝牙调起 | 手机 BLE GATT 写入 | MEM v2 补丁 `libInfraBluetoothLowEnergy.so::pvtCoreBleSeWriteEvt` → 置 pending → 常驻 `FRAME_PUMP` 消费；会话中把原厂视图缓存的 SSID/密码写入 LowEnergy `m_wifiConnectionInfo`，补全 CC06/CC07 供 App 自动入网 | 否（L3 进程内存，重启动复原） |
| 热点启动 | 会话启动后复用原厂 `ViewSendToSmartphone` | `openView(0xB0,0)` + 补动作 14/2，由固件 `ModelDlnaServer` 拉起 `p2p-*` 热点（SSID/密码由原厂页面显示） | 否（临时 `isInvalid` 补丁，就绪即还原） |
| DLNA RAW | 原厂打开 DLNA 模块时自动触发 | 原生钩子挂 im.elf `0xb7b0`，模块打开 `0x141` 返回后对 `libInfraDlnaControl.so` 写两处 L3 补丁 | 否（内存补丁，会话停止即撤销） |
| HTTP 管理服务（7790） | 会话启动时由模块拉起 | Host NET v1 非阻塞 TCP + `FRAME_PUMP` 状态机，提供 SD `B:/7CM/WEB/` 静态页与 `/api/v1/*` LUT 包管理 API | 仅按需写 SD（`CONFIG.TXT` 口令、LUT 包、删除活动包复用 `mgr_delete`） |

- 模块 `A7C_UI_MOD_POLICY=1u`（boot）：冷开机首帧由 `ui_core` 装载，`a7c_mod_init` 缓存回放桩、初始化 BLE 钩子状态、注册常驻 `FRAME_PUMP`。
- 两个入口共用同一会话流程：page7「手机直连」按 OK（手动），或手机 BLE 写入置 pending（自动）。
- 7790 管理服务随会话启停，与热点、DLNA 照片接收（64321/60151）共用同一热点 `192.168.122.1`；不改变前三个功能的触发与补丁路径。

## 1. 蓝牙调起

### 1.1 为什么不是原厂 BLE 握手（路线 A）

A7C 2.02 的 GATT 服务 `8000CC00` 只有 `CC01/CC02/CC05/CC06/CC07` 与 FTP 特征，**没有 `CC08`**；原厂 BLE→Wi-Fi 被动伴生路线不可行，因此采用路线 B：相机侧监听手机 GATT 写入事件，触发现有 `pl_session_start()`。

### 1.2 钩子位置与安装（`phonelink_bt.c`）

- 目标：`libInfraBluetoothLowEnergy.so` 的 `InfraBluetoothLowEnergyCommon::pvtCoreBleSeWriteEvt`（2.02 偏移 **`0x2523C`**，GATT server 远端写请求入口，入口 4 字节对齐）。
- 门禁：入口前 8 字节必须为 `2d e9 f0 4f ad f5 1a 6d`。
- 安装前提：库已映射且门禁一致；MEM v2 生成 16 B 回放桩到模块静态可写页（`g_bt_stub`，`protect(...,7)` 后可执行），回放桩 = 原 8 字节 + `ldr.w pc,[pc,#0]` + `(target+8)|1`；写后回读校验。
- 入口改写：前 8 字节写 `ldr.w pc,[pc,#0]` + handler 地址（`pl_bt_send_evt_hook`）。
- **状态位规则**：回放桩是 Thumb 机器码，调用指针用 `g_bt_replay = stub|1`；模块由 `zig cc` 默认编译为 ARM，handler 是 C 函数指针原值（偶地址），**不能 `|1`**，否则被当 Thumb 执行直接死机。
- handler 行为：仅置 `g_bt_pending=1`，随后经 `bx r12` 尾调用回放桩，再回跳 `target+8` 透明执行原函数；不碰 r0~r3 参数，不影响原调用。
- 失败/轮询：库未映射时由空闲帧泵每 500 ms 调 `pl_bt_poll()` 重试，30 s（60 次）未映射置 `FAILED`；安装成功即 `READY`（静默状态，不写日志），空闲帧泵每帧只检查 pending（零轮询）。
- 手机写 `CC02` 即使 GATT 回包 `0x90`（`status=144`），服务端仍会进入该回调并触发 pending。

### 1.3 触发到会话

`FRAME_PUMP`（`pl_pump_cb`）每帧在 `PLS_IDLE` 时调用 `pl_bt_take_pending()`；为 1 且空闲即调 `pl_session_start()`，后续完全复用 §2/§3/§4 的流程。页面未打开也能启动；原厂视图创建时帧泵按需建层（无 `ZvcUi` 时用 `zvc_ui_pool_alloc`）并显示 HUD。

### 1.4 CC06/CC07 SSID/密码补全（App 自动入网）

- **原因**：A7C 的 CC06/CC07 读的是 `libInfraBluetoothLowEnergy.so` `.bss` 的
  `DICameraDeviceControlService::m_wifiConnectionInfo`（base+`0x55BBC`，0x68 B）。该结构由
  `jobDICamServerNotifyInfo`（libObj 侧 `SeNotifyInfo`）在收到相机主程序的 Wi-Fi 通知时填充；
  phonelink 绕过了原厂 GATT 握手，主程序不会下发该通知，因此 CC06/CC07 恒返回空包 `02 00 00`。
- **数据来源**：原厂 `ViewSendToSmartphone` 在收到型号 `0xDD` 的 `INFO_DATA_WIFI_AP` 后，会把
  字段缓存在视图实例：`view+0x1b0`=SSID（33 B C 串）、`view+0x1d1`=KEY（65 B C 串）、
  `view+0x212`=DEVICE_NAME。`pl_view_read_wifi()` 经 MEM v2 读取前两项。
- **写入方式**：帧泵在动作发出后每 500 ms 轮询 `pl_view_read_wifi(0xB0)`，两项非空后调用
  `pl_bt_set_wifi_info()` 写 `m_wifiConnectionInfo`：`+0=1`（有效结果）、`+4=SSID`、`+0x25=KEY`，
  写后回读校验（成功即置位，无日志写盘）。会话停止时 `pl_bt_clear_wifi_info()` 清零。
- **读取格式**：CC06 → `[len+2,0x00,0x00] + SSID`；CC07 → `[len+2,0x00,0x00] + KEY`。
  App 在 BLE 触发后**保持 GATT 连接**，轮询读取 CC06/CC07 直到数据非空，再断开 BLE 并加入热点
  （2026-12-28 Android 端实测通过，自动入网成功）。
- 清空/重触发：原厂视图退出或停止时结构清零；下次会话重新从视图缓存读取并写入。

### 1.5 排查过的错误挂点（勿回退）

| 挂点 | 结果 | 原因 |
|---|---|---|
| `pvtSendEvent`（`0x14548`） | 死机 | 首版回放桩未置 Thumb bit0 |
| `pvtCoreBleClWriteEvt`（`0x2120C`） | 不触发 | GATT 客户端方向，手机写入不进入 |
| `pvtCoreBleSeWriteEvt` + `handler|1` | 死机 | ARM handler 被当 Thumb 执行 |
| `pvtCoreBleSeWriteEvt` + 偶地址 handler | 通过 | 当前实现 |

## 2. 热点启动

### 2.1 原则：不自己拉热点，复用原厂视图状态机

模块不直接调用 `startRemoteWifiDirect()`，而是通过 `libObj` 的 `viewManagerIf::openView(0xB0,0)` 打开原厂 `ViewSendToSmartphone`（id 176），再由原厂补齐动作序列，由固件 `ModelDlnaServer` 拉起 Wi-Fi Direct 热点（SSID/密码显示在原厂页面；实测 SSID 形如 `DIRECT-xxxx:相机名`，手机侧网关 `192.168.122.1`）。启动后相机 `wlan0` STA 断开。

### 2.2 打开原厂视图的门禁（`phonelink_view.c`）

- `libObj.so` 基址（宿主 `zvc_ui_libobj_base()`，缺失时 MEM v2 `module_base("libObj.so")`）；校验 `libObj+0x140ddc` 前 16 B 门禁 → 调用 `openView(0xB0,0)`（Thumb 指针 `base+0x140ddc+1`）。
- **可用性门禁临时补丁**：原厂 `ProductIsBootEnable` 会调用 `viewUnified2.so+0x6aaa9c` 的 `isInvalid`，当前相机状态不满足即返回 1 导致 `onLoad=-1` 回滚。模块在 `openView` 前校验该处 16 B 原字节并临时写 4 B `00 20 70 47`（`movs r0,#0; bx lr`）；视图创建/就绪/停止/超时后写回原字节。

### 2.3 原厂动作补齐与就绪判定（`ui_phonelink.c`）

1. 视图池确认：每 100 ms 经 `libObj+0x148d354`（`pViewManager`）读视图池（容量 42、`+0x20` 数组指针、条目 16 B：`+4` view、`+8` viewId），出现 `0xB0` 记 `view_created`（诊断 `K`）。
2. 字段轮询：`[view+0x306]==1` 表示 `ProductInitialize` 完成；`+0x15c==1` 表示模型请求已发出；`+0x154` 为进入模式（本机正常为 2）。
3. 补齐序列：等 `306==1 && 15c==0` 时写 `[view+0x154]=2` → 调 vtable `+0x12c` 的 `ProductAction(14)`（置 15a 等、`ActivateModelPrepare`）→ `ProductAction(2)`（构造参数并 `requestModelExecute(0xDD, 0xF01)`，置 `15c=1`）。原厂已发请求（`15c!=0`）则不重发。
4. 就绪：动作后宽限 4 s，要求视图池 `0xB0` 仍在、`15c==1`、DLNA RAW 补丁生效（`dlna==2`），进入 `SERVING`（诊断 `G/H`）；不再以 64321 监听作为门禁。

### 2.4 状态机与收尾

`IDLE → STARTING → SERVING → STOPPING → IDLE`

- 停止触发：页面 OK、原厂视图退出（视图池 `0xB0` 消失或 DLNA 库卸载，诊断 `J`）、10 分钟无 7790 请求超时、启动超时（25 s）/启动失败。
- 收尾：恢复 `isInvalid` 门禁补丁 → 隐藏 HUD → 释放 7790 → 撤销 DLNA RAW 补丁 → 释放 PM 自动关机抑制；需要退出原厂视图时合成 MENU（`a7c_ui_reopen_menu_tab7`）。原厂视图自己已退出时（`exit_view=0`）不重复合成 MENU。
- 退出后热点关闭，相机会在数十秒内重新接入原先保存的 Wi-Fi；期间局域网不可达。

## 3. DLNA RAW

### 3.1 目标与库特性

`libInfraDlnaControl.so` 不是开机常驻库，由固件进入 Send to Smartphone 时按需 `dlopen`，基址不固定；原版 ContentDirectory 只暴露 `.JPG`，直接取 `/ORG_<name>.ARW` 返回 404。模块在其加载后做两处 L3 补丁，使固件自身 `.ARW` 处理路径生效。

### 3.2 原生钩子（声明式 `a7c_mod_hooks`）

- 目标：im.elf `0xb7b0`（IMDB 模块打开入口，同步 API `0x940021` → `bl 0xb7b0`），12 B 序言门禁 `2d e9 f0 43 83 b0 00 af 00 23 16 46`，`MODE_REPLACE`。
- `pl_dlna_init()` 经 `A7C_UI_SVC_HOOK.replay(0)` 取回放桩；取不到则 `a7c_mod_init` 返回 -1 整模块回滚。
- `pl_dlna_im_open_hook(a0..a3)`：先经 `g_replay` 完整执行原模块打开，再调 `pl_dlna_im_open_done(a0)`；仅当 `a0==0x141`（DlnaControl）且 `g_armed=1` 时解析基址并补丁。

### 3.3 两处补丁与门禁（`phonelink_dlna.c`）

| 名称 | 库内偏移 | 原字节 | 改为 | 作用 |
|---|---|---|---|---|
| 工厂分派 | `+0x3bd58` | `11 20` | `ef e7` | `.ARW` 命中后改走 `ContentHandlerPhotoImpl` 创建分支 |
| ARW 文件名偏移 | `+0x3d530` | `04 f5 35 73` | `04 f5 0b 73` | 改用 `RawInfo` 文件名（`profile+0xcc`） |

- 门禁窗口：`base+0x3bd4c` 12 B = `c1 49 28 46 79 44 f0 f7 4e ee b8 b1`；两处原/新字节均核对。
- 施加顺序：先 patch1 再 patch2；任一步失败或回读不符自动回滚第一处/两处，不留下半套补丁。
- 状态机 `pl_dlna_state_at`：`0=未加载/门禁不符`、`1=原版`、`2=已启用`。所有读写经 MEM v2 `read/write`（先查 `/proc/self/maps` 可读区间），基址由 `module_base("libInfraDlnaControl.so")` 解析。

### 3.4 会话联动

- 会话启动：`pl_session_start()` 先调 `pl_dlna_arm()`（置 `g_armed=1`，库已映射则立即尝试补丁），再 `openView`；原厂打开 `0x141` 时钩子触发补丁。
- 帧泵兜底：STARTING 每 200 ms / SERVING 每 1 s 调 `pl_dlna_poll()`；库重载到新基址自动重打，门禁失效/库卸载返回 0；已生效后变为非 2 视为原厂链路退出并收尾。
- 会话停止：`pl_dlna_disarm()` 清 `g_armed`，库仍映射且为 ENABLED 时写回原字节；重启后内存自动复原。

## 4. HTTP 管理服务（7790）

### 4.1 定位与生命周期

- 作用：手机连上相机热点后，浏览器访问 `http://192.168.122.1:7790/` 管理 SD 上的 LUT 包（列表/详情/上传/删除/激活信息）；沿用原 LUTMGR 临时网页管理的协议，但由 `PHONELINK` 会话拉起。
- 启动：`pl_session_start()` 中在 `pl_dlna_arm()` 之后、`openView(0xB0)` 之前调用 `lut_web_start()`（`phonelink_web.c`）；先 `listen_tcp(7790)`，再分配工作区、加载/生成口令并刷新本机 IP；端口被占用直接返回 `LUT_WEB_ERR_INUSE`，会话在切屏前回滚。
- 停止：会话 `pl_session_stop()` 调 `lut_web_stop()`：关闭当前连接 fd 与监听 lfd、释放 MEM 工作区、清空连接/鉴权/生成器状态；页面 OK、原厂视图退出、10 分钟空闲超时、启动失败/超时均会停止。不常驻，重启后不自动监听。
- 会话续期：`lut_web_last_activity_ms()` 记录连接/请求活动时间；`FRAME_PUMP` 中 `lut_web_state()==2`（连接活跃）持续刷新 `last_act_ms`，避免 10 分钟空闲超时把正在操作的连接断掉。
- 发布版清理：模块不写任何诊断日志/临时文件；`/api/v1/info` 不暴露内部调试字段，响应 `401 bad_token` 等只用于正常鉴权。

### 4.2 网络与并发模型

- 不使用线程/阻塞 socket：全部经 Host 通用服务 `A7C_UI_SVC_NET` v1（`listen_tcp / accept / recv / send / close_fd / local_ip / status`，非阻塞 socket 原语）在 `FRAME_PUMP` 的 `lut_web_pump()` 中分片推进，模块自身不直接做网络 I/O。
- 状态机：`CS_LISTEN → CS_REQ（收请求头，上限 4 KB）→ CS_BODY（收 PUT 请求体，上限 64 KB，每次泵 8 KB 分片）→ CS_SEND（发响应，输出缓冲 4 KB）`；单连接串行服务，空闲连接超时 `LW_IDLE_MS=15 s`。
- 工作区：`MEM v2 workspace_alloc(LW_WORK_BYTES=73728 B)`（64 KB 请求体 + 4 KB 头 + 4 KB 输出缓冲），停止时 `workspace_free`。
- CORS：响应带 `Access-Control-Allow-Origin: *`、允许 `X-Cam-Token`/`Content-Type`，`OPTIONS` 直接 204。

### 4.3 接口与鉴权

- 静态资源（仅 `GET`）：`/`、`/index.html` → SD `B:/7CM/WEB/INDEX.HTM`；`/app.js` → `APP.JS`；`/style.css` → `STYLE.CSS`；固定白名单，缺失返回 404；SD 未挂载返回 503 `sd_not_mounted`；`/favicon.ico` 返回 204。
- 口令：SD `B:/7CM/WEB/CONFIG.TXT` 保存 6 位静态口令（字符集 `ABCDEFGHJKLMNPQRSTUVWXYZ23456789`，支持 `token=XXXXXX` 或裸文本；首次生成并落盘，页面刷新口令会重新生成并写回）。HUD/页面显示的口令来自同一来源（`lut_web_peek_token`）。
- `/api/v1/*` 鉴权：请求头 `X-Cam-Token` 必须等于当前口令，否则 `401 bad_token`；连续失败 5 次进入 10 s 冷却（冷却期内同样 401）；`OPTIONS` 免鉴权返回 204。
- 路由：
  - `GET /api/v1/info`：`ok / sd_mounted / dir / web_dir / port / version / web_assets / token_required:true`。
  - `GET /api/v1/packs`：枚举 SD `B:/7CM/LUTS`（最多 24 包）并返回活动包信息。
  - `GET /api/v1/packs/<name>`：单包详情（名称校验拒绝含 `/` 等非法字符）。
  - `PUT /api/v1/packs/<name>`：上传 ZVLOOK01 包（体上限 64 KB，`?overwrite=1` 允许覆盖），用 `look_bundle.h` 校验后写入 SD。
  - `DELETE /api/v1/packs/<name>`：删除包；删除活动包时复用 `mgr_delete` 语义（唯一会触达 `/setting/a7c` 的路径）。
- 数据访问：文件/目录走 Host `SD v1` 与 `FS v2` 服务（`B:/7CM/LUTS` 读写删、`B:/7CM/WEB` 只读白名单与 `CONFIG.TXT` 读写）。
- 上传包名：支持 UTF-8（ASCII 限 `[A-Za-z0-9._-]`，非 ASCII 必须是合法 UTF-8，拒绝控制字符/代理区/过长编码），总长 1..56 字节，不以 `.` 开头/结尾；请求路径缓冲 256 B 以容纳中文百分号编码，前端 `src/mods/lutmgr/web/app.js` 同步按 UTF-8 字节校验。完整协议见 [API.md](API.md) §3.8/§3.11。

## 5. 四者协同时序

```text
手机 BLE 写 CC02/CCCD（或 page7「手机直连」按 OK）
  └─ [BLE] pvtCoreBleSeWriteEvt 入口跳板 → handler 置 pending → 回放桩执行原函数
       └─ FRAME_PUMP 下一帧 pl_bt_take_pending() → pl_session_start()
            ├─ pl_view_resolve()：libObj+0x140ddc 门禁
            ├─ pl_dlna_arm()：置 g_armed=1（等待 0x141）
            ├─ lut_web_start()：监听 7790（工作区 + 口令）；pl_pm_inhibit()
            ├─ pl_view_gate_arm()：isInvalid → return 0；openView(0xB0,0)
            │    └─ 固件加载并打开 0x141 → im.elf@0xb7b0 钩子 → DLNA RAW 两处补丁
            │    └─ 固件 ModelDlnaServer 拉起 p2p 热点（SSID/密码上屏）
            ├─ 视图池出现 0xB0 → 补 154=2 / ProductAction(14) / ProductAction(2)
            │    └─ requestModelExecute(0xDD,0xF01) → 15c=1 → 热点就绪
            │    └─ 每 500 ms 读 view+0x1b0/+0x1d1（INFO_DATA_WIFI_AP）→ 写 LowEnergy+0x55BBC（CC06/07）
            └─ 4 s 宽限后：视图仍在 && 15c=1 && dlna==2 → SERVING
                 └─ 每帧 lut_web_pump() 推进 7790：/ 静态页 + /api/v1/*（X-Cam-Token）
                    与 DLNA 64321/60151 共用热点 192.168.122.1
按 MENU 退出原厂视图 / 页面 OK / 超时
  └─ 视图池 0xB0 消失 → pl_session_stop：lut_web_stop（关 7790/释放工作区）→ pl_dlna_disarm → 释放 PM → IDLE
```

## 6. 关键地址与常量速查

| 项 | 值 |
|---|---|
| BLE 钩子 `pvtCoreBleSeWriteEvt` | `libInfraBluetoothLowEnergy.so+0x2523C`，门禁 `2de9f04fadf51a6d` |
| BLE 已弃用挂点 | `pvtCoreBleClWriteEvt +0x2120C`（客户端方向）、`pvtSendEvent +0x14548` |
| `openView` | `libObj.so+0x140ddc`（Thumb，调用指针 +1），门禁 16 B |
| `isInvalid` 门禁补丁 | `viewUnified2.so+0x6aaa9c`，临时 `00 20 70 47` |
| `pViewManager` | `libObj.so+0x148d354`（指针所在地址） |
| 目标视图 / 关键字段 | view id `0xB0`；`+0x154` 模式、`+0x306` init 完成、`+0x15c` 请求已发；`+0x1b0` SSID(33B)、`+0x1d1` KEY(65B) |
| BLE SSID/密码结构 | `libInfraBluetoothLowEnergy.so+0x55BBC`，0x68 B：`+0=1`、`+4=SSID`、`+0x25=KEY`（CC06/CC07 数据源） |
| `ProductAction` | view vtable `+0x12c`，动作 `14` 与 `2` |
| DLNA 钩子 | im.elf `0xb7b0`，12 B 门禁，IMDB id `0x141` |
| DLNA 库补丁 | `libInfraDlnaControl.so+0x3bd58`（2 B）、`+0x3d530`（4 B），门禁 `+0x3bd4c`（12 B） |
| 7790 Web | `FRAME_PUMP` 驱动，Host NET v1 非阻塞 socket；口令来自 SD `B:/7CM/WEB/CONFIG.TXT` |
| HTTP 限值 | 端口 7790；头 4 KB / 体 64 KB / 输出 4 KB；工作区 73,728 B；连接空闲 15 s；鉴权失败 5 次冷却 10 s |

## 7. 相关源码与测试

| 文件 | 职责任务 |
|---|---|
| `phonelink_bt.c` | 蓝牙调起：钩子安装、回放桩、pending；`m_wifiConnectionInfo` 写入/清空（CC06/CC07） |
| `phonelink_view.c` | 热点启动所需的 openView、libObj/`isInvalid` 门禁、视图池/字段/动作原语；读取视图缓存的 SSID/密码 |
| `ui_phonelink.c` | boot/会话状态机、常驻 FRAME_PUMP、热点就绪判定、HUD、7790/PM 收尾 |
| `phonelink_dlna.c/.h` | DLNA RAW：声明式钩子、两处补丁/撤销/轮询状态机 |
| `phonelink_web.c` | 7790 HTTP/JSON 非阻塞服务、鉴权/限速、静态页白名单、会话活动时间 |
| `phonelink_store.c` / `look_bundle.h` | 包库/上传/删除与 ZVLOOK01 校验（与 LUTMGR 同契约） |
| `phonelink_internal.h` | 地址/门禁/超时常量、内部原型 |
| `tools/phonelink_host_test.c`、`tools/test_phonelink.py` | 假 Host/MEM/HOOK/DLNA/HTTP 主机测试（含 BLE pending、门禁拒绝、启动/停止/回滚） |
