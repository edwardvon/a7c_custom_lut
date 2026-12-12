# fl4_kmod：色彩四站点内核补丁

本组件在 `av-cam.elf` 运行期替换 4 个色彩处理站点，把机内 Cx 模块的静态矩阵/曲线改由
`dyn_look` 双缓冲状态驱动，从而让菜单和面板选择的 look 直接参与静态照片与取景链。
补丁只改内存，不写 flash；掉电或重启即恢复。

本文件是 `docs/` 内部笔记的组件级归档；推导与取证仍在 `docs/`。

## 产物

| 产物 | 大小 | MD5 / 关键值 | 说明 |
|---|---:|---|---|
| `build/zvc_fl4.ko` | 10948 B | `4d8aed14fdf8fbee57c0fafcc33487c5` | 运行期补丁模块 |
| `build/fl4_ctl.elf` | 2184 B | `8b1c5a3f27e2e35b5ab540af5b6354cb` | 状态/参数控制工具 |
| `build/load_looks.elf` | 2584 B | `2496084780013f3cc419ef31691ae497` | look 包载入工具 |
| `build/fl4_manifest.json` | — | — | 站点、尺寸、校验断言 |

模块必须挂载在目标内核上：`vermagic` 与运行内核逐字节相同（含末尾空格），否则 `init_module` 失败。

## 修改的四个站点

| 名称 | VA | 长度 | 作用 |
|---|---|---:|---|
| `COORD` | `0x63DFD206` | 12 | 坐标/色度处理入口，接管矩阵系数写入 |
| `GRID` | `0x63E00E84` | 12 | 3×3 网格变换入口，按 look/强度缩放 |
| `PHOTO_GAMMA` | `0x63C43778` | 14 | 静态照片 gamma 站点 |
| `PGAMMA` | `0x63E2F24C` | 14 | 取景/预览 gamma 站点 |

站点真源是 `src/sites/av-cam-sites.tsv`，由 M1.7 在 `av-cam.elf` 扫码得到，构建脚本
`build_fl4.py` 读取后做唯一性校验并生成 `build/fl4_sites.h`。

> 已知缺口：当前工作区没有 `src/sites/av-cam-sites.tsv`。重新构建前需要先从 M1.7
> 证据（`tmp/m1_sites.tsv`）按脚本期望格式补齐该文件；否则 `build_fl4.py` 无法生成站点表。
> 已构建的 `build/fl4_sites.h` 与 `build/fl4_manifest.json` 仍可作为站点值的对照。

## 实现路径

### 1. 模块形态

- `ET_REL`/`EM_ARM`/`EABI5`，无 `cleanup_module`，`exit=0`。
- `this_module` 0x13C，`name@0x0C`，`init@0xBC`；`vermagic` 与对端内核一致。
- 重定位只允许 `{ABS32, CALL, JUMP24}`；未定义符号只允许
  `{printk, stop_machine, on_each_cpu, kallsyms_lookup_name}`。
- 不从模块导出任何符号。

### 2. 打补丁

`init_module` 先 `kallsyms_lookup_name` 解析所需内核函数，然后对每个站点：

1. 校验窗口原始字节等于站点表记录（`orig`），不一致直接放弃；
2. 在 `stop_machine` 保护下写入跳转/重放桩；
3. flush 对应 I-cache/D-cache。

12 B 站点用 `movw/movt + blx/bx` 跳桩；14 B 站点先重放被覆盖的原指令，再在尾部跳转。
所有跳转目标都落在模块自己的代码段内。

### 3. 双缓冲与发布

- `dyn_look` 状态为双缓冲 + seqlock（generation 计数、奇偶校验）。
- 快照按 hook 拆分：COORD 48 B、GRID 16 B、GAMMA 396 B；四类读取共享 seqlock，重试上限 8 次，失败即走原厂路径。
- `load_busy` 用 `LDREX/STREX` 保护，避免发布到一半被读取。
- look 切换只在下一个处理边界生效，读侧看到 generation 变化才重新取指针。

### 4. 回调消费点

| 站点/钩子 | 消费内容 | 位置 |
|---|---|---|
| `COORD` | 3×3 矩阵、转置模式、输出系数 | bar3+`0x50`；转置 `*(*B)+0xAE`；系数 `b3+0x36` 与镜像 `*(B+8)+0x6A` |
| `GRID` | 网格目标缓冲与懒缩放 | dest+`0x14`/`0x18` |
| `PHOTO_GAMMA` | 发布好的 10-bit 合成曲线 | 被调函数入口 `0x63C43778` |
| `PGAMMA` | 发布好的 10-bit 合成曲线 | 入口 `0x63E2F24C`，按需重采样到预览段表 |

`zvc_compose_gamma10()` 在 `publish()` 内一次完成：以 `STOCK_GAMMA` 为基线混合 look、应用 `tone10`
（中灰 `471`、对比/高光/阴影/褪色），hook 只做门禁、拷贝与轴重采样；重采样失败时回退原厂曲线。

## 色彩合成参数与来源

| 参数 | 值/公式 | 来源 |
|---|---|---|
| 单位 | Q10 恒等 = 1024 | M6 拟合基线 |
| 三通道权重 | `{306, 601, 117}`，`>>10`，限制在 252..948 | 对端 av-cam 现行矩阵 |
| 默认矩阵 | eye / neutral 现行值作为恒等基线 | M6.6 / M9.6 取证 |
| 颜色增益 | `gain = 1024 + sat*64`，clamp 0..1536 | M9.5（把旧 `48` 改为 `64`，避免 +9 档仍只 72%） |
| 饱和度 | `sat10 = 1024 + sat*48` | M9.5 |
| 系数存储 | 9 个 Q10 signed ×16；前 4 个低 4 位放大，越界饱和到 ±255 | `build_color()` |
| 第 9 分量 | `k8` 负责 `/8` 尺度还原，主权重 72% | M9.4 |
| 强度混合 | `blend10 = (strength10*52429 + 256) >> 9`，clamp 0..1024 | `publish()` |
| 色调 | `low = contrast − shadows`，`high = contrast + highlights` | M8 v2 曲线合同 |
| 褪色 | 曲线底 `fade*18` | 同上 |
| 网格缩放 | 按 `(look, strength)` 懒算，Q10，clamp ±64 | M6.6 |
| 参数打包 | ADJ/TONE 用 +16 bias：对比/饱和/高光/阴影/褪色 7..25，强度 0..100 | `fl4_ctl` / `dyn_look.h` |

这些值不是凭公式拍出来的结论，而是由 T2 写回字段、M9.5 十六进制回读和 M9.6 静态照片
gamma 反向拟合确认；改动前先看 [色彩拟合-验收-回滚](../../docs/archive/40-M9M11-拟合验收与回滚/00-色彩拟合-验收-回滚.md)。

## 控制通道

- 内核 FD 家族：`0x7E57..0x7E5E`，`CAP_SYS_ADMIN`。
- 写语义：只允许 `NR_write`，没有读接口；参数经 `fl4_ctl` 编码成二进制结构写入。
- 支持的控制：mask、ADJ、TONE、选择 look、原始 FD 透传、应用打包参数。
- `FD_CATALOG` 用于 look 包：`MATCH` 校验、`LOAD` 写入 2048 B 槽、`COMMIT` 以内容摘要提交
  （`crc32(头 12 B + 各 entry 尾 CRC 字)`，由 `load_looks.c:bundle_digest()` 计算）；
  catalog 一旦提交即密封，不能半包生效。
- 双缓冲快照在 `FD_GETSTAT`（或等价只读状态）中返回 generation/active/look 计数。

`load_looks` 负责把 `a7c_looks.bin` 解析成 18×2048 B 槽包，再走上述 catalog；`fl4_ctl`
只做单次状态/参数操作，二者不要混用。

## 构建与使用

```bash
python src/fl4_kmod/build_fl4.py
```

输出模块、`fl4_ctl.elf`、`load_looks.elf` 与 manifest。构建还要求两样输入：
`src/sites/av-cam-sites.tsv`（站点真源）与项目根目录 `source/` 下自备的
`av-cam.bin`（用于逐字节复核站点与门窗口）。缺任一项都会在 `read_sites()` 处失败。

设备侧（由 `zvc_boot` 自动完成，或手工）：

```bash
insmod /tmp/zvc_fl4.ko
fl4_ctl stat                 # 只看状态
fl4_ctl mask 0x3             # 选站点（mask/sel 支持十进制或 0x 十六进制）
                             # 位 0x10 = 色度自适应（T8.4，需同时置 0x2，默认关）
fl4_ctl adj  HEX             # 对比/饱和，+16 bias
fl4_ctl tone HEX             # 高光/阴影/褪色/强度
fl4_ctl sel N                # 选 look
fl4_ctl raw FD COUNT         # 原始 FD 透传
fl4_ctl apply PACKED SEL     # 应用打包参数
load_looks [a7c_looks.bin]   # 载入 look 包
```

`AGENTS.md` 把 `load`/`catalog` 也列在 `fl4_ctl` 下，属于合并描述；以源码
[fl4_ctl.c](./fl4_ctl.c) 的 usage 为准，载包由 [load_looks.c](./load_looks.c) 执行。

## 约束与雷区

- 站点窗口必须唯一且原始字节匹配；任何一条不符都不能写。
- 模块只对匹配 `vermagic` 的内核有效，换固件必须重编。
- 补丁是内存态，重启即恢复；回滚由 `zvc_boot` 的 journal 负责。
- 不要用 `pFunc 0xff03` 或 `/dev/mem` 探测内核虚拟地址；内核地址一律走 `/proc/kallsyms`。
- 静态照片链依赖 `PHOTO_GAMMA` 与 `PGAMMA` 两个站点同时生效；只打一个会出现预览/成片不一致。

## 关联文档

- [T2 四管道种子标定](../../docs/archive/20-M1-四管道定位/11-T2-四管道种子标定.md)
- [常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md)
- [色彩拟合-验收-回滚](../../docs/archive/40-M9M11-拟合验收与回滚/00-色彩拟合-验收-回滚.md)
- [代码版本表](../../docs/archive/90-全局/03-代码版本表.md)
