# sd_import：SD 卡热导入数据层（预留）

本组件是“从 SD 卡导入 look 包”的数据层，当前**未接入构建与启动链**：没有构建脚本，
`zvc_boot` 也不装载它。代码已实现只读 FAT32 挂载、目录遍历和 `ZVLOOK01` 包校验，
保留给后续把导入入口接到菜单时使用。

本文件是 `docs/` 内部笔记的组件级归档；接口约定见
[常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md) §5.1。

## 范围与约束

- 只读：不写卡、不建目录、不删除文件。
- 无 libc：调用方提供 512 B 扇区读取回调 `ZvcSdBlockRead`。
- 只支持 FAT32。A7C 的卡是 FAT32（MBR，分区起始 LBA 2048，250:11），
  社区蓝图里的 exFAT 解析器**不复用**。
- 只认 `*.BIN`（大小写不敏感）；文件名按 LFN 转 UTF-8，截断到 64 B。

## 常量

| 宏 | 值 | 用途 |
|---|---:|---|
| `ZVC_SD_MAX_PACKS` | 8 | 单次列出上限 |
| `ZVC_SD_NAME_MAX` | 64 | UTF-8 名字缓冲 |
| `ZVC_SD_PACK_MAX` | 65536 | 单包上限 |
| `ZVC_SD_SECTOR` | 512 | 扇区大小 |
| `ZVC_SD_ENTRY_SIZE` | 2156 | bundle 单条 look 记录 |
| `ZVC_SD_MAX_LOOKS` | 18 | 单包 look 上限 |

包格式：8 B magic `ZVLOOK01` + `version=1`(4 B) + `count`(4 B) + `entry size=2156`(4 B)，
合计 20 B 头；随后 `count × 2156 B` entry，末尾 4 B CRC32；总长必须等于 `20 + count*2156 + 4`。

## API

| 函数 | 语义 |
|---|---|
| `zvc_sd_mount(fs, read, ctx, part_lba)` | 读 BPB，校验 512 B 扇区、FAT32、簇大小与根簇，填充 `ZvcSdFs` |
| `zvc_sd_list(fs, dir, out, max)` | 列目录下 `*.BIN`，返回条数或负错误码 |
| `zvc_sd_read_pack(fs, entry, buf, cap)` | 按簇链拷一包到 `buf`，返回长度或负错误码 |
| `zvc_sd_check_bundle(data, size)` | 校验 `ZVLOOK01` magic、版本、条数、长度与 CRC32，返回 look 数 |

错误码：`ZVC_SD_OK=0`，`EIO=-1`，`EFORMAT=-2`，`EBPS=-3`，`ENOENT=-4`，
`EFULL=-5`，`EBUNDLE=-6`，`ECRC=-7`。

## 运行时绑定（预留）

菜单侧不直接依赖本文件的内部结构，而是通过 `ZvcSdBinding`（`ZVC_SD_ABI_VERSION=1`）取得
视图基址、`libObj` 基址、DA 上下文、行号、状态/进入/绘制/确认回调、直接标签、保存配置、
关闭弹窗和 4 个保留字。boot 负责填这张表；当前 boot 尚未填，因此面板里不会出现 SD 入口。

## 设计路径

1. 菜单增加一行“SD 导入”，只在绑定版本匹配时显示。
2. 进入后调用 `zvc_sd_mount()`，用 boot 提供的扇区读取回调读 MBR/BPB。
3. `zvc_sd_list()` 列出卡上 `*.BIN`，确认回调交给 `zvc_sd_read_pack()`。
4. `zvc_sd_check_bundle()` 通过后，把 18 条 look 交给 `feed_catalog()` 的
   `MATCH → LOAD → COMMIT` 路径，写入 `dyn_look` 的 2048 B 槽。
5. 导入完成后刷新面板名字槽（`LvState+0x2F4`）。注意：当前实现里热导入包仍需持久化并
   重启后才全量生效，boot 的名字喂入只在启动时做一次。

## 尚未闭环的点

| 缺口 | 影响 |
|---|---|
| 菜单 action 表 ABI 未定 | 无法固定“SD 导入”行的回调地址 |
| 标签/关闭弹窗函数地址未确认 | `ZvcSdBinding.label_direct`/`close_popup` 仍为空 |
| DA 上下文偏移未取证 | `da_ctx` 不能安全填写 |
| 没有内核态块设备读取路径 | 需要决定由 boot 直读还是经内核服务 |
| 没有构建脚本 | 当前只作为源码保留，不产出 `.o`/镜像 |

在这些点闭环前，不要把它接进生产启动链；否则会出现“菜单有入口但读卡失败”的半成品状态。

## 关联文档

- [常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md)
- [代码版本表](../../docs/archive/90-全局/03-代码版本表.md)
