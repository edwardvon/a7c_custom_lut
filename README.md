# A7C Custom LUT

> ## 声明
>
> - 本项目是**个人研究与技术验证**项目，仅供学习研究，按现状提供，不构成任何产品，也不提供任何形式的担保。
> - 安装会修改相机的开机加载配置并在运行期改写内存，异常时可能导致相机重启或无法正常启动，风险自负。
> - 仓库**不包含**索尼固件、厂商二进制，也不提供获取设备侧命令通道的方法。请仅在自有设备上使用，风险自负。

## 功能

- **18 个可见槽位**，命名随滤镜包自动更新
- **原生菜单集成**：在相机「创意风格」菜单中新增「创意风格 / 微调量」两行入口与槽位列表
- **微调面板**：对比度 / 高光 / 阴影 / 褪色 / 饱和度 / 锐度，另加强度，按槽持久化
- **四条成像管道**：坐标重排、预览 Gamma、照片 Gamma、405 节点色彩网格
- **持久化与回滚**：安装清单、代际校验、启动守卫、失败自动回退；支持卸载与热导入

## 注入后的菜单结果

开机注入成功后，原生MENU菜单（第 1 组标签页，第 14 页）会在原厂 3 行之后追加 2 行：

```text
MENU菜单
└─ 第 1 组标签页 / 第 14 页
   ├─ 原厂行 ×3
   ├─ 创意风格    [关 / 开]
   └─ 微调量      [调整 / 取消]
```

| 菜单入口 | 行为                                                         | 实现情况                             |
| ---- | ---------------------------------------------------------- | -------------------------------- |
| 创意风格 | 显示自定义 look 的关 / 开状态                                        | 菜单项已注入；开关尚未接入成像逻辑，当前仅做展示         |
| 微调量  | 确认后武装面板，直接打开原生 `ViewCreativeStyle`（view `0x20`），由 LUT 面板接管 | 已实现一步直达                          |
| 面板槽位 | 「关闭」+ 18 个 look 槽，滚动选择、实时预览                                | 已实现，槽名随滤镜包更新                     |
| 面板微调 | 对比度 / 高光 / 阴影 / 褪色 / 饱和度 / 锐度，另加强度                         | 已实现，确认后写入 `/setting/zvc/zvc.cfg` |

整体状态：启动注入、菜单两行、面板接管、4 个成像站点接管、持久化与失败回滚均已打通；
「创意风格」行的关 / 开开关、SD 卡热导入仍是预留项，机内 PP 互斥尚未处理。

## 架构（示意）

```mermaid
flowchart LR
    A[预加载器] --> B[启动器]
    B --> C[内核模块]
    B --> D[菜单载荷]
    B --> E[面板载荷]
    C --> F[成像链路 4 个接管点]
    D --> G[原生菜单]
    E --> H[微调面板]
    F --> I[取景 / 照片输出]
```

| 组件   | 产物                  | 作用                      |
| ---- | ------------------- | ----------------------- |
| 预加载器 | `libzvc_preload.so` | 开机入口，转入启动器              |
| 启动器  | `zvc_boot.elf`      | 校验载荷完整性，加载模块与菜单/面板，失败回滚 |
| 内核模块 | `zvc_fl4.ko`        | 在四个调用点接管成像参数            |
| 菜单载荷 | `style_menu.bin`    | 向原生菜单注入自定义标签与槽位列表       |
| 面板载荷 | `lut_view.bin`      | 微调面板，提交后持久化到 `zvc.cfg`  |
| 滤镜包  | `a7c_looks.bin`     | `ZVLOOK01` 容器，内置 18 条配方 |

## 仓库结构

```
a7c_custom_lut/
├─ src/
│  ├─ zvc_boot/       预加载器 + freestanding 启动器（ARM）
│  ├─ fl4_kmod/       内核模块、站点表生成、设备侧控制工具
│  ├─ style_menu/     原生菜单载荷
│  ├─ lut_view_v2/    微调面板 v2
│  ├─ sd_import/      SD 热导入源码（预留，未接入构建）
│  ├─ sites/          构建期站点表
│  └─ zvc_cfg.h       微调持久化 ABI
├─ tools/             编译产物组装、安装/卸载/诊断/热导入/打包与单元测试
├─ looks/             内置滤镜包
├─ AGENTS.md          面向 AI 代理的二次开发指南
└─ README.md          本文件
```

## 组件文档

每个组件目录内附有独立说明，包含实现路径、关键参数与来源、构建/验证方式和已知雷区：

| 文档                                                       | 组件          | 主要内容                                   |
| -------------------------------------------------------- | ----------- | -------------------------------------- |
| [src/zvc\_boot/README.md](src/zvc_boot/README.md)        | 预加载器 + 启动器  | 45 秒门控、guard/journal、菜单与面板注入、look 数据喂入 |
| [src/fl4\_kmod/README.md](src/fl4_kmod/README.md)        | 内核模块 + 控制工具 | 4 个色彩站点、双缓冲发布、FD 通道、色彩合成参数             |
| [src/style\_menu/README.md](src/style_menu/README.md)    | 菜单载荷        | 菜单两行注入、钩子与恢复点、资源校验、安装/撤销顺序             |
| [src/lut\_view\_v2/README.md](src/lut_view_v2/README.md) | 微调面板 v2     | 原生面板接管、5 个站点、LvState 布局、提交/取消语义        |
| [src/sd\_import/README.md](src/sd_import/README.md)      | SD 热导入（预留）  | FAT32 只读数据层、ZVLOOK01 包格式、未接入构建的缺口      |

## 前置条件

- Python 3.9+，`python -m pip install -r requirements.txt`
- ARM 交叉工具链：设置 `ZVC_ZIG` 指向 `zig`（推荐），或设置 `ZVC_ARM_TOOLCHAIN` 指向 `arm-none-eabi-*`
- **自备固件镜像**并解包到项目根目录上一级的固定相对路径（仓库不附带）：

```
../a7c_fw/firmware.tar_unpacked/0700_part_image/
├─ dev/nflasha3_unpacked/av-cam.bin
└─ dev/nflasha15_unpacked/
   ├─ lib/viewUnified2.so
   └─ share/app/string_simplifiedchinese.uxc
```

构建脚本会逐字节校验站点表与固件镜像；镜像不匹配会直接失败，不会产出可疑产物。

## 编译

按依赖顺序执行：

```bash
python src/style_menu/build.py
python src/lut_view_v2/build.py
python src/fl4_kmod/build_fl4.py
python src/zvc_boot/build_preload.py
python src/zvc_boot/build_boot.py
```

随后把构建产物组装成安装载荷：

```bash
python tools/make_prebuilt.py            # 输出到 prebuilt/
```

`prebuilt/` 结构（`tools/install.py` 直接消费）：

| 文件                  | 来源                                          |
| ------------------- | ------------------------------------------- |
| `zvc_fl4.ko`        | `src/fl4_kmod/build/zvc_fl4.ko`             |
| `style_menu.bin`    | `src/style_menu/build/style_menu.bin`       |
| `lut_view.bin`      | `src/lut_view_v2/build/lut_view_v2.bin`（改名） |
| `zvc_boot.elf`      | `src/zvc_boot/build/zvc_boot.elf`           |
| `libzvc_preload.so` | `src/zvc_boot/build/libzvc_preload.so`      |
| `a7c_looks.bin`     | `looks/default-18.bin`（可用 `--bundle` 指定）    |
| `manifest.json`     | 每个文件的字节数 + SHA-256 + 代际指纹                   |

## 安装与运维

设备侧命令通道不随仓库提供（Wi-Fi 命令代理、USB 文件邮箱或索尼服务模式终端皆可）。以下命令均通过已有通道执行。

```bash
# 安装（首次会写入开机预加载入口）；完成后手动关机再开机生效
python tools/install.py --payload-dir prebuilt --transport wifi --ip <相机IP>
python tools/install.py --payload-dir prebuilt --transport jiritsu --jiritsu-root ..

# 诊断 / 清理 / 卸载
python tools/diagnose.py --output diag.json
python tools/cleanup.py --dry-run          # 相机已无法启动时按 install.json 清理
python tools/uninstall.py --remove-preload # 移除载荷与预加载行
python tools/uninstall.py --purge          # 连同 /setting/zvc 全部内容

# 热导入滤镜包（不重启）
python tools/hot_import.py looks/default-18.bin --transport wifi --ip <相机IP>

# 打包自定义配方（1..18 个 .zvelook）
python tools/pack_bundle.py my-look.zvelook -o a7c_looks.bin
```

`install.py` 会比较设备现状，已一致时不做任何写入。升级后指纹变化见 `src/*/build/*_manifest.json` 与设备上的 `install.json`。

## 测试

```bash
python -m unittest discover -s tools -p "test_*.py"
```

测试覆盖配方格式、ABI 与安装逻辑，全部离线执行，不接触设备。

## 兼容性与已知限制

- **只针对 A7C 固件 2.02**：其他固件会被启动守卫拒绝，请勿尝试套用。
- 配方为参考实现的数值，仅作功能基线；实际观感需实拍复核。
- 可见槽位 18 个，动态槽上限 24。
- 预览与照片链路共用同一组参数，极强参数下存在画质取舍。
- `src/sd_import/` 为预留代码，尚未接入构建与启动链。

## 来源与致谢

- 架构、配方格式与部分算法参考自 **dino2048/ZV-E10-Custom-LUT**：<https://github.com/dino2048/ZV-E10-Custom-LUT>。本项目只复用其思路与容器格式（`zve10-look/1`），A7C 的地址、站点、ABI 与数值均在本机重新核定。
- `looks/default-18.bin` 为参考实现 18 条配方的重新打包结果，仅作功能基线。
- 感谢上述项目的作者公开研究与实现，为本项目提供了对照与起点。

## 许可

本项目以 **GNU General Public License v3.0（GPL-3.0）** 发布，全文见 [LICENSE](LICENSE)。第三方固件、厂商二进制与商标归其各自权利人所有。

***

二次开发（AI 代理或自动化工具）请先读 [AGENTS.md](AGENTS.md)：仓库地图、构建链、运行期拓扑、ABI 与不变量都在那里。
