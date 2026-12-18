# SD 热导入：LUT 包选择菜单（方案）

> 状态：**方案，未实施**（2026-12-13 起草）。目标固件 A7C 2.02。
> 前置事实见同目录 [README.md](README.md)（Fsys ABI / 实测记录 / 体积预算）与
> [28-SD卡Fsys读写通道](../../../a7c_ui/notes/28-SD卡Fsys读写通道.md)。
> 本文只写“怎么把 SD 上的 LUT 包选一个装进机内成像链路”，不改现有包格式。

## 1. 目标与非目标

目标：

- 设置菜单第 7 页签新增一行「SD导入」，进入后列出 `B:/7CM/LUTS/` 下的 LUT 包；
- 选中一个包后**热切换**（不重启），机内 look 列表立即换成包里的配方；
- 全程只读 SD，不写卡、不写 `/setting`（flash），失败最坏是保持原包。

非目标（本方案不做）：

- 机内持久化：不把包写进 `/setting/a7c/a7c_looks.bin`；持久化仍由 PC 侧
  `tools/persist.py` / `tools/runtime.py import` 完成（L4）。
- 不在机内删除/改名卡上文件。
- 不新建第二套包格式：卡上文件就是现有 `ZVLOOK01` 容器（`pack_bundle.py` 产物改后缀即可）。

## 2. 可复用的既有地基（已核实）

| 能力 | 位置 | 结论 |
|---|---|---|
| 面板热刷新 | `lut_view_v2/lut_view.c:607` `lv_reload_bundle()` | 已实现 读包 → 校验 magic/长度/条目 CRC → `LOAD` 逐条 → `COMMIT` → 写回 `g_lv.names/look_id`，**运行期改名，不需要重启** |
| 包路径 | `lut_view.c:549` `LV_RELOAD_PATH "/setting/a7c/a7c_looks.bin"` | 只需参数化路径，解析逻辑不动 |
| catalog 可替换 | `fl4_kmod/module_fl4.c:559-568` | `LOAD` 写 shadow、`COMMIT` 交换，已提交集合允许被替换；`ABORT` 丢弃整批 |
| 第 7 页签行分发 | `page7_menu/shim/shim.c:525-575` | `page7_on_enter(view,node)` 按节点身份分支，返回 1 吞掉原厂弹层；行值可 `setTextDirect` 直接落字 |
| 面板列表 UI | `lut_view_v2` 接管原生 19 行（`lv_on_cursor` / `lv_on_action` / `lv_on_render`） | 有现成的滚动 + 光标 + 确认钩子，可直接当“包选择菜单”用 |
| SD 只读通道 | `zvc_fsys.{h,c}` | `mounted / list_dir / copy_file` 已实机验证；只读路径约 1022 B |

## 3. 架构取舍：SD 逻辑放面板，不放第 7 页签 shim

结论：**枚举、选包、流式拷贝、重载都实现在 `lut_view_v2` 面板里**；第 7 页签只加一个入口行。

理由：

1. shim 是 5 个固定代码洞（余量：ra 440 / rb 260 / rc 268 / rbig 762 / rd 196 B）。
   SD 枚举需要 `0x828` B DTA，流式拷贝需要 512 B 中转，静态放不下，而面板没有这个限制。
2. 面板已有完整的 19 行列表与确认钩子，复用它做选择菜单的成本远低于在 shim 里自绘。
3. 面板栈上已有大局部变量的先例：`lv_reload_bundle` 的局部合计约 2.9 KB
   （96 + 16 + 2 + 4 + `names[18][32]` 576 + `ZvcLookSlotPacket24` 2096），
   再加 DTA 与中转属同一量级（需上机复核栈余量）。

被否掉的做法：

- 在 shim 里新建完整列表：要自绘行、`rd` 仅剩 196 B，不可行。
- 新增多行选择器（每行 40 B 节点 + 子节点）：2 行就要 160 B，同样吃掉 `rd`。

## 4. 交互设计

```
设置菜单 → 第 7 页签「LUT」
  ├ LUT选择     （现状：武装并打开面板）
  ├ LUT刷新     （现状：从 /setting/zvc 重载）
  └ SD导入      （新增，行值显示状态）
```

「SD导入」按 OK：

1. shim 把面板 rw 区里的**模式字**置 1（固定 VA，构建期写入），再调现有
   `p7_open_panel()` 打开面板（`openView(0x20,0)`），返回 1 消费本次确认。
2. 面板检测到模式字 = 1，进入**选包模式**：
   - `zvc_fsys_mounted()` 判 `B:`；失败 → 面板显示「未插卡」，按返回直接退出；
   - `zvc_fsys_list_dir(&api, "B:/7CM/LUTS", "*.ZLP", fi, out, 18)`，包名写进
     `g_lv.names[]`，`num_slots = n + 1`，第 0 行固定为「返回」；
   - 用户上下键选包，按确认：
     `zvc_fsys_copy_file()` 流式拷到 `/tmp/zvc_pack.bin`（512 B 中转）
     → 校验 `ZVLOOK01`（复用 `lv_reload_from()` 的头部/长度/CRC 检查）
     → `LOAD` + `COMMIT` → 恢复 `names/look_id` → 删除 `/tmp` 副本；
   - 失败：按返回码落一句文案（复用 `p7_reload_text()` 的文案表：
     未找到LUT包 / LUT包错误 / 模块未响应 / LUT包读写失败）。
3. 退出面板（返回键）→ 模式字清 0 → 面板回到正常 look 列表，名字与选中项保持导入后状态。

行值文案（`page7_on_row_draw` 写）：

| 状态 | 行值 |
|---|---|
| 未扫描 | `SD` |
| 上次扫描无卡 | `未插卡` |
| 有包未载入 | `N 个包` |
| 载入成功 | 包名（截断） |
| 失败 | 对应错误短句 |

## 5. 卡上与包约定

| 项 | 约定 |
|---|---|
| 目录 | `B:/7CM/LUTS/`（固定，不做多目录扫描） |
| 扩展名 | `.ZLP` 主用；`.BIN` 兼容旧命名 |
| 内容 | `ZVLOOK01`：20 B 头（magic/version/count/entry_size）+ N×2156 B + 4 B CRC32 |
| 包数 | 1..18（与 look 槽上限一致；多于 18 截断，行值显示 `18+`） |
| 生成 | PC 侧 `tools/look/pack_bundle.py` 打包后拷贝改名 |
| 目录不存在 | 只提示「未找到LUT包」，**不自动建目录**（建目录属写卡 L4） |

名字显示：优先用 exFAT 长名（DTA `+0x00` 指针），写入 `LvState.names` 时按 UTF-8 截到 31 B，
长名截断可接受。

## 6. 数据流

```
第7页签行「SD导入」
   └─ shim: 模式字=1 → openView(0x20,0)
        └─ 面板 picker:
             mounted() ── 失败 → 提示并退出
             list_dir("B:/7CM/LUTS","*.ZLP") → 18 行名字
             确认：copy_file → /tmp/zvc_pack.bin
                   → lv_reload_from("/tmp/zvc_pack.bin")
                        → CATALOG(cnt) → LOAD×N → COMMIT(digest)
                        → names/look_id 回写 → apply_slot(saved_sel)
                   → unlink /tmp 副本
             退出：模式字=0，names 恢复
```

## 7. 改动清单

| # | 文件 | 改动 | 写入级别 |
|---|---|---|---|
| 1 | `src/lut_view_v2/lut_view.c` | `lv_reload_bundle()` → `lv_reload_from(const char *path)`；新增 `g_sd_mode`（rw，固定 VA）、`lv_sd_scan()`、`lv_sd_confirm()`；确认路径接 `zvc_fsys` | 源码 |
| 2 | `src/sd_import/zvc_fsys.{h,c}` | 原样编进面板：`mounted / list_dir / copy_file`（只读路径，约 1022 B）；**不编入** `write_file / remove` | 源码 |
| 3 | `src/page7_menu/shim/shim.c` | `PAGE7_ROWS 2→3`、`k_row2_items`、`page7_on_enter` 新分支、`page7_on_row_draw` 写行值 | 源码 |
| 4 | `src/zvc_boot/build/ui_plan.h`、`build_boot.py` | 面板模式字 VA、`P7_SD_*` 常量；boot 逻辑不变 | 源码 |
| 5 | `src/page7_menu/shim/shim_manifest.json` | 复核 hole：新增行节点 40 + 子节点 40 + 子指针 8 + 状态字 8 ≈ 96 B，`rd` 196 B 够用但只剩约 100 B | 源码 |
| 6 | 构建 / 安装 | `tools/build_all.py` → `make_prebuilt.py` → `persist.py install`（写 `/setting/zvc`，**L4 需批准**） | **L4** |

不改：`module_fl4.c`（catalog 已支持替换）、包格式、`zvc.cfg` 结构。

## 8. 风险与对策

| 风险 | 说明 | 对策 |
|---|---|---|
| 菜单打开时 SD 掉电 | `docs/20-设备与注入链/03` 记“常规态常 EIO”，但 V2–V6 是在机身运行态读到卡的；“菜单打开中”未验证 | **P0 先只读实测**；若失败则退化为“退出菜单后扫描、下次进入生效” |
| 面板 19 行被临时改写 | picker 与 look 列表共用 `g_lv.names` | 退出前用原值恢复并 `lv_patch_rows()` 重放；验收含“取消后名字不变” |
| 包体积 | 4 look ≈ 8.6 KB，18 look ≈ 38.8 KB，远大于 shim 4 KiB 写页 | 走 `copy_file` 流式，不整包读内存 |
| `/tmp` 副本残留 | `/tmp` 在 `nflasha10` vfat，不清空 | 成功/失败都删，并按纪律只读复读确认 |
| 换包后 adjust 错位 | 现有 reload 按槽号套用旧 adjust | 选包后 `saved_sel` 置 0，不做额外迁移 |
| 栈余量 | picker 局部约 2.6 KB 叠在面板既有调用深度上 | P1 上机先测最坏路径；不足则把 DTA 改放面板 rw 静态区 |
| 名字截断 | 每行 32 B | 可接受；必要时在文件名前缀约定短名 |

## 9. 分阶段实施

- **P0 只读验证**（L1，无写入）
  在 `im.elf` 内、**菜单打开状态**下测 `mounted()` 与 `list_dir("B:/7CM/LUTS")`，
  同时确认卡上目录是否存在。产出：一次 `/tmp` 日志 + 结论（是否需要用户预先建目录）。
- **P1 面板 picker**（源码 + 主机回环）
  `lv_reload_from(path)` + 选包模式 + SD 枚举；主机回环覆盖：无卡 / 0 包 / 包头坏 /
  条目 CRC 坏 / 18+ 截断 / 正常导入。复核面板体积与栈占用。
- **P2 页签接线**（源码 + L4 安装）
  加第 3 行 → `build_all.py` 复核 hole 与 CRC → `persist.py install`（需批准）→ 实机验收。
- **P3 可选持久化**（不动机内代码）
  需要“重启后仍是 SD 里的包”时，由 PC 侧把选中包写成 `/setting/a7c/a7c_looks.bin`（L4）。

## 10. 验收标准

1. 插卡、`B:/7CM/LUTS/` 下有 2 个 `.ZLP` → 第 7 页签「SD导入」→ 面板出现 2 个包名 + 「返回」。
2. 选第 2 个包确认 → 面板行名在 1 帧内变成该包的 18 条名字，实拍色彩随包变化。
3. 返回面板后 look 列表仍是新包；切换 look、微调仍工作。
4. 拔卡再进 → 显示「未插卡」，不崩、不卡键。
5. 取消一次 pickup → 名字恢复为导入前的包。
6. 断电重启 → 回到 `/setting/zvc` 的包（证明未持久化，符合预期）。
7. `/tmp` 无 `zvc_pack.bin` 残留；`/setting/zvc` 内容与导入前逐字节一致。

## 11. 待决 / 需批准

| 项 | 说明 |
|---|---|
| 卡上目录名 | 暂定 `B:/7CM/LUTS`；如要 `B:/PRIVATE/ZVC` 需在 P0 一并实测 |
| 扩展名 | 暂定 `.ZLP` + 兼容 `.BIN` |
| 行文案 | 「SD导入」四个汉字，需确认第 7 页签行宽足够 |
| L4 安装 | P2 的 `persist.py install` 属 flash 写入，需事先批准 |
| 发布边界 | 本文在 `src/sd_import/` 下，按 `a7c_custom_lut` 发布规则会随 `public` 发布；若属内部笔记，发布时应排除 |
