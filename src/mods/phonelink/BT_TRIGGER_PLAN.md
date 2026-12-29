# PHONELINK 蓝牙调起方案与上机验证指引

> 日期：2026-12-28
> 适用：ILCE-7C fw 2.02 / `PHONELINK.7CM`
> 状态：路线 B 已实现并实机验证完成（2026-12-28）；路线 A 被动伴生方案与只读验证步骤仅作历史存档，未实施。

## 0. 上机结论与路线切换（2026-12-28，Mi 10 adb 实测）

最小 BLE 测试 APK（原 `tmp/ble_test/`，直接连已绑定相机设备；测试后已连同手机安装卸载清理）实测结果：

- 相机 A7C 2.02 GATT 服务：`8000cc00` 下仅 `CC01`(notify)、`CC02`(write)、`CC05`(notify)、`CC06`/`CC07`(read)，外加 FTP 组 `CC21..CC2C/CC40`；另有 `dd00`、`ff00`、`ee00` 服务。**确认没有 `CC08`（也没有新版机型的 `CC03/CC09/CC0A/CC0B/CC0C`）**。
- 基线读数：`CC01` notify=`05 01 01 00 00 00`，`CC05` notify=`04 00 00 00 00`，`CC06`/`CC07` read=`02 00 00`（未起 Wi-Fi AP）。
- 写 `CC02` 测试包 `03 08 0E 00`（匹配固件 `m_actProtocolTable` 的 0x080e 槽）返回 GATT 状态 **0x90**：`pvtSendEventOfActCmd(0x0100007F)` 因无 profile 监听者失败。A7C 不能照抄新机型的 `CC08=[01]` Wi-Fi 握手。

**决策：不走路线 A，转路线 B**——保留现有 `openView(0xB0)` + 动作 14/2 全流程，只把入口从 page7 按键换成 BLE 事件触发；`7790` 与 `DLNA RAW` 沿用现有 `pl_session_start()`/`pl_dlna_arm()` 机制，不需要 passive 伴生改造。下文路线 A 内容仅作存档。

### 0.1 实施结果（2026-12-28）

- 已实施路线 B：`PHONELINK.7CM` 改 boot（`A7C_UI_MOD_POLICY 1u`），`a7c_mod_init` 注册常驻轻量帧泵；
  `phonelink_bt.c` 监听 `libInfraBluetoothLowEnergy.so` 的 `pvtCoreBleSeWriteEvt`（2.02 偏移 `0x2523C`，
  GATT server 远端写请求入口；`Cl*Evt` 是客户端方向，手机写不会进入）：
  8 字节门禁 `2de9f04fadf51a6d` + MEM v2 回放桩 + `ldr.w pc` 入口补丁；手机侧任意 GATT 写
  （CC02 控制包 / CCCD 订阅）进入即置 pending，由帧泵自动调 `pl_session_start()`。
  （首版曾挂 `pvtSendEvent` + `0x30000001/+0x7C==1`，实机一轮测试导致相机死机：排查为模块回放桩调用未置 Thumb bit0
  （`g_bt_replay = sa` → 以偶地址 ARM/非法指令进入），已修复为 `sa | 1u` 并增加回放桩写后回读校验。
  随后一轮误挂 `pvtCoreBleClWriteEvt`（客户端方向，手机写入不会进入），相机正常但未触发；
  更正为 GATT server 远端写入口 `pvtCoreBleSeWriteEvt`。第三轮实机（wifi shell 确认钩子已装、门禁通过）
  仍导致 im.elf 退出：module 由 zig cc 默认 ARM 模式编译，patch 里又强行 `handler|1` 把 ARM 入口当 Thumb 执行；
  已改为写 C 函数指针原值（ARM 偶地址），wifi shell 前确认过补丁内存与 B 1 诊断。）
- 空闲帧泵压力：钩子安装后每帧只检查一个 pending 字节；库未映射时 500ms 重试、30s 后放弃（之后零轮询）。
- 主机单测新增 BLE 写入 pending 场景并通过；prebuilt 已重建为最终版（`PHONELINK.7CM` 70,972 B / md5 `e1c148d6797359ab02ddda27a580280e`）；实机验收与部署核对见 §6。

## 1. 目标

现有 `PHONELINK` 唯一入口是 page7「手机直连」按 OK → `openView(0xB0)` 拉原厂 Send to Smartphone（热点 + DLNA + 7790 + DLNA RAW）。本方案研究并规划：

1. 能否改由**手机侧蓝牙**调起相机进入传输/连接态，而不必在相机上按 OK；
2. 若走原厂蓝牙调起（路线 A），`7790` 与 `DLNA RAW` 如何自动启动并跟随原厂会话收尾。

## 2. 固件侧静态依据（2.02 离线）

- **BLE GATT Wi-Fi 握手服务**（`lib/libInfraBluetoothLowEnergy.so`）：
  - `DICameraDeviceControlService` 属性表（`.data 0x47eb8`，7 项）：`CC01` notify、`2902`、`CC02` write、`CC05` Wi-Fi 状态 notify、`2902`、`CC06` SSID read、`CC07` 密码 read；服务 UUID `8000CC00-CC00-FFFF-FFFF-FFFFFFFFFFFF`。
  - 写 `CC02` → `pvtSeReqWriteEvt`（库内 `0x2eef8`）；`pvtSeSendNotifyWifiStatus` 发 `CC05`；`SeSetTransMode`（`0x29b4c`）由高层 `jobServerSetInfo` 写入 `m_transMode`（`0x59288`）。
- **高层模型**（`lib/libObj.so`）：
  - `ModelDlnaServer`（0xDD/221）含传输模式名 `TransModeBT` / `TransModeBTPanelOff`（rodata `0xfa18eb` / `0xfa18f7`）与 `TransModeCmd`（`0xf04b2c`），以及 `CreMTP/DesMTP`、`START/END TRANSFER`、SoftAP/WPS 等测试项。
  - `ModelRemoteAsync` / `ObjRemoteAsyncInfraBTLE` 提供 `setTransMode <NORMAL|BT_PANEL_OFF|BT|ERROR>`、`setWifiMode <OFF|SINGLE|MULTI|LIVE>`、`setSetBtTransInfo <result> <ssid> <key>`、`setBtRemotePowerMode`、`cancelRemotePowerOff`、`setBtProfile` 等。
  - 输入键表存在 `KEY_BTLE_PWR_ON = 0x70F3`（键表 `0x1451c5c` 区域）。
- **关机态蓝牙唤醒**：`libInfraBluetoothWoLEBoot.so`、`libInfraBluetoothCore.so::CBTWoLE`、启动分区 `wole_app.bin`；菜单文案 `Send to Smartphone Func. → Cnct. during Power OFF` 说明关机时可由手机 BLE 连接并浏览/传输图像（面板保持关闭）。
- **边界**：`libInfraBluetoothClassic.so` 不存在，经典蓝牙音频/HID profile 未启用；BLE 只承载控制/状态/凭据，不适合作 RAW/LUT 数据通道。

## 3. 路线对比

| 路线 | 触发方式 | 相机侧形态 | 结论 |
|---|---|---|---|
| **A 原厂蓝牙调起 + 被动伴生** | 手机（Sony App 或 BLE client）经 BLE 触发原厂传输/唤醒 | 原厂 `ModelDlnaServer` + 热点 + DLNA（可能面板关闭）；`phonelink` 常驻检测 DLNA 加载，自动 arm RAW 补丁 + 起 7790 | 改动小，不碰 `openView` 门禁；**需先上机确认原厂确实加载 0x141 / 64321** |
| **B BLE 事件触发 `pl_session_start()`** | 自定义 BLE 客户端写 CC02（或连接事件）→ 相机侧钩子置 pending | 仍走现有 `openView(0xB0)` + 动作 14/2 全套 | 体验与现有完全一致；需 hook BLE/上层模型并把模块改为 boot 常驻 |
| C 纯蓝牙数据通道 | BLE GATT 直接传文件 | — | 不采用：带宽/协议都不支持，RAW 与 LUT 仍须 Wi-Fi |

## 4. 路线 A：7790 与 DLNA RAW 的被动启动设计（已废弃，仅存档）

### 4.1 总思路

`PHONELINK.7CM` 由 **on_demand** 改为 **boot 常驻**（`A7C_UI_MOD_POLICY 1u`），开机第一帧即：

- 安装 `im.elf 0xb7b0` IMDB 打开钩子（已有 `a7c_mod_hooks`）；
- 让 DLNA RAW 补丁进入 **passive armed**（`g_armed=1`）；
- 注册常驻 `FRAME_PUMP`。

原厂蓝牙链路加载 `libInfraDlnaControl.so`（IMDB `0x141`）时：

- 钩子回调 `pl_dlna_im_open_hook` → `pl_dlna_im_open_done(0x141)` 解析基址、过门禁、写两处 RAW 补丁，并置事件标志；
- 帧泵（UI 线程）看到标志/DLNA enabled 后调用 `lut_web_start()` 起 7790、`pl_pm_inhibit()` 抑制自动关机；此后每帧 `lut_web_pump()`；
- DLNA 库卸载 / 服务消失 / 空闲超时后：`lut_web_stop()`、`pl_pm_release()`，回到被动空闲。

### 4.2 启动时序

| 时机 | 动作 |
|---|---|
| 第一帧（boot 装载） | `a7c_mod_init`：`pl_dlna_init()` 缓存回放桩；`pl_dlna_passive_arm()` 置 armed；注册常驻帧泵；不启动 7790。 |
| 手机 BLE 调起 | 原厂 WoLE/BLE handoff → `ModelDlnaServer`（`TransModeBT`/`TransModeBTPanelOff`）→ 打开 IMDB `0x141` → 加载 `libInfraDlnaControl.so`。 |
| 钩子回调 | 回放原函数 → `module_base("libInfraDlnaControl.so")` → 门禁校验 → 写补丁 → 置事件标志（**回调内只置标志，不做 socket/UI**）。 |
| 帧泵轮询 | 检测到 DLNA armed/enabled 且 7790 未起：`pl_dlna_arm()` → `lut_web_start()`（监听 7790、申请工作区、SD `CONFIG.TXT` 口令）→ `pl_pm_inhibit()` → 进入 passive 服务态。 |
| 使用中 | 每帧推进 `lut_web_pump()`；手机连 `DIRECT-*` 后访问 `192.168.122.1:7790`；64321/60151 的 DLNA 拉取已带 RAW 补丁。 |
| 收尾 | DLNA 卸载（`module_base` 失败/`pl_dlna_poll()==UNLOADED`）、64321/60151 释放或空闲超时 → 停 7790、释放 PM、清 passive 态；库重载时钩子/轮询自动重打补丁。 |

### 4.3 代码改动点（尚未实施）

| 文件 | 改动 |
|---|---|
| `phonelink_internal.h` | `A7C_UI_MOD_POLICY 0u → 1u`（boot 常驻）；增加 passive 会话状态/标志。 |
| `phonelink_dlna.c` | 增加 `pl_dlna_passive_arm()`（`pl_dlna_init` 后直接 `g_armed=1`）；钩子成功补丁后置 `volatile` 事件标志并提供 `pl_dlna_take_open_event()`；passive 停止时不强制 disarm。 |
| `ui_phonelink.c` | `a7c_mod_init` 注册常驻帧泵；`pl_pump_cb` 增加 passive/IDLE 分支（节流 500 ms～1 s 检查 DLNA 状态；启动/停止 7790 与 PM）；`pl_session_stop` 区分手动/passive；页面在 passive 态显示「蓝牙已调起 · 服务中」，OK 不再调 `openView`。 |
| `phonelink_web.c` | 无需改逻辑；确认 `listen_tcp(7790)` 全接口监听；`local_ip()` 只读 `wlan0`，p2p 下可能为空，手机侧固定用 `192.168.122.1`。 |
| 测试/文档 | `phonelink_host_test.c`、`test_phonelink.py` 增加 passive 用例；更新 README/`src/mods/README.md`/`check_ui_modules.py` 的加载策略；重建 `PHONELINK.7CM` 与 prebuilt。无需改 preload。 |

### 4.4 边界与待确认

1. 原厂蓝牙调起是否真的加载 `libInfraDlnaControl.so` 并监听 64321/60151；若不加载（走纯 MTP/其他路径），RAW 钩子无对象可打，只能转路线 B。
2. 屏灭（`BT_PANEL_OFF`）时 HUD 不可见：7790 口令需预先知道（SD `B:/7CM/WEB/CONFIG.TXT`）或改为固定口令。
3. 现有 10 分钟空闲超时只由 7790 请求续期；passive 模式下纯 DLNA 传输不经过 7790，应改为 DLNA 存活/64321 活跃即续期。
4. boot 常驻增加约 68 KB 模块体 + 每帧轻量回调；`module_base()` 读 maps 较重，轮询须节流，实时性靠钩子事件标志。
5. 帧泵只在手动会话内注册的现状需改为常驻；`a7c_ui_hook_add` 需要模块 owner 上下文，需确认 `a7c_mod_init` 调用时 loader 已设置，并在主机测试覆盖。

### 4.5 路线 B 实施要点（最终版，初版草案存档见 git 历史）

1. **模块常驻**：`A7C_UI_MOD_POLICY` 已改 `1u`（boot），`a7c_mod_init` 注册常驻 `FRAME_PUMP`；不打开 page7 也生效。page7 手动入口保留，共用同一套会话逻辑。
2. **触发源**：最终采用手工 MEM v2 门禁补丁 `libInfraBluetoothLowEnergy.so` 的 `pvtCoreBleSeWriteEvt`（2.02 偏移 `0x2523C`，GATT server 远端写入口）；初版评估的 libObj BLE 消费函数与 `pvtSeReqWriteEvt`（`0x2eef8`）均未采用。回调里只置 `volatile` pending 标志并透传原函数，不调用任何 UI/网络 API。库基址随机，故由模块自带回放桩并 `protect` 静态页可执行。
3. **帧泵消费**：常驻帧泵每帧检查 pending；会话进行中或已在动作流程则忽略。否则在 UI 线程启动现有 `pl_session_start()`（`openView(0xB0)` + 动作 14/2 全套）；`DLNA RAW` 与 `7790` 自动按现有流程启动/收尾。
4. **手机侧**：BLE 测试 APK 已验证写 `CC02` 可触发（回包 `status=144` 不影响相机侧钩子）；正式 App 写任意 GATT 写操作或 CCCD 订阅即可。测试 APK 已清理。
5. **测试/文档**：`phonelink_host_test.c` / `test_phonelink.py` 已增加「BLE 写入 pending → 帧泵启动会话」用例；`check_ui_modules.py`、README、prebuilt 均已更新。

## 5. 相机侧只读验证指引（路线 A 前置判定，已废弃仅存档）

> 纪律：仅 L1 只读侦察。不写 flash、不写 Backup、不改 `/tmp_bt` 下的 `DEBUG`/`NOTLOAD`/`ble_local_keys`；不碰 `/dev/mem` 探测内核 VA；需要重启时只用 `busybox reboot -f`（禁止 `busybox reboot`）。测试结束退出传输模式；如临时写 `/tmp` 文件须记录并删除复读。

### 5.1 前置状态

1. 相机：关闭 PC Remote / 保持与 PC 的 Wi-Fi 不冲突；确认电池充足。
2. 相机菜单：
   - `Network → Bluetooth → Bluetooth Function = On`；
   - 与手机（Mi 10，装 Imaging Edge Mobile）完成配对（`Pairing` 菜单或 App 注册相机）；
   - `Network → Bluetooth → Bluetooth Rmt Ctrl = Off`（公开资料：开启时 CC00 控制服务可能被禁用）；
   - `Send to Smartphone Func. → Cnct. during Power OFF = On`；
   - 如需关机唤醒：`Remote Power Set = On`；
   - 飞行模式 Off。
3. 手机：关闭移动数据（与现有 Mi 10 热点探针做法一致），准备可连 `DIRECT-*` 热点。
4. 确认相机 shell（7777）可用：先在相机普通 Wi-Fi 下确认 `7777` 端口有响应（`wifi_shell`/`SHELL.7CM` 已运行）；记下相机侧只读检查入口。

### 5.2 基线采集（触发前）

在相机 shell 或手机 adb（能访问相机时）执行并保存：

```sh
# 进程与蓝牙栈
ps | grep -E 'bsa_server|im.elf'
ls -l /tmp_bt
# 网络（十六进制端口：64321=0xFB41, 60151=0xEAF7, 7790=0x1E6E, 7777=0x1E61）
cat /proc/net/tcp
ls /sys/class/net
# 已加载相关库（im.elf pid 以实际为准）
cat /proc/$(pidof im.elf)/maps | grep -iE 'Dlna|Bluetooth|viewUnified'
```

记录：触发前应无 `p2p-p2p0-0`、无 64321/60151 监听、无 `libInfraDlnaControl.so` 映射。

### 5.3 触发与观测

1. **开机态**：手机 Imaging Edge Mobile 通过蓝牙连上相机（App 显示已连接/相机名），在 App 内执行「传输图像/浏览相机」类操作（不要先在相机上按 Send to Smartphone）。若需要，手机按 App 指引加入相机 `DIRECT-*` 热点（或由 App 自动完成，Mi 10 上可用 `adb shell ip addr` 确认拿到 `192.168.0.x/16`、网关 `192.168.122.1`）。
2. 触发后通过 `192.168.122.1:7777`（如仍可达）或手机侧探针复查 5.2 的同一组命令，并额外执行：

```sh
# 手机(adb shell)侧：
ip addr; ip route
curl -sS -m 5 -o /dev/null -w '%{http_code}\n' http://192.168.122.1:64321/dd.xml
curl -sS -m 3 -o /dev/null -w '%{http_code}\n' http://192.168.122.1:64321/
# 相机 shell 侧：
cat /proc/net/tcp
cat /proc/$(pidof im.elf)/maps | grep -iE 'Dlna|Bluetooth|viewUnified'
ls /sys/class/net
# 记录屏/界面状态：原厂 Send to Smartphone 画面？面板是否熄灭？
```

3. **关机态（可选第二步）**：相机正常关机，等待 5 s；用同一 App 发起连接/传输（若 `Cnct. during Power OFF` 生效，相机应被唤醒；面板可能不亮）。手机加入热点后重复上一步检查。
4. 测试结束：在 App/相机退出传输；确认 64321/60151 与热点释放；相机恢复正常待机。

### 5.4 判定矩阵

| 观测 | 判定 |
|---|---|
| 出现 `p2p-p2p0-0` 且 `192.168.122.1/16`；`/proc/net/tcp` 有 `0xFB41`(64321) 与 `0xEAF7`(60151) 监听；`maps` 出现 `libInfraDlnaControl.so`；手机 `64321/dd.xml` 返回 200 | **原厂蓝牙确实走 DLNA/Send to Smartphone 同一套服务，路线 A 可行**，进入 passive phonelink 实现 |
| 出现热点/其他端口（如 PTP/IP 15740 或仅 MTP），无 `libInfraDlnaControl.so`、无 64321 | 原厂蓝牙走的是别的传输模式，DLNA RAW 补丁无对象；**转路线 B**（BLE 事件钩子触发 `openView(0xB0)`） |
| App 连不上/相机不唤醒 | 记录 `ps|grep bsa_server`、`/tmp_bt` 文件、设置项配对状态；先排查配对/WoLE 设置，再决定是否继续 |
| 有 64321 但无 7790（预期） | 正常：7790 属于尚未改动的 phonelink 被动伴生，占位 0x1E6E 不应出现 |

### 5.5 通过后的下一阶段验收（实现 passive 后）

1. 部署新 `PHONELINK.7CM`（boot 策略）+ 重启；不打开 page7。
2. 蓝牙触发后：`/api/v1/info`（带 SD 口令）应显示服务存活；`sess`/`dlna` 诊断字段反映 passive 态；64321 与 7790（0x1E6E）同时监听。
3. 通过 DLNA 拉一张 `.ARW`，验证 RAW 补丁生效（与现有 Send to Smartphone 的 RAW 验收相同）。
4. 退出后：7790 释放、PM 释放、无残留；可再次蓝牙触发重复进入。

## 6. 路线 B 实机验证（2026-12-28）

- 触发：Mi 10 `com.a7c.bletest/.MainActivity --es write_hex 00` 写 `CC02`（回包 `status=144` 即 GATT 0x90，但服务端仍进入 `pvtCoreBleSeWriteEvt`）。
- 结果：相机进入原厂「发送到智能手机」界面并显示 DIRECT SSID/密码；`/tmp/wifi_shell/pl_diag.log` 记录 `S 694700 0 / V 0 / A 0 / W 0 / P 0 / O 0`；`/proc/net/tcp` 见 64321(`0xFB41`)、60151(`0xEAF7`)、7790(`0x1E6E`)、7777(`0x1E61`) 监听；手机侧 `http://192.168.122.1:7790/` 返回 200，`http://192.168.122.1:64321/` 返回 `SonyImagingDevice` 404（DLNA RAW 服务已起）。
- 部署核对：当轮 SD 卡实际仍为旧包（运行时 `pl_bt_poll` 含 `orr r0,r0,#1`，补丁 literal 为奇数 `0x0e007855`）；临时 L3 将 literal 改为偶地址 `0x0e007854` 后验证通过。换成新包（`PHONELINK.7CM` 70,972 B，md5 `e1c148d6797359ab02ddda27a580280e`）后需确认运行时 handler literal 为偶地址（`& 1 == 0`），否则仍会死机。
- 新包复测（2026-12-28 晚）：新包生效（模块 ELF `e_shoff=0x111ec`，literal `0x0e007854`）；连续 2~3 次 BLE 触发与 MENU 退出均正常，退出日志为 `J`（视图池消失）→ `X`（VIEW_EXIT 收尾），热点关闭后相机重新接入局域网。注意 `pl_diag.log` 会在下次 boot 被 `M/B` 覆写。
- 凭据补全（2026-12-28 深夜）：Android 实测触发后 CC06/CC07 始终返回 `02 00 00`。固件分析确认 CC06/07 读
  `libInfraBluetoothLowEnergy.so` `.bss` 的 `m_wifiConnectionInfo`（base+`0x55BBC`），只有
  `jobDICamServerNotifyInfo`/`SeNotifyInfo` 收到相机主程序 Wi-Fi 通知时才填充；phonelink 绕过原厂 GATT
  握手，主程序不下发该通知。改为帧泵轮询原厂视图缓存（`view+0x1b0` SSID / `view+0x1d1` KEY，来自
  `INFO_DATA_WIFI_AP`），经 MEM v2 写入 `m_wifiConnectionInfo`（`+0=1`、`+4=SSID`、`+0x25=KEY`），
  会话停止清零；App 触发后保持 BLE 连接轮询读 CC06/CC07 即可拿到 SSID/密码并自动连接热点。
  新包 73,164 B / md5 `b569c84c742d1a790e074bd1ee875e38`。Android 端已实测通过（2026-12-28）：
  触发后成功读到 SSID/密码并自动加入 `DIRECT-*` 热点。
- **发布版清理（2026-12-29）**：移除常驻诊断日志 `/tmp/wifi_shell/pl_diag.log`（不再创建/写入）与
  `/api/v1/info` 的 `pump/sess/dlna` 调试字段；发布模块为 70,960 B / md5
  `25e31ba10825af961282cc83fcac0509`。上文带日志标签的记录均为旧调试版本历史，不再适用于发布版。
- **UI 重构（2026-12-29）**：页面改为状态徽标 + 主卡 + 信息卡 + 底栏，错误提示改用短句；HUD 拆为左右两段
  口令/地址。控件预算升至 8 Panel + 16 Label；7790 上传包名扩展为 UTF-8（1..56 字节，支持中文），当前模块
  72,912 B / md5 `5171f58fd11b124c08e05ff3b995ee58`。
- 测试残留已清理：相机 `/tmp/wifi_shell/pl_diag.log` 删除；Mi 10 卸载 `com.a7c.bletest`；本地 `tmp/` 测试脚本/`tmp/ble_test`/`build/tmp_dbg` 删除。
