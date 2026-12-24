# DLNA RAW 补丁实现路径（`dlna_raw` / `DLNARAW.7CM`）

> 面向 ILCE-7C 固件 2.02。模块规格见 [README.md](README.md)，协议侧细节见 `sony_ptp_ip/docs/DLNA_MEDIASERVER_NOTES.md` §7。
> 本文只讲「补丁是怎么落地的」：从固件定位、方案取舍、模块调用链到端到端验证与回退。

## 0. 一句话

不改任何固件/库文件，也不用刷写 flash：把 `DLNARAW.7CM` 放进 SD，由 `im.elf` 进程内的命令型 7CM 模块经 **MEM v1 服务**写两处 **L3 运行时内存补丁** 到同进程映射的 `libInfraDlnaControl.so`，让 DLNA MediaServer 的 `/ORG_<name>.ARW` 从 404 变为 200，返回原生 ARW（与相机 FTP 推送原件 SHA256 一致）。补丁只驻留内存，相机重启即复原。

## 1. 为什么需要补丁

原厂 DLNA MediaServer 的行为（详见协议笔记 §7.1/§7.2）：

1. `ContentDirectory` 只把照片合并成 `.JPG` 条目，资源只有 `image/jpeg`；直接请求 `/ORG_<name>.ARW?...` 固定返回 404。
2. `ContentHandlerFactoryImpl::CreateContentHandler` 按扩展名分派时，`.ARW` 分支落到 `ErrorHandlerImpl("404")`，而 `.JPG`/`.MPO` 走 `ContentHandlerPhotoImpl`。
3. `ContentHandlerPhotoImpl::Open` 其实已有 `.ARW` 分支（类型 3），但拼装文件路径时读的是 `profile+0x174`（`MpoInfo` 文件名），正确的 `RawInfo` 文件名在 `profile+0xcc`（疑似从 `.MPO` 分支复制后漏改偏移）。

因此只要修掉「工厂分派」和「文件名偏移」两处，固件自带的 `.ARW` 处理路径就能跑通。

## 2. 实现路线：L3 运行时补丁 + 7CM 模块

| 路线 | 做法 | 取舍 |
|---|---|---|
| L4 flash 改写 | 直接修改 `av-cam` 分区里的 DLNA 库字节，持久生效 | 需备份/校验/审核，风险高；固件升级即失效；**未采用** |
| **L3 运行时补丁（本实现）** | 7CM 模块在 `im.elf` 进程内用 MEM v1 写两处内存字节；每次开机/进入会话后手动打开开关 | 零 flash 库改写、重启复原、可随时撤销、有门禁与回滚；代价是每次开机需在菜单里点开一次 |

路线可行的前提：

- `libzvc_preload.so` 已注入 `im.elf`，UI 核心与 `DLNA RAW` 模块都运行在 `im.elf` 进程内，与 DLNA 控制库（`libInfraDlnaControl.so`）同进程，可直接按运行期 VA 读写其代码段。
- `libInfraDlnaControl.so` 在固件 2.02 上固定映射基址 `0x0e266000`（无 ASLR），偏移可以直接写死在模块头里。
- 模块是 on_demand 加载的 **`CMD` 命令型模块**：不占控件/Label 预算，复用核心通用命令页渲染；开关状态由核心每帧经 `get` 回调读取。

## 3. 固件定位路径（两处补丁与门禁）

定位手段：真机 `/proc/<im.elf>/maps` 确认基址（实机 PID 162，`r-xp ... 00000000` 行），静态分析 `libInfraDlnaControl.so` 得到分派与 `Open` 两段代码，并用离线脚本 `sony_ptp_ip/examples/offline_test_dlna_arw_patch.py` 逐项验证。

| 名称 | 运行期地址 | 原字节 | 改为 | 含义 |
|---|---|---|---|---|
| 工厂分派 | `base+0x3bd58` | `11 20`（`movs r0,#0x11`） | `ef e7`（`b 0x3bd3a`） | `.ARW` 命中后不再进 404 错误分支，改走 `ContentHandlerPhotoImpl` 创建分支 |
| ARW 文件名偏移 | `base+0x3d530` | `04 f5 35 73`（`add.w r3,r4,#0x2d4` → `profile+0x174`，`MpoInfo` 文件名） | `04 f5 0b 73`（`add.w r3,r4,#0x22c` → `profile+0xcc`，`RawInfo` 文件名） | `.ARW` 路径改用 `RawInfo` 文件名拼装 |
| 门禁窗口 | `base+0x3bd4c` | 12 B：`c1 49 28 46 79 44 f0 f7 4e ee b8 b1` | 只校验不修改 | 确认映射/固件确实属于目标版本后再允许写入 |

常量集中在 [dlna_patch.h](dlna_patch.h)：

```c
#define DLNA_RAW_BASE            0x0e266000u
#define DLNA_RAW_OFF_GATE        0x3bd4cu
#define DLNA_RAW_GATE_LEN        12u
#define DLNA_RAW_OFF_PATCH1      0x3bd58u
#define DLNA_RAW_OFF_PATCH2      0x3d530u
#define DLNA_RAW_PATCH1_LEN      2u
#define DLNA_RAW_PATCH2_LEN      4u
```

验证顺序（离线真机脚本已实证）：只打工厂分派仍 404（因为 `.ARW` 路径读错文件名偏移）；两处都打后 `/ORG_DSC00450.ARW?...` 返回 200、24,910,592 B、头 `II*\0`（`Content-Type` 仍是沿用 RAW 模板的 `image/jpeg`，客户端需按扩展名/TIFF 魔数判断）。

## 4. 模块内实现路径

### 4.1 装载与入口

- 容器声明：`A7C_UI_MOD_REQUIRED_ABI = 7`、`A7C_UI_MOD_SERVICES = {{A7C_UI_SVC_MEM, 1u}}`、`A7C_UI_MOD_POLICY = 0u`（on_demand，首次打开菜单时由核心装载）。
- 导出 `zvc_mod_dlna_raw`：id `dlna_raw`，kind `ZVC_UI_KIND_CMD`，route `0`，order `50`，`panel_budget=0` / `label_budget=0` / `ram_budget=0`。
- 导出 `a7c_mod_page7`：登记 page7「DLNA RAW」`PAGE` 入口（order 50）。当前共 5 条入口，实际显示时经前 2 条 + 末行「更多功能」hub 到达。
- 导出 `a7c_mod_cmds`：两行命令，由核心通用命令页渲染：

| id | 类型 | 文案 | 行为 |
|---|---|---|---|
| 1 | `TOGGLE` | `ZVC_TXT_DLNA_PATCH`（DLNA RAW 支持） | `get`：状态为 ENABLED 返回 1；`set(1)` → `dlna_raw_apply`，`set(0)` → `dlna_raw_restore` |
| 2 | `CYCLE`（只读） | `ZVC_TXT_DLNA_STATUS`（补丁状态） | `get`：返回 0/1/2；`set` 忽略并返回 0；选项文案 `ZVC_TXT_DLNA_ST_{UNLOADED,ORIGINAL,ENABLED}`（未加载/原版/已启用） |

### 4.2 服务获取

```text
dlna_raw_mem()
  └─ a7c_ui_service_get(A7C_UI_SVC_MEM, 1u)
       ├─ NULL → 放弃（状态显示「未加载」）
       ├─ svc->version < 1 或 svc->size < sizeof(A7cUiService) → 放弃
       └─ vt->read / vt->write 任一为空 → 放弃
```

所有读写都走 MEM v1 `A7cUiMemVt.read/write`（宿主负责页写权限并在写后校验），模块自身不直接碰 `/proc/<pid>/mem`。

### 4.3 状态机 `dlna_raw_state()`

```text
读 base+0x3bd4c 12 B 门禁
  ├─ 失败或字节不符            → UNLOADED(0)「未加载」
  └─ 读两处补丁点
       ├─ p1=ef e7 且 p2=04 f5 0b 73        → ENABLED(2)「已启用」
       ├─ p1=11 20 且 p2=04 f5 35 73        → ORIGINAL(1)「原版」
       └─ 其他（半套/未知字节）              → UNLOADED(0)「未加载」
```

### 4.4 施加补丁 `dlna_raw_apply()`

1. 已 ENABLED → 幂等返回 0；非 ORIGINAL → 返回 -1（不写）。
2. 先写 `patch1`（工厂分派）：`.ARW` 分支只有先被路由到 `ContentHandlerPhotoImpl` 才会执行 `Open` 里的第二处逻辑。
3. 再写 `patch2`（文件名偏移）；若 `patch2` 写失败 → 把 `patch1` 回写为原字节 `11 20` 后返回 -1。
4. 写后重新执行 `dlna_raw_state()`，若结果不是 ENABLED（例如回读校验不符）→ 两处都回写原字节，返回 -1。

### 4.5 撤销补丁 `dlna_raw_restore()`

1. 已 ORIGINAL → 幂等返回 0；非 ENABLED → 返回 -1（不写）。
2. 把 `patch1`、`patch2` 依次回写原字节。
3. 若 `patch2` 回写失败 → 把 `patch1` 回写回补丁态 `ef e7`，保持两处状态一致，返回 -1。
4. 回读状态不是 ORIGINAL → 返回 -1。

### 4.6 生命周期

`CMD` 模块没有 `leave` 卸载钩子，退出菜单不会自动回滚；补丁留在内存里，随后直接进 Send to Smartphone 模式即可使用。要恢复原版，在本页把「DLNA RAW 支持」关掉，或直接关机重启。

## 5. 端到端链路

```text
开机（preload → zvc_boot → ui_core）
  └─ 打开第 7 页签「扩展模块」→ 更多功能 → DLNA RAW（on_demand 装载 DLNARAW.7CM）
       └─ 打开「DLNA RAW 支持」→ MEM v1 写两处补丁 → 状态翻为「已启用」
            └─ 相机进入 Send to Smartphone（热点 192.168.122.1，DLNA :64321 / 内容 :60151）
                 └─ PC 连热点：
                      Browse(0) → PhotoRoot → Date → 日期容器 → JPG item
                      取 /ORG_<name>.JPG?... → 路径 .JPG 换 .ARW，query 原样沿用
                      GET → 200，头 II*\0，长度为该 ARW 实际大小
```

PC 侧配套脚本（`sony_ptp_ip/examples/`）：

- `offline_scan_dlna_raw.py`：递归 Browse 全库、对每个 item 探测 ORG JPG 基线与对应 ARW，输出汇总表与 `probe_out/raw_scan_*.json`；`--full` 可完整下载每张 ARW 并校验大小/SHA256。
- `offline_test_dlna_arw_patch.py`：最早的离线真机验证脚本（Wi-Fi shell 7777 + `/proc/<pid>/mem`，自动恢复），两处补丁与 SHA256 结论出自它。

## 6. 安全门禁与回退

- **写入前门禁**：12 B 窗口 + 两处原字节必须全部匹配；固件版本、映射基址或中间态不符时拒绝写入，状态显示「未加载」，不会留下半套补丁。
- **写中/写后回滚**：第二处失败或回读校验不通过，自动把第一处恢复为原字节；撤销失败时保持补丁态一致。
- **零持久**：补丁只存在于内存，不改任何固件/库文件；手动关机再开机即回到原厂 DLNA 行为。
- **持久化写入的边界**：部署只改 `/setting/zvc/` 载荷与 `/etc/ld.so.preload`（安装器有备份与回滚），不涉及 DLNA 库文件本身。
- 回退旧版：在菜单把开关关掉即可立刻恢复原版；彻底停用走 `tools/uninstall.py`。

## 7. 固件/版本变化时如何重做

1. 从对应的固件解包产物重新定位 `libInfraDlnaControl.so`：确认运行时基址（`/proc/<im.elf>/maps` 无 ASLR 的 `r-xp` 行）、工厂分派处的原字节与目标分支、`.ARW` 路径的文件名偏移读取指令、门禁窗口字节。
2. 更新 [dlna_patch.h](dlna_patch.h) 与 [dlna_raw.c](dlna_raw.c) 中的原/新字节表；固件不匹配时模块应继续拒绝写入，而不是盲写。
3. 同步更新 `tools/dlna_raw_host_test.c` / `tools/test_dlna_raw.py` 的假 MEM 夹具。
4. 若改动了 `src/zvc_lang.h` 静态文案，需全链重建 `libzvc_preload.so` / `zvc_boot.elf` 并重新持久化安装，再把新的 `prebuilt/sd/7CM/` 复制到 SD 卡。

```powershell
python tools\build_ui_mod.py src\mods\dlna_raw
python tools\check_ui_modules.py
python tools\test_dlna_raw.py
python tools\build_all.py --prebuilt
```

## 8. 文件索引

| 文件 | 作用 |
|---|---|
| `src/mods/dlna_raw/dlna_patch.h` | 基址、门禁/补丁偏移与长度常量 |
| `src/mods/dlna_raw/dlna_raw.c` | 模块描述符、page7 入口、命令定义、门禁/状态机/回滚实现 |
| `src/mods/dlna_raw/README.md` | 模块规格与构建部署说明 |
| `src/mods/dlna_raw/PATCH_PATH.md` | 本文（补丁实现路径） |
| `src/zvc_lang.h` | 模块用到的 6 条静态三语文案枚举 |
| `tools/dlna_raw_host_test.c`、`tools/test_dlna_raw.py` | 假 MEM v1 主机单测（状态判定/回滚路径） |
| `sony_ptp_ip/examples/offline_test_dlna_arw_patch.py` | 真机离线补丁与 SHA256 对照脚本 |
| `sony_ptp_ip/examples/offline_scan_dlna_raw.py` | 全库扫描并确认每张 ARW 可读（`--full` 完整下载校验） |
| `sony_ptp_ip/docs/DLNA_MEDIASERVER_NOTES.md` | 协议分析、两处补丁来源与实测记录 |
