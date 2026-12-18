# lut_view_v2：通用 VIEW 转发壳

2026-12-18 架构解耦后，本组件不再承载 LUT 面板业务状态/逻辑，只做通用的原生 VIEW 五站点转发：

- 二进制产物 `build/lut_view_v2.bin`（安装时改名 `lut_view.bin`，1684 B）由 `src/lut_view_v2/build.py` 生成；
- 固定链接在 viewUnified2 cave `0x9E40A8`，运行期 VA `0x16F0D0A8`（无 ASLR，配额 8632 B）；
- 五个 `ViewCreativeStyle` 入口（`action/exit/cursor/render/setvis`）的 8 B Thumb 桩指向 shell trampoline；
- `.loader`（`lv_deferred.c`）在首次 hook 调用时把 `libzvc_preload.so` 映射到 `0x30000000`，并搬运
  暂存的 32 B `ZvcUiBinding` + 36 B 通用路由状态 `ZvcUiRouteState`；
- 无 `LUT2`/`active`/`num_slots` 壳头契约，无 `lv_patch_rows`/`lv_reload_bundle` 兼容符号。

LUT 面板选择/微调状态 `LvState`（1444 B）已移到 `src/mods/lutsel/lutsel_state.h`，与选择/微调接管
代码一起归 `LUTSEL.7CM` 私有；包库/导入/管理归 `LUTMGR.7CM`；两者只通过
`/setting/a7c/look.conf` 协作。现行架构与验收见
[46-LUT架构划分与基座边界方案](../../docs/40-UI与菜单/46-LUT架构划分与基座边界方案.md)、
[47-LUT选择与LUT管理说明](../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)。

## 产物与校验

| 产物 | 说明 |
|---|---|
| `build/lut_view_v2.bin` | 通用 VIEW 转发壳（1684 B） |
| `build/lut_view_v2_manifest.json` | 五站点补丁/恢复点、cave、shell 布局、wrapper VA、preload 段表 |
| `build/lv_loader_cfg.h` | 由 preload manifest 生成，供 `lv_deferred.c` 使用 |

`build.py` 会断言 `VU2=0x16529000`、cave 全零、五站点原字节唯一、blob 不越 8632 B、重定位全为
`ABS32`、暂存 binding 32 B / 路由状态 36 B、五个 cell 构建态全零，且回跳字面量为运行期 `VA | 1`。

## 构建

```bash
python src/lut_view_v2/build.py      # 先运行 src/zvc_boot/build_preload.py 生成 preload manifest
python tools/gen_lutsel_plan.py      # 由 view manifest 重新生成 LUTSEL 五站点补丁计划头
```

部署与调试统一由 `tools/build_all.py --prebuilt` + 持久化安装流程完成；早期 L3 探针脚本
`install.py` 已移除。

## 雷区

- 五站点必须同进同退；补丁桩保持 8 B，不要用 NOP 填充对齐。
- 壳暂存区（`stage_binding` 32 B + `stage_state` 36 B）构建态必须全零；`armed` 固定在偏移 0。
- `.hooks` 必须在 blob 偏移 0；`.stage_state` 大小变化需同步 `build.py`/`build_boot.py`/`lv_deferred.c`。
- viewUnified2 基址、cave 与站点字节均由 `source/viewUnified2.so` 构建期逐字节核对，禁止手抄偏移。
