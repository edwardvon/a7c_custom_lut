# zvc_boot
# zvc_boot：注入引导与运行时回滚

> 2026-12-18 架构更新：boot 不再加载 `zvc_fl4.ko`、不读 LUT 包、不灌 catalog、不播种 LUT `LvState`；
> 基座只注入 page7 菜单与通用 VIEW 转发壳（36 B `ZvcUiRouteState` + 32 B binding），LUT 选择/管理与
> FL4 装载均在 SD `.7CM` 模块中完成。部分旧尺寸表为历史记录，现行实现见
> [AGENTS.md](../../AGENTS.md) 与 [46](../../docs/40-UI与菜单/46-LUT架构划分与基座边界方案.md)。

本组件负责在 A7C（ILCE-7C）固件运行期完成一次原子注入：从一个 45 秒窗口内把
`zvc_boot.elf` fork 出去，检测宿主 manifest，截停 `im.elf`，给 page7 菜单与通用 VIEW
转发壳打补丁（LUT 面板站点/FL4 装载由 SD `LUTSEL.7CM` 负责），最后依据 guard 决定提交
或整体回滚。

本文件是 `docs/` 内部笔记的组件级归档；证据与推导过程仍在 `docs/`，本文件只保留结论与来源。

## 产物

| 产物 | 大小 | MD5 | 说明 |
|---|---:|---|---|
| `build/libzvc_preload.so` | 55240 B | `aedd9be3419ff2c1771f0e9a5d1ccdd4` | 预加载基座（通用服务 + VIEW 转发 + 36 B 路由状态；预算 81920 B，余量 26680 B；`--strip-all` 交付，符号版仅供 verify） |
| `build/zvc_boot.elf` | 18128 B | `9dc06f2ad5cbb179b9fbb5c1fb308457` | 注入主体，`ZVC_HAVE_INJECT=1` |
| `build/boot_manifest.json` | — | — | 门址、payload 大小/CRC 与校验结果 |

安装目录固定为 `/setting/zvc/`，四个持久化载荷（`libzvc_preload.so` / `zvc_boot.elf` /
`page7.bin` / `lut_view.bin`）平铺在这里；payload 不齐时 `ZVC_PAYLOAD_READY=0`，启动器不进入注入流程。
`zvc_fl4.ko` 与 LUT 数据已改由 SD `B:/7CM/LUTSEL/` 与 SD `.7CM` 模块负责，不再属于 boot 载荷。

## 实现路径

### 1. preload 门控

`libzvc_preload.c` 以 `DT_INIT` 进入，按以下顺序放行，任一条件不满足就安静返回：

1. `/proc/uptime` ≤ 45 秒；
2. `/tmp_network` 是 tmpfs（`/tmp` 是 nflasha10 上的持久 vfat，不能用）；
3. `open(O_CREAT|O_EXCL)` 抢占 `/tmp_network/zvc.claim` 唯一；
4. `/setting/zvc/zvc_boot.elf` 存在；
5. `/setting/zvc/a7c.disable` 不存在（总开关）。

放行后 double-fork + `setsid`，`execve("/setting/zvc/zvc_boot.elf")`；argv 只带程序路径，
guard/log/disable 路径在 `boot_cfg.h` 编译期固定（`/setting/zvc/a7c_boot.guard`、`/tmp/zvc_boot.log`）。
全程只调用 ARM EABI 的 `svc` 原语，不依赖 libc；`ld.lld --init=zvc_preload_init` 构造 `DT_INIT`。

关键来源：

| 参数 | 值 | 来源 |
|---|---|---|
| 启动窗口 | 45 s | `docs/30-.../00`：上电锚点约 +21 s，`/etc` 运行在约 +40 s，取 45 s 不写死 `/etc` |
| claim 位置 | `/tmp_network` tmpfs | `docs/20-.../01`：`/tmp` 断电不清空，唯一性必须用 tmpfs |
| 重新上线抑制 | 不用 boot_id | A7C 上没有 `boot_id`，改由 45 s 时间门控 |

### 2. boot 主体阶段

`zvc_boot.c` 以裸 `_start` 开始，不链 libc。主流程：

1. 读 guard（28 B，magic `ZVCG`+`RD01`，version=1，带 CRC32）。`pending_cnt >= 2` 或 `disabled`
   则跳过本次激活；未完成记录只用于熔断，不参与回滚（重启后补丁本就不存在）。
2. 从 `/setting/zvc/` 读 `page7.bin`/`lut_view.bin`/`libzvc_preload.so`，大小与 CRC 必须匹配（`zvc_fl4.ko` 已迁出）。
3. 找 `im.elf` 的 pid 与 `viewUnified2.so` 映射基址（`/proc/<pid>/maps`），校验 view 基址 = `0x16529000`。
4. 首次截停：`SIGSTOP` 后轮询 `/proc/<pid>/task/*/status` 的 `State:T`，直到进程真正停住。只停一次，停住后不再改状态。
5. 校验两批补丁窗口：
   - av-cam 4 个物理窗口，走 `/dev/mem`，物理地址 = VA − `0x60000000`；
   - viewUnified2 8 个偏移窗口，走 `/proc/<pid>/mem`，偏移 = VA − `0x16529000`。
6. 打补丁前保存原始字节，写入 journal（24 条槽、24 KB，含长度与摘要）；随后注入第 7 页签五分片、通用 VIEW 转发壳与 setText/row_draw/CautionConfig/enter 桩（LUT 面板五站点注入与 FL4 加载已迁至 `LUTSEL.7CM`）。
7. 校验成功：写 guard 成功，清空 journal；校验失败：按 journal 逆序恢复，回滚失败保持 `SIGSTOP` 冻结，不启动。

关键阶段函数：`guard_*`、`gate_sites()`、`gate_ui()`、`journal_*`、`inject_ui()`、`rollback()`。
LUT 包解析、catalog/名字喂入、`MASK` 色度开关与 `install_module` 已迁至 `LUTSEL.7CM`（详见
[docs/40-UI与菜单/47](../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)）。

### 3. UI/VIEW 注入（LUT 面板与数据喂入已迁出）

- `inject_ui()`：先断言 view 基址 `0x16529000`、libObj 基址期望值、五个分片洞 + 两个矩形槽 + 面板 cave 全零；
  按 `ra→rb→rc→rbig→rd` 写分片，再把 `g_cfg` 的运行期字段（`fn_open_view`、通用路由状态、`armed_off`、
  `fn_page7_entries`）填进 `rd`；再装通用 VIEW 转发壳与 setText / row_draw / CautionConfig / enter 桩，
  set_root 在最后写入，用于激活载荷。boot 不写 LUT 面板状态初值。
- 面板 cave：`0x9E40A8`，配额 8632 B（当前通用 `lut_view_v2` 壳 1908 B）；`rbig` 分片洞紧随其后
  `0x9E6260` 起 3368 B，两者共占 12000 B 零区。
- 第 7 页签分片：`ra` 395/1331、`rb` 698/1314、`rc` 834/1314、`rbig` 2032/3368、`rd` 899/1298（写入/洞长），
  合计 4858 B；`rd` 是唯一 rw 页，boot 注入前不需要额外 mprotect。
- LUT 包校验、catalog/名字喂入、v2 三组动态色度 `MASK` 与 FL4 模块加载由 SD `LUTSEL.7CM` 在
  `a7c_mod_init` / 面板进入时完成；基座与 boot 均不读写这些 LUT 语义数据。旧 `feed_catalog()` /
  `feed_names()` / `LvState` 描述见历史文档 [47](../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md) 与 archive。

## 关键参数与来源

| 参数 | 值 | 来源 |
|---|---|---|
| 物理映射 | av-cam 物理地址 = VA − `0x60000000`（映像基址 `0x635C6000` 对应 phys `0x035C6000`） | `docs/20-.../01`，M1 地址基线 |
| viewUnified2 基址 | `0x16529000` | `docs/30-.../03`，静态定位与 checksum 锁定 |
| 菜单 cave（退役） | base `0x9E217C` / usable `0x530`，仅已删除的 `src/style_menu` 历史产物使用 | `docs/30-.../02` |
| 面板 cave | base `0x9E40A8`，8632 B | `docs/30-.../02` |
| 补丁窗口数 | av-cam 4 + view 8 | `build_cfg.h` 由 `boot_manifest.json` / 各 manifest 生成 |
| journal | 24 条，24576 B | `docs/30-.../00` |
| guard | 28 B，magic/version/pending/last_stage/CRC32 | `src/zvc_boot/zvc_guard.h` |
| 失败阈值 | `pending_cnt >= 2` 置停产 | 同上 |
| 截停方式 | `SIGSTOP` + `State:T` 轮询 | `docs/30-.../03` |
| payload 尺寸/CRC | P7 4858/`0x46545241`，VIEW 1908/`0x546e44d2`，PRELOAD 55240/`0x4f432d47` | `src/zvc_boot/build/boot_cfg.h` |

所有窗口和尺寸都由构建脚本从 manifest 重新推导并再次核对，不允许手工抄地址：
`build_boot.py` 生成 `boot_cfg.h`/`ui_plan.h` 时会断言 gate 数量、cave 零值、reloc 落在 blob 内。

## 构建

```bash
python src/zvc_boot/build_preload.py   # zig cc -> libzvc_preload.so
python src/zvc_boot/build_boot.py      # 生成 boot_cfg.h / ui_plan.h -> zvc_boot.elf
```

依赖 `src/fl4_kmod/build/fl4_manifest.json`、`src/page7_menu/shim/shim_manifest.json`、
`src/lut_view_v2/build/lut_view_v2_manifest.json`，以及 `src/sites/av-cam-sites.tsv` 和
项目根目录 `source/` 下自备的 `av-cam.bin`、`viewUnified2.so`（用于逐字节复核门窗口）。
payload 不全时仍可编译，但只生成侦察形态。

## 验证与回退

- 静态：`build_manifest.json` 中的 `assertions` 全过；`ui_plan` 断言补丁不等于原始字节、目标落在分片内、五个洞与面板 cave 在 lib 中为零、`g_cfg` magic 正确。
- 运行：`zvc_boot.elf --selftest` / `--recon` 只读；日志 `/tmp/zvc_boot.log`。
- 回滚：guard 未提交则下次启动回滚；有 journal 时逆序恢复，回滚失败保持进程冻结。
- 关闭：创建 `/setting/zvc/a7c.disable`（不改镜像，不写 flash）。

## 关联文档

- [常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md)
- [地址基线与运行期取证](../../docs/archive/20-M1-四管道定位/01-附录A-地址基线与运行期取证.md)
- [M8v2 静态定位与适配](../../docs/archive/30-M3M5M7M8-常驻链与注入/03-M8v2-静态定位与适配.md)
- [代码版本表](../../docs/archive/90-全局/03-代码版本表.md)
