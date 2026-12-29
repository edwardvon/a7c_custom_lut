# phonelink 模块文档（`PHONELINK.7CM`）

> 状态：2026-12-28 统一入口合并、在线验证及实机全链路验证完成（Mi 10 实测热点 + DLNA + 7790 + 退出收尾）；
> 同日新增路线 B：boot 常驻 + 手机 BLE 写入自动调起（LowEnergy `pvtCoreBleSeWriteEvt` 内存钩子，A7C 无 CC08 不走近被动伴生）；
> 原独立 `DLNARAW.7CM` 已合并进本模块
> 并从发布包/页面入口移除（SD 卡升级时需删除旧 `DLNARAW.7CM`，避免与合并后的原生钩子冲突导致本模块装载回滚）。
> 蓝牙调起、热点启动、DLNA RAW、HTTP 管理服务（7790）四个功能的实现技术路径见 [IMPLEMENTATION.md](IMPLEMENTATION.md)；
> 对外接口（BLE GATT、CC06/CC07 凭据格式、7790 HTTP API、错误码与调用流程）见 [API.md](API.md)。

## 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `phonelink` / `zvc_mod_phonelink` |
| SD 文件 | `B:/7CM/MODS/PHONELINK.7CM`（中间产物 `build/ui_mods/phonelink.7CM`；已打包到 `prebuilt/sd/7CM/MODS/`；旧 `DLNARAW.7CM` 需从 SD 删除） |
| 加载策略 | **boot**（`A7C_UI_MOD_POLICY 1`，冷开机首帧装载并执行 `a7c_mod_init`；page7 手动入口保留） |
| page7 入口 | `PAGE`，route=0，order=25；入口标题暂复用 `ZVC_TXT_WEB_TITLE`（页面内标题「手机直连」；新增专用文案需重建 preload） |
| Host ABI | 7；服务依赖 `FS v2 / SD v1 / TIME v1 / MEM v2 / NET v1 / PM v1 / HOOK v1`（缺失时对应能力判空降级或拒绝启动） |
| 原生钩子 | `a7c_mod_hooks` 1 条：`ABS 0x0000b7b0`（im.elf IMDB 模块打开入口，Thumb 12 B 序言，REPLACE）；`a7c_mod_init` 缓存回放桩并重置会话状态（回放桩缺失返回 -1 整模块回滚）。另在运行期经 MEM v2 对 `libInfraBluetoothLowEnergy.so+0x2523C`（`pvtCoreBleSeWriteEvt`）做 8 字节 `ldr.w pc` 门禁钩子（见「BLE 写入触发」） |
| 资源（实测） | 容器 72,912 B（payload 72,864，span 102,400，重定位 13，stack_max 1,288 B），md5 `5171f58fd11b124c08e05ff3b995ee58`，`ram_budget=12288` |
| 控件预算 | 8 Panel + 16 Label（页面 7+14 + 原厂页叠加条 1+2；发布态合计 Panel 48/48、Label 86/96） |

## 入口与会话

入口二选一（共用同一 `pl_session_start()` 流程）：

- **page7「手机直连」按 OK**（手动）；
- **手机 BLE 写入触发**（自动，路线 B）：`phonelink_bt.c` 在 `libInfraBluetoothLowEnergy.so`
  映射且首 8 字节门禁（`2de9f04fadf51a6d`）一致后，用 MEM v2 在模块静态页生成 8 字节回放桩，
  将 `InfraBluetoothLowEnergyCommon::pvtCoreBleSeWriteEvt`（2.02 偏移 `0x2523c`，入口 4 字节对齐；
  GATT server 远端写请求入口）前 8 字节改为 `ldr.w pc,[pc,#0]` + handler；任意远端 GATT 写
  （CC02 控制包、CCCD 订阅等）进入即置 pending，然后经回放桩（Thumb 指针 `|1`）调用原函数。pending 由常驻 `FRAME_PUMP` 在 UI 线程消费并调用
  `pl_session_start()`；页面未打开也能启动，原厂视图创建时按需建层显示 HUD。
  库未映射时每 500 ms 重试、30 s 后放弃；安装后空闲帧泵每帧只检查 pending（零轮询）。
  A7C 2.02 GATT `8000CC00` 无 `CC08`，不采用原厂被动调起路线。

**启动（page7 或 BLE 触发）后**，模块自动完成：

1. `openView` 门禁：`libObj` 基址（宿主 `zvc_ui_libobj_base()`，缺失时 MEM v2 `module_base("libObj.so")`）+
   `libObj+0x140ddc` 前 16 字节与 2.02 固件一致；通过后调用
   `viewManagerIf::openView(0xB0, 0)`（`id 176 = viewSendToSmartphone.so`）切到原厂「发送到智能手机」视图；
   调用前经 MEM v2 校验并临时补丁 `viewUnified2.so+0x6aaa9c`（菜单项可用性检查 `isInvalid` → `return 0`），
   绕过 `ProductIsBootEnable` 对当前相机状态的拒绝（原厂热点/双端口就绪/停止/超时即写回原字节）；
   视图创建后等 `[view+0x306]==1`（`ProductInitialize` 完成），补与原厂入口一致的动作序列：
   写 `[view+0x154]=2` → `ProductAction(14)`（置 `15a` 等）→ `ProductAction(2)`（发
   `requestModelExecute(0xDD, 0xF01)` 并置 `15c=1`）；`+0x15c!=0` 视为原厂已发出；
2. 自动 arm 内置 DLNA RAW 补丁：原厂打开 `0x141`（DlnaControl）模块时经钩子解析
   `libInfraDlnaControl.so` 运行期基址 → 门禁 → 两处 L3 补丁，无需再进独立 DLNA RAW 菜单；
3. 启动 7790 管理服务（原 LUT 包库/网页/上传接口）与 `FRAME_PUMP`、PM 自动关机抑制；
4. 等待原厂链路真正就绪后才进入「服务中」：动作后宽限 4 s（实测热点约 3.2 s 出现），要求视图仍在
   视图池中、`15c=1`、DLNA RAW 补丁已生效（`dlna==2`）；超时 25 s 回滚并提示，避免假成功。

**状态机**：`IDLE → STARTING → SERVING → STOPPING → IDLE`

- **STARTING**：调用 `openView(0xB0,0)` 后原厂视图关闭自绘菜单视图，`leave()` 检测到切换标记返回
  `ZVC_UI_LEAVE_CLOSE_TO_VIEW`（阻止核心合成 MENU 重开自绘菜单把原厂视图顶掉）；
  每 100 ms 经 `pViewManager` 读视图池确认 `0xB0` 是否真正创建（`K`），创建后隐藏自绘层、
  保持门禁补丁并继续轮询 `+0x306/+0x15c`；`+0x306==1 && +0x15c==0` 时写 `154=2` 并补发
  `ProductAction(14)`、`ProductAction(2)`（`B`）；随后每 200 ms 轮询 DLNA 补丁状态，动作后宽限 4 s
  且 `15c=1`、视图仍在、DLNA 生效则进入 SERVING（此时恢复门禁补丁，`H`）；仅当
  `!switch_seen && !view_created && !dlna_seen` 满 2 s 才判定「原厂拒绝打开」快速回滚。
- **SERVING**：每 1 s 轮询 DLNA 库状态与视图池 `0xB0`；原厂视图退出（视图池消失或 DLNA 库卸载）
  自动收尾并记录「原厂发送到手机已退出，会话已结束」；离开页面保持会话（`leave()` 正常返回
  `CLOSE_TO_TAB7`）；可随时重新进入页面查看状态/手动停止。
- **停止**：
  - 页面 OK（幂等）：关闭 7790 → 撤销 DLNA 补丁（写回原字节）→ 释放 PM（`FRAME_PUMP` 保持注册供下一轮 BLE/手动触发）；
  - 10 分钟无请求超时（接受连接/活跃连接续期）：同上并合成 MENU（`a7c_ui_reopen_menu_tab7`）退出原厂视图；
  - 启动超时（25 s）：回滚 7790/补丁/PM/钩子，若已切到原厂视图则同样合成 MENU 退出；
  - 启动失败（端口占用等）：在调用 `openView` 前即回滚，不切屏。
- 重启后全部复原；停止后可再次一键启动（不依赖重启）。

## 公开行为说明

- 原厂「发送到智能手机」与 Wi-Fi/PC 遥控互斥：启动后相机 `wlan0` STA 断开并切到原厂等待连接画面，
  手机连接 `DIRECT-*` 热点后在同一热点（`192.168.122.1`）同时使用照片接收（64321/60151）、
  DLNA RAW 与 LUT 管理（7790）；退出后热点关闭，相机会重新接入原先保存的 Wi-Fi（实测有数十秒延迟，期间局域网不可达）。
- **BLE 凭据补全（供 App 自动入网）**：phonelink 的 BLE 触发绕过了原厂 GATT 握手，LowEnergy 的
  `m_wifiConnectionInfo` 不会由相机主程序填充（CC06/CC07 恒为 `02 00 00`）。帧泵在原厂视图动作后每
  500 ms 读取 `ViewSendToSmartphone` 缓存的 `INFO_DATA_WIFI_AP`（`view+0x1b0` SSID、`view+0x1d1` 密码），
  写入 `libInfraBluetoothLowEnergy.so` `.bss` 的 `m_wifiConnectionInfo`（base+`0x55BBC`，结构 0x68 B：
  `+0=1`、`+4=SSID`、`+0x25=KEY`）；写入成功后置位，会话停止时清零，不写任何诊断日志。
  CC06/CC07 随后返回 `[len+2,0,0] + 字符串`，App 在 BLE 触发后保持连接并轮询读取即可自动连接热点
  （2026-12-28 Android 端实测通过：触发 → 读出 SSID/密码 → 自动加入 `DIRECT-*` 热点）。
- 页面 UI 按「状态徽标 + 主卡 + 信息卡 + 底栏」组织：待机主卡显示橙色 `OK` 块、服务中主卡显示 `7790`
  块与 `网页口令`，下方信息卡按状态切换为三项能力（照片接收 / DLNA RAW / LUT 网页）、管理地址说明或
  错误提示（暗红底）；启动/停止中与错误文案均使用短句。
- 原厂视图显示期间，模块在独立透明叠加图层 `ZVC_PL_HUD` 底部显示左右两段「口令 XXXXXX」与
  「192.168.122.1:7790」，保留原厂二维码/连接信息；每 1 s 重排置顶，停止或原厂视图退出时自动收起。
  纯 BLE 触发且未进过 page7 时，帧泵在原厂视图创建后按需建层（`zvc_ui_pool_alloc`）同样显示 HUD。
  该图层创建时 `clear_flag` 必须为 0（用 1 会清屏遮住原厂页面；与 LCD HUD 叠加方式一致）。
- 7790 由 `FRAME_PUMP` 在原厂视图下推进（`lut_web_pump`）；发布版 `/api/v1/info` 只返回
  `ok / sd_mounted / dir / web_dir / port / version / web_assets / token_required`，不暴露内部诊断字段。
  上传 LUT 包支持 UTF-8 名称（ASCII 限 `[A-Za-z0-9._-]`，非 ASCII 为合法 UTF-8，总长 1..56 字节，不以 `.` 开头/结尾），
  中文名在 URL 中按 UTF-8 百分号编码。
- 10 分钟空闲超时仅由 7790 请求续期；若长时间只用 DLNA 照片接收而不访问 7790，到点会收尾并退出原厂视图。

## DLNA RAW 补丁（原 DLNARAW 合并）

`libInfraDlnaControl.so` 由固件按需加载（运行期基址不固定）；模块不写死基址、不做后台轮询：

| 名称 | 库内偏移 | 原字节 | 改为 | 作用 |
|---|---|---|---|---|
| 工厂分派 | `+0x3bd58` | `11 20` | `ef e7` | `.ARW` 命中后改走 `ContentHandlerPhotoImpl` 创建分支 |
| ARW 文件名偏移 | `+0x3d530` | `04 f5 35 73` | `04 f5 0b 73` | 改用 `RawInfo` 文件名 |

- 写入前读取 `base+0x3bd4c` 12 B 门禁（`c14928467944f0f74eeeb8b1`）+ 两处原字节，全部匹配才写；
  写失败/回读不符自动回滚第一处，disarm 失败保持一致状态；补丁仅驻留内存，重启即复原。
- 原厂打开 `0x141` 事件触发钩子补丁；帧泵轮询兜底（库已映射但为原版时自动补丁）；
  库重载到新基址自动重打；会话停止时撤销当前基址补丁。详细分析见 [PATCH_PATH.md](PATCH_PATH.md)。

## 文件职责

| 文件 | 职责 |
|---|---|
| `ui_phonelink.c` | 模块描述符、page7 入口、不透明「手机直连」页面、会话状态机（启动/就绪/退出检测/超时/停止）与常驻 FRAME_PUMP |
| `phonelink_bt.c` | 路线 B：BLE 写入事件 pending、LowEnergy `pvtCoreBleSeWriteEvt` 运行期 8 字节门禁钩子/回放桩安装（回放桩以 Thumb `|1` 调用）；写入 `m_wifiConnectionInfo` 供 CC06/CC07 返回 SSID/密码 |
| `phonelink_view.c` | `libObj` `openView(int,int)` 运行期门禁、`viewUnified2.so` 可用性门禁临时代码补丁（arm/restore）与 `openView(0xB0,0)` Thumb 调用；读取原厂视图缓存的 SSID/密码 |
| `phonelink_dlna.c/.h` | 合并后的声明式原生钩子、回放包装、DLNA 库基址解析、门禁与两处补丁/撤销状态机 |
| `phonelink_web.c` | 7790 薄 HTTP/JSON、token（SD `B:/7CM/WEB/CONFIG.TXT`）、会话活动时间 |
| `phonelink_store.c` | 包库/导入/激活/删除服务端逻辑（与 `lutmgr_store.c` 同契约源码副本） |
| `look_bundle.h` / `mod_mem.c` | ZVLOOK01 解析校验（与 LUTMGR 同规格）/ 模块最小 mem 原语 |

## 构建与测试

```powershell
python tools\build_ui_mod.py src\mods\phonelink
python tools\check_ui_modules.py
python tools\test_phonelink.py -v
python -m unittest tools.test_ui_mod_loader tools.test_ui_modules -q
```

`tools/phonelink_host_test.c` 使用假 Host 服务（FS/SD/MEM v2/TIME/NET/PM/HOOK）+ 假 `openView` 入口 +
假 DLNA 库内存，覆盖：init 回放桩校验、openView/DLNA 门禁拒绝、正常启动就绪（补丁字节 + 64321 探测 +
延迟就绪无假成功）、切视图 `leave` 语义、7790 HTTP 契约（含确认不暴露诊断字段）、手动停止、原厂视图退出自动收尾
（64321 关闭 / 库卸载两路）、空闲超时与请求续期、启动超时回滚、端口占用回滚、补丁施加/撤销字节校验、
BLE 写入 pending 自动启动（页面关闭也生效）与残留 pending 清理。

## 部署与已知边界

- 把 `prebuilt/sd/7CM/` 复制到 SD 卡，并**删除 SD `B:/7CM/MODS/DLNARAW.7CM`**（已合并，避免同站点钩子冲突）；
  本版改为 boot 策略，**需冷重启**生效（仅打开菜单扫描不会在开机帧泵注册 BLE pending 消费）。
- 已实机验证（2026-12-28）：Mi 10 写 `CC02` 后相机自动进入「发送到智能手机」并起热点、7790 与 64321；
  升级后建议先确认运行时补丁 literal 为偶地址（`& 1 == 0`）。若 SD 实际仍是旧包（70,976 B，旧 md5 `140557cf`），
  补丁会写奇数 handler 地址，首次 BLE 写入即死机；当前版（UI 重构 + UTF-8 包名）为 72,912 B / md5 `5171f58fd11b124c08e05ff3b995ee58`
  （含 CC06/CC07 SSID/密码补全与新版界面，需 App 侧保持 BLE 连接读取）。
- BLE 触发要求在开机后 30 s 内 `libInfraBluetoothLowEnergy.so` 已映射且门禁一致（正常开机蓝牙开启即满足）；
  不支持/门禁不符时静默保持不可用状态，不影响 page7 手动入口。
- 7790 泵依赖 UI 帧：会话期间靠 `auto_poweroff_inhibit` 阻止自动休眠；手动待机/关机或 PM 服务缺失时 7790 随帧泵停止。
- 启动就绪判定依赖原厂视图仍在视图池、`[view+0x15c]==1` 与 DLNA RAW 补丁生效（`dlna==2`），不再以 64321 监听作为门禁；
  若原厂固件行为变化（库不退、视图退出不清理），需按 55 文档同步调整探测策略。
- 发布版清理：已移除常驻诊断日志（`/tmp/wifi_shell/pl_diag.log` 不再创建/写入）和 `/api/v1/info` 的
  `pump/sess/dlna` 调试字段；模块只保留正式功能，不写测试/诊断文件。host 测试桩仅存在于 `tools/` 且由
  `PHONELINK_HOST_TEST` 编译开关隔离，不在发布模块中。
