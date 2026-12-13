# lut_view_v2：原生 LUT 面板接管

本组件接管 `viewUnified2.so` 里创意风格面板的 5 个函数入口，把面板行为改成 19 个 look 槽、
8 行焦点、预览/提交分离，并把选中的 look 参数经 FD 通道写给 `zvc_fl4.ko`。
它不替换原生视图，只在原函数前后做状态机接管，因此观感与原生面板一致。

本文件是 `docs/` 内部笔记的组件级归档；逐地址取证仍在 `docs/`。

## 产物

| 产物 | 大小 | MD5 / 关键值 | 说明 |
|---|---:|---|---|
| `build/lut_view_v2.bin` | 8508 B | md5 `4f3f1f31c81623fd8020c17902b97357` | 注入镜像 |
| `build/lut_view_v2_manifest.json` | — | — | 5 站点、cave、状态偏移、断言 |

镜像链接基址 `0x16529000`，落在 cave `0x9E40A8`，运行时 VA `0x16F0D0A8`。
`state_size=1444`，`data_size=1786`（含 BSS/状态区）。
cave 实际归面板所有的只有 8632 B（`0x9E6260` 起是 page7 的 `rbig` 洞），
`build.py` 用 `BLOB_MAX=8632` 硬断言，`install.py` 的零区校验/清零同样截到 8632 B。

## 接管的 5 个站点

| 名称 | VA | 原长 | 补丁 | 恢复点 |
|---|---|---:|---|---|
| `action` | `0x86F2E4` | 8 | 8 B | `0x16D982ED` |
| `exit` | `0x86DD2C` | 12 | 8 B | `0x16D96D37` |
| `cursor` | `0x86C9E8` | 8 | 8 B | `0x16D959F1` |
| `render` | `0x86CAD8` | 12 | 8 B | `0x16D95AE1` |
| `setvis` | `0x86E0CC` | 14 | 8 B | `0x16D970D5` |

5 个入口属于同一函数族，必须全部装上才是一条完整链路；只装一部分会出现“能进面板但按键无效”
或“能选但不能提交”。每个站点只写 8 B Thumb 桩，**不补 NOP 到 12 B**，否则下一条指令错位。

## 状态布局（LvState）

| 字段 | 偏移 | 说明 |
|---|---:|---|
| magic | +0 | `LUT2`，构建时断言 |
| active | +8 | `active_word_va=0x16F0D0B0`，最后写 |
| `preview_sel` | +20 | 0 表示关闭预览槽 |
| `num_slots` | +24 | 默认 19，`--looks N` 写 `N+1` |
| `focus_row` | +28 | 0..7 |
| `adjust[]` | +32 | 每槽 6 B，stride 6 |
| `sharpness[]` | +260 | 每槽 1 B；127 = 跟随原厂，槽 0 同时存原厂基线 |
| `names[]` | +756 | 19×32 B UTF-8 |
| `armed` | +1364 (`0x554`) | 菜单一次串联用，消费后清零 |
| `ids[]` | +1368 (`0x558`) | 19×4 B 稳定 look id |

合同：`LvState` 不超过 2048 B；`lv_patch_rows` 的写指针必须落在
`[lv+0x100, lv+0x2EE0)`，否则拒绝写。

## 实现路径

### 1. 按键与导航

面板 `action` 按值分流：

| 值 | 行为 |
|---:|---|
| 0 | 风格态：放行原生逻辑，同时刷新行名 |
| 1 | 确定：提交当前预览槽 |
| 5 / 6 | 右 / 左逐格移动 |
| 10 | 转盘滚动 belt |
| 15 / 17 | 光标伴随动作：滚动应用后再更新高亮 |
| 16 | belt 选中：切槽并下发该槽参数 |
| 20 / 21 | +1 / −1 调整当前项 |

`cursor` 负责焦点高亮与滚动；`render` 负责 19 槽的可见窗口；`setvis` 过滤非本面板的可见性请求。

### 2. 提交与取消

- 只有“确定”（action 1）才提交：`apply_slot(sel)` 下发当前预览槽，再 `cfg_save_atomic(sel)`
  原子写 `/setting/zvc/zvc.cfg`（268 B：临时文件 + fsync + rename + fsync(dir)）。
- 下发失败不阻止持久化（V2-53）：无 kmod 时 FD 通道返回 `EBADF`，只记 `last_error`，
  用户设定仍应落盘；配置写失败则返回负值，保留旧的 `saved_*`，面板不承认新值。
- `MENU`、半按、左键取消：`rollback_preview()` 恢复 `adjust/sharpness`，预览槽号回到
  `saved_sel`，并 `apply_slot(saved_sel)` 恢复已保存槽。
- `--preview N` 只做临时预览，不落配置；退出预览时恢复。

### 2.1 锐度（A7C 原生 get/submit）

锐度不走 LUT 包，而是复刻原生 `ViewCreativeStyle` 的下发链路
`0x4881D8 get` / `0x48824C submit`（wrapper = `[view+0x154]`）：

- 槽值 `127` = 跟随原厂。首次 `get` 成功时锁定原厂基线并写进槽 0，由
  `/setting/zvc/zvc.cfg` 持久化；因此「关闭」（槽 0）下发的就是原厂值。
- 面板显示 `−5..+5`（原生值域），`row_value` 把 127 解析成基线；箭头在 ±5 收边。
- 切换槽（action 16）、确定（action 1）、取消回滚与 `bump` 都只走
  `push_sharpness(view, want)`；`bump` 下发失败不落值，`last_error` 记录负返回值。
- `get` 的 `box>0`（高光/阴影/褪色页）时第 5 槽是「褪色」，绝不下发锐度。


### 3. 菜单联动

`page7.bin`（设置菜单第 7 页签的 `LUT选择` 行）调用 `fn_open_view(0x20, 0)`，面板检查 `armed` 后消费一次；
该四元组由 `zvc_boot` 填进 shim 的 `g_cfg`（退役的 `style_menu` 曾用同样的入口）。
`armed` 只在 `armed_off < 0x4000` 且 magic=`LUT2` 时有效，防止陈旧状态误开面板。

## 关键参数与来源

| 参数 | 值 | 来源 |
|---|---|---|
| viewUnified2 基址 | `0x16529000` | `docs/30-.../03`，checksum 锁定 |
| cave | `0x9E40A8`，12000 B 连续零区；面板配额 8632 B | `docs/30-.../02`；`build.py` 逐字节断言全零 |
| 5 站点 VA/原字节/恢复点 | 见上表 | `docs/30-.../03` + `lut_view_v2_manifest.json` |
| 槽数 | 19（slot 0 = 关闭） | viewUnified2 原生槽数 |
| 状态大小 | 1444 B | `state_size` 断言 |
| 名字区 | +756，19×32 B | manifest `names_off/stride/count` |
| id 区 | +1368，19×4 B | manifest `ids_off/stride/count` |
| 焦点 | 0..7 | 面板绘制 8 行 |
| 配置 | `/setting/zvc/zvc.cfg`，268 B | V2-53 |
| 清理余量 | `ZERO_SLACK=512` | `install.py`：undo 时多清 512 B |
| 组装取整 | 第 8 轮才检查折叠索引 | M8 v2 光标接管 |

## 构建

```bash
python src/lut_view_v2/build.py
```

构建读取项目根目录 `source/` 下自备的 `viewUnified2.so`，并断言：`VU2=0x16529000`、cave 在 lib 中为零、5 站点原字节唯一、blob 能放入 cave、
重定位全为 `ABS32` 且 4 字节对齐、`state_size ≤ 2048`、重建字节一致。

## 部署与调试

```bash
python src/lut_view_v2/install.py --check          # 只读核对
python src/lut_view_v2/install.py                 # 安装并激活
python src/lut_view_v2/install.py --no-activate   # 只装不激活
python src/lut_view_v2/install.py --deactivate    # 停止接管
python src/lut_view_v2/install.py --undo          # 恢复原厂字节并清 cave
```

调试参数（均需配合 `--preview N`）：

```bash
--focus 0..7
--vals "c,h,s,f,sa,sh"      # 对比,高光,阴影,褪色,饱和,锐度
--strength 1..10
--looks 0..18               # 同时写 num_slots=N+1
--names "名字1,名字2,..."
--names-from <bundle>       # 从 ZVLOOK01 取 name/id
--force                     # 仅限未注入状态；已注入时禁用
```

撤销必须“先恢复 5 个站点，再清 cave”；`--undo` 已按此顺序实现。

## 雷区

- 5 站点必须同进同退；任何一处失败都要整体撤销。
- 补丁桩保持 8 B，不要用 NOP 填充来对齐。
- `active` 最后写，先写状态再置位。
- 下发失败只记错误、仍要落盘；落盘失败必须保留旧 `saved_*`，不能半承认新值。
- 面板 magic 不是 `LUT2`、`armed` 已过期或越界时，一律拒绝消费。
- 撤销时先站点后 cave，顺序反过来会留悬空桩。
- 注入前 cave 必须为零；不为零说明上一次没清干净，先 `--undo`。

## 关联文档

- [M8 重做方案与任务](../../docs/archive/30-M3M5M7M8-常驻链与注入/02-M8重做-lut_view_v2方案与任务.md)
- [M8v2 静态定位与适配](../../docs/archive/30-M3M5M7M8-常驻链与注入/03-M8v2-静态定位与适配.md)
- [常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md)
- [代码版本表](../../docs/archive/90-全局/03-代码版本表.md)
