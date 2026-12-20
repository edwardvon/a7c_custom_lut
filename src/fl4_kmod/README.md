# fl4_kmod：色彩 ISP 内核补丁模块

本组件在 `av-cam.elf` 运行期接管色彩处理链路：通过 5 个活动内核补丁站点（社区 A7C 四管道
`COORD`/`GRID`/`PHOTO_GAMMA`/`PGAMMA` 加 `COORD_ENTRY` style immunity），把机内静态矩阵/
色度/Gamma/405 网格交由 `dyn_look` 双缓冲状态驱动，并支持 v2 包的 24 项动态三组色度。
不安装 ZV-E10 的 EC Gamma 路径，也不做 `warp_to_native` 重映射。补丁只修改内存，不写 flash，
重启即恢复原厂。

> 2026-12-18 架构现状：`zvc_fl4.ko` 由 `LUTSEL.7CM` 在首次加载时经通用 KMOD 服务从 SD
> `B:/7CM/LUTSEL/zvc_fl4.ko` 载入，不再由基座 `zvc_boot.elf` 装载，也不写入 `/setting/zvc/`。
> 与选择器/管理器的协作见 [46](../../docs/40-UI与菜单/46-LUT架构划分与基座边界方案.md) 与
> [47](../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)。

## 产物

| 产物 | 大小 | MD5 | 说明 |
|---|---:|---|---|
| `build/zvc_fl4.ko` | 24484 B | `3a2a099be6b51837443c59c367c7a60f` | 运行期补丁内核模块；`prebuilt/sd/7CM/LUTSEL/zvc_fl4.ko` 同字节 |
| `build/fl4_ctl.elf` | 2188 B | `2fedcb9e09ff910dad42e2ab0f636933` | 状态/参数控制调试工具 |
| `build/load_looks.elf` | 2984 B | `86f7a85feaee126a98bcf22ee061f368` | 单包 catalog 载入调试工具 |
| `build/fl4_manifest.json` | 2645 B | — | 站点、尺寸、网格置换与构建断言 |

当前 `zvc_fl4.ko` 的 SHA-256 为
`9ce0012464042c0e8a5b7fb4ed5dd3a1f128185c16fe94bbbb939c8c9ecba81e`。

模块必须挂载在目标内核上：`vermagic` 与运行内核逐字节相同（含末尾空格），否则 `init_module` 失败。

## 修改的 5 个活动补丁站点

站点真源是 `src/sites/av-cam-sites.tsv`（含 7 行门禁记录），由 `build_fl4.py` 读取并与项目根目录
`source/av-cam.bin` 逐字节核对、唯一性校验后生成 `build/fl4_sites.h` 与 `build/fl4_manifest.json`。
内核模块 `module_fl4.c::zvc_sites[]` 只安装其中 5 个活动站点；TSV 中保留的 `EC_GAMMA`、`EC_RETURN`
两行仅用于 `zvc_boot` 预检/构建门禁，不安装。

| 名称 | VA | 长度 | 作用 |
|---|---|---:|---|
| `PHOTO_GAMMA` | `0x63C43778` | 14 B | 静态照片 gamma 入口 |
| `COORD` | `0x63DFD206` | 12 B | 协调器每帧矩阵/8 项色度下发 |
| `GRID` | `0x63E00E84` | 12 B | 405 节点 3×3 网格变换入口 |
| `PGAMMA` | `0x63E2F24C` | 14 B | 取景/预览 gamma 入口 |
| `COORD_ENTRY` | `0x63DFD1D8` | 12 B | 协调器函数入口（style immunity + 每帧 grid refresh） |

安装顺序为 gamma 路径优先、预览路径最后，由 `module_fl4.c::zvc_sites[]` 固定；`coord_entry`
在协调器入口保证“创意风格”切换时仍保持补丁一致，并调用 `zvc_grid_refresh()` 兜底同步网格描述符。
任一站点的原厂字节不符都会在 `stop_machine` 内中止并逆序回滚已写站点，避免半补丁状态。

> 说明：`zvc_boot` 的站点预检仍按 TSV 的 7 条 gate 记录通过（`/tmp/zvc_boot.log` 可见
> `gate_sites ok, 0x00000007 sites`）；模块成功日志为
> `zvc_fl4: patched 5/5 sites, fd 0x7e57-0x7e5e, grid bank/perm ok`。

## 实现要点

### 1. 模块形态

- `ET_REL` / `EM_ARM` / `EABI5`，无 `cleanup_module`，`exit=0`。
- `this_module` 0x13C，`name@0x0C`，`init@0xBC`；`vermagic`：
  `vermagic=3.0.27_nl-rt106+ SMP preempt mod_unload ARMv7 `（含末尾空格）。
- 重定位只允许 `{ABS32, CALL, JUMP24}`；未定义符号只允许
  `{printk, stop_machine, on_each_cpu, kallsyms_lookup_name}`。
- 不从模块导出任何符号。

### 2. 站点补丁

- 内核对内核态直接映射做 VA 写（`phys = VA - 0x60000000`），入口前用
  `kallsyms_lookup_name` 解析 `capable`、`__copy_from_user`、`sys_call_table` 等符号；
  任一缺失即原厂透传返回。
- 12 B 站点使用 `movw/movt + blx/bx` 跳模块内桩；14 B 站点先重放被覆盖指令再尾部跳转。
  模块内仍保留未安装的 EC helper 代码（`ec_gamma_entry`/`ec_gamma_return`），但不在
  `zvc_sites[]` 中，运行期不会安装这两处补丁。
- 写前后 flush D-cache/I-cache，并用 `stop_machine` 串行化；任一步失败按逆序恢复原字节。
- 构建期还校验 av-cam `0x927012` 的 405×u16 网格置换表是双射且 MD5 为
  `4e704a05a07e1e3d8458a2a8741991e1`，模块初始化时再做一次物理顺序自检，失败返回 `-EINVAL`。

### 3. 双缓冲与发布

- `dyn_look` 状态为双缓冲 + seqlock（generation 奇偶标记、读取重试上限 8 次），
  `load_busy` 用 `LDREX/STREX` 保护发布过程。
- 快照按 hook 缩小拷贝：COORD 只取矩阵/色度，GRID 取网格，Gamma hook 取 96 点已合成曲线。
- look 切换只在下一个处理边界生效；generation 变化时读侧重新取快照，失败回退原厂路径。
- `publish()` 按社区 A7C 路线只维护 `zvc_ec_gamma_state` 的 style-active 位供 `coord_entry` 免疫，
  不再写 EC Gamma 记录/guard；网格通过 `zvc_grid_sync()` 重指（见第 5 节）。

### 4. 色彩合成与 v2 三组色度

- 3×3 矩阵、8 项色度系数、96 点 Gamma（预览/照片）、405 节点网格共同组成最终色彩；
  v2 包额外携带 `coef24 = base[8] + Δ1[8]（白炽灯）+ Δ2[8]（阴影）`。
- 每帧读取机身原生 8 项色度，与 A7C 参考模板（`dyn_look.h::zvc_a7c_reference_t`）比较
  L1 距离选择最近组（边际 16），映射为 `ZVC_COEF_MODE_ADAPTIVE` / `ZVC_COEF_MODE_TRIGROUP`。
- `PHOTO_GAMMA`/`PGAMMA` 分别服务静态照片与取景预览，均直接消费 `live.gamma` 这份 96 点合成曲线：
  调用方 segment 轴在 `known_segments` 集合时直拷，否则 `resample_gamma` 重采样到调用方轴；
  无效轴/未选中/mask 无 gamma 位时返回原生曲线。不做 native 反查或 `warp_to_native` 重映射。
- 主要合成公式与参数来源：
  - 三通道权重 `{306, 601, 117}`，Q10 并夹在 252..948；矩阵默认使用当前 eye/neutral 基线；
  - 颜色增益 `1024 + sat*64`（clamp 0..1536），饱和度 `sat10 = 1024 + sat*48`；
  - 强度混合 `blend10 = (strength10*52429 + 256) >> 9`，clamp 0..1024；
  - 色调 `low = contrast - shadows`、`high = contrast + highlights`，褪色底 `fade*18`；
  - 网格缩放按 `(look, strength)` 懒算，Q10，clamp ±64。
- `ZvcLookAdjust`（`dyn_look.h`）含对比度/饱和度/高光/阴影/褪色/强度 6 个 FL4 字段；
  面板锐度由 LUTSEL 走原厂「创意风格」控件，不走 FL4。

### 5. 网格描述符同步（相对社区 A7C 的额外兜底）

社区 A7C 只在 `grid_adapter_entry` 被原生风格/色彩上下文重建调用时写描述符；面板提交切换 look
或关闭 look 不会触发该 adapter，旧 look 的网格指针会留在仍然存活的描述符里。我们做了以下兜底：

- `grid_adapter_entry()` 写 `dest+0x14`（grid 指针）与 `dest+0x18`（使能），并缓存最多 32 个
  活动描述符（`ZVC_GRID_DESTS`，记录 native 指针/使能与上次写入值）；`dest+0x14` 被相机重建后
  不再匹配缓存值时跳过该描述符。写入期间若 snapshot generation 变化会重读重试（最多 2 次）；
  缓存满时打印一次 `zvc: grid cache full (32), dest=... untracked`。
- `zvc_grid_sync()` 在 `publish()` 末尾调用，按当前 `sel/grid/mask` 重指所有仍由我们控制的描述符；
  一旦选过带网格的 look（`zvc_grid_was_selected` 粘滞），原生无网格描述符回落共享零网格
  `ZERO_GRID_1620` 以冲掉旧 look 残留；每次真正重指打印 `zvc: grid%u dest=%08x old->new en=%u`。
- `zvc_grid_refresh()` 在 `coord_entry` 每帧入口执行，读取快照后调用同一 `zvc_grid_sync()`，
  兜住 publish 与 adapter 并发竞态、以及 PP/PE bypass 退出后没有新控制写入的情况；稳定状态不写不打印。
- 网格按 `(look, strength)` 懒算并缩放（Q10，7-bit 三分量夹在 ±64），双静态 bank 轮换，
  commit 时清空非活动 bank 并切换，避免在缓存上原地改写造成撕裂；关闭 look 时回落原生或零网格。

### 6. PP/PE 让位

`dyn_look.h` 定义 PP/PE 状态地址（`PP_MODE_VA 0x644B62E8`、`PE_MODE_VA 0x644B6244`）。
`STAT` 查询返回 `ZVC_PAUSED_PP/PE`；当图片配置文件或 Picture Effect 非零时，读侧让位原厂，
避免与自定义 LUT 叠加。当前机型没有 Picture Effect 菜单，PE 字段仅作防御性保留。

## 控制通道

- 内核 FD 家族：`0x7E57..0x7E5E`，通过替换 `sys_call_table[NR_write]` 拦截保留 fd 上的
  `write(2)`（仅允许 `NR_write` 写语义，无读接口），需要 `CAP_SYS_ADMIN`。
- fd 定义见 [dyn_look.h](./dyn_look.h)：

| FD | 名称 | 作用 |
|---|---|---|
| `0x7E57` | `FD_SEL` | 选择当前 look 槽（0=关闭，1..18） |
| `0x7E58` | `FD_MASK` | 设置启用路由 mask |
| `0x7E59` | `FD_STAT` | 查询 paused/digest/sealed/generation |
| `0x7E5A` | `FD_ADJ` | 设置打包微调（对比/饱和/高光/阴影/褪色/强度） |
| `0x7E5B` | `FD_TONE` | 设置色调/强度相关打包字段 |
| `0x7E5C` | `FD_LOAD` | 写入单个槽包（v1 2048 B；v2 槽包 2096 B，追加 24×int16 色度） |
| `0x7E5D` | `FD_APPLY` | 提交并应用槽位/打包参数 |
| `0x7E5E` | `FD_CATALOG` | catalog 控制：MATCH/LOAD/COMMIT/ABORT、HOT 协议 |

### mask 位

| 位 | 含义 |
|---:|---|
| `0x01` | 3×3 矩阵 |
| `0x02` | 8 项色度系数 |
| `0x04` | Gamma |
| `0x08` | 网格 |
| `0x10` | 色度自适应修正（look + native − reference） |
| `0x20` | v2 三组色度（base / +Δ1 / +Δ2） |

`0x10` 与 `0x20` 互斥（同时置位会双重修正，`dyn_look.h` 约定禁止）。LUTSEL 默认写入
`0x2f`（四路 + 三组），当 `/setting/a7c/a7c.notri` 存在时退回 `0x0f`（仅四路）。

### catalog 与热更新

- look 槽包：v1 为 2048 B；v2 为 2096 B（尾部追加 24×int16 `coef24`）。
  bundle 文件条目：v1 为 2156 B、v2 为 2204 B（比槽包多 108 B identity/adjust 尾）。
  可见槽上限 18（`ZVC_VISIBLE_LOOKS`），暂存容量 24（`MAX_DYN_LOOKS`）。
- `FD_CATALOG` 支持 `MATCH`（摘要 = 头 12 B + 各条目尾 CRC 字）、`LOAD`、`COMMIT`（一次提交封存）、
  `ABORT`；以及上游 v0.4.1 的 HOT 协议：`0x200+n` 开始、`0x240+s` 选择、`0x260` 提交、`0x261` 中止。
- 正常运行时由 `LUTSEL.7CM` 读取 `/setting/a7c/look.conf`（缺失/非法时回退 SD
  `B:/7CM/LUTSEL/a7c_looks.bin`；空文件表示显式原厂关闭），校验 `ZVLOOK01` 包后灌入 catalog 并应用。
- `load_looks.elf` 是独立调试工具，默认读取 `/tmp/jiritsu/a7c_looks.bin`，只用于单包手工调试。

## 构建与设备侧使用

```bash
python src/fl4_kmod/build_fl4.py
```

`tools/build_all.py` 会按 `page7_menu → preload → lut_view_v2 → fl4_kmod → zvc_boot` 的顺序
全链重建并校验站点门禁；`tools/make_prebuilt.py` 会把当前 `zvc_fl4.ko` 复制到
`prebuilt/sd/7CM/LUTSEL/zvc_fl4.ko`。构建输入：

- `src/sites/av-cam-sites.tsv`（站点真源）
- 项目根目录 `source/av-cam.bin`（逐字节复核站点原字节与门窗口）

缺少任一输入会在 `read_sites()` 处失败。

### 正常运行路径（自动）

1. 用户首次打开设置菜单第 7 页签时，`LUTSEL.7CM` 初始化并通过 KMOD 服务加载 SD
   `B:/7CM/LUTSEL/zvc_fl4.ko`；
2. 读取活动包并灌入 catalog，按 v1/v2 设置 mask（默认 `0x2f`，`a7c.notri` 时 `0x0f`）；
3. 之后由 LUTSEL 的 `FD_APPLY`/锐度/选择器逻辑维护运行状态。

### 手工调试（仅 `/tmp` 测试，重启恢复）

```bash
insmod /tmp/zvc_fl4.ko
fl4_ctl stat                 # 只看状态
fl4_ctl mask 0x2f            # 四路 + 三组色度（mask/sel 支持十进制或 0x 十六进制）
fl4_ctl mask 0x0f            # 仅四路
fl4_ctl sel 0x4              # 选择 look 槽（0=关闭，1..18）
fl4_ctl adj HEX              # 对比/饱和/高光/阴影/褪色/强度打包值
fl4_ctl tone HEX             # 色调/强度打包值
fl4_ctl raw FD COUNT         # 原始 FD 透传
fl4_ctl apply PACKED SEL     # 提交打包参数 + 槽位
load_looks [a7c_looks.bin]   # 手工载入单包 catalog
```

`fl4_ctl` 的完整 usage 以 [fl4_ctl.c](./fl4_ctl.c) 为准；`catalog`/`load` 由
[load_looks.c](./load_looks.c) 执行，不在 `fl4_ctl` 中。

## 约束与雷区

- 站点窗口必须唯一且原厂字节匹配；任何一条不符都不能写。
- 模块只对匹配 `vermagic` 的内核有效，换固件必须重新推导并校验站点表。
- 补丁是内存态，重启即恢复；站点校验或写入失败时由 `stop_machine` 逆序回滚，LUTSEL
  初始化失败时保持原厂路径，不会留下半补丁。
- 不要用 `pFunc 0xff03` 或 `/dev/mem` 探测内核虚拟地址；内核地址一律走 `/proc/kallsyms`。
- 静态照片链依赖 `PHOTO_GAMMA` 与 `PGAMMA` 两个站点同时生效；只打一个会出现预览/成片不一致。
- 不要在 A7C 上重新安装 `EC_GAMMA`/`EC_RETURN` 或恢复 `warp_to_native`：前者是 ZV-E10 路线，后者在
  `segment != fl_seg` 时存在轴混用缺陷；详见
  [33-fl4模块对照与机内偏色排查](../../docs/30-色彩与训练/33-fl4模块对照与机内偏色排查-2026-12-20.md)。
- v2 三组色度与 `0x10` 自适应互斥；修改 mask 前先确认包版本与 `a7c.notri` 开关。
- `/tmp` 是 `nflasha10` 上的持久 vfat，断电不清空；测试残留文件必须显式删除并只读复读确认。

## 关联文档

- [46-LUT架构划分与基座边界方案](../../docs/40-UI与菜单/46-LUT架构划分与基座边界方案.md)
- [47-LUT选择与LUT管理说明](../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)
- [19-ZVE10-v2动态色度-对照清单与验收计划](../../docs/30-色彩与训练/19-ZVE10-v2动态色度-对照清单与验收计划.md)
- [25-A7C-v2-look包数据规格](../../docs/30-色彩与训练/25-A7C-v2-look包数据规格.md)
- [33-fl4模块对照与机内偏色排查（2026-12-20）](../../docs/30-色彩与训练/33-fl4模块对照与机内偏色排查-2026-12-20.md)
- [28-上游v0.4.1移植升级规划](../../docs/70-跨机型与上游/28-上游v0.4.1移植升级规划.md)
- [T2 四管道种子标定](../../docs/archive/20-M1-四管道定位/11-T2-四管道种子标定.md)
- [常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md)
- [色彩拟合-验收-回滚](../../docs/archive/40-M9M11-拟合验收与回滚/00-色彩拟合-验收-回滚.md)
