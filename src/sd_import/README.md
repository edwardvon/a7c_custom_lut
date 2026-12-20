# sd_import：SD 卡数据层

在相机进程内（`im.elf`）枚举目录、读文件、覆盖写、删除文件。主通道是 Fsys
（`libInfraFsys.so`，PrFILE2），已在 **FW 2.02 实机验证**（枚举 / 读 / 写 / 删除四项）。
`zvc_fsys.{h,c}` 现由 `src/zvc_boot/build_preload.py` 编入 `libzvc_preload.so`，
经 `src/zvc_boot/pack_import_sd.c` 接入管理页：SD 包库位于 `B:/7CM/LUTS/*.bin`，
方案 A 下机身 `/setting/a7c/packs/` 只保留活动缓存/老包，`/setting/a7c/import/` 为临时收件箱。

两条通道：

| 通道 | 状态 | 说明 |
|---|---|---|
| `zvc_fsys.{h,c}` | **推荐，已实机验证** | 走固件 Fsys，盘符 `B:`=SD、`A:`=内置；与卡的文件系统无关 |
| `zvc_sd.{h,c}` | 历史保留，未验证 | 裸 FAT32 只读（解析 BPB/簇链），依赖调用方提供扇区读回调 |

> 早期把测试卡判为 FAT32（MBR、起始 LBA 2048），但 2026-12-13 的 Fsys 枚举显示
> SD 上显示名在 DTA **外**、8.3 名为空，符合 exFAT 布局，两者矛盾。以 Fsys 实测为准；
> 若要用 `zvc_sd`，必须先读 BPB 复核卡格式。

## 使用条件

**运行环境**

| 条件 | 说明 |
|---|---|
| 机型/固件 | A7C FW 2.02（`39119_07.2025061901`）；2.03 偏移未复核 |
| 进程 | 必须在 `im.elf` 内调用。Wi-Fi 7777 shell 是独立进程，看不到 Fsys，只能 push/pull `/tmp` 搬运 |
| 库基址 | `libInfraFsys.so` 无 ASLR，2.02 基址 `0x062e8000`；入口都是 Thumb，调用要 `|1` |
| 调用方 | 提供函数指针表 `ZvcFsysApi`（本模块不链接 libc） |

**数据条件**

- 路径 ≤ 80 B；`find_info` 缓冲 ≥ `ZVC_FSYS_FIND_INFO_BYTES`（`0x828`）且可写
- 名称解析按卡格式分叉：`B:`（exFAT）显示名指针在 DTA `+0x00`（指向 DTA 外，取用前要复制）；
  `A:` 走 `+0x4a2` 的 8.3 名。`dta_name()` 已按 32/64 位分叉，主机回环有覆盖
- 大小取 DTA `+0x08/+0x0c`（低/高 32 位），属性 `+0x26`；没有 `stat` 接口

**写入纪律**（本项目 `写入禁止` 规则）

- 写/删属 L4：先列改动点、期望结果、回退步骤，获批准后执行
- 写顺序 `Open(…,0x0e)` → `Write` → `Flush` → `Close`，随后只读回读逐字节比对
- 写期间不要同时拍摄/回放；`/tmp` 在 `nflasha10` 上，测试文件用完必须删除并只读复读

## Fsys ABI（FW 2.02 取证）

| 项 | 语义 |
|---|---|
| `Open(path,&h,flags)` | `flags&3`：0→读、2→写、3→读写；`|0x04` 建立、`|0x08` 截断、`|0x10` 追加；`0x0e` = 覆盖写 |
| `Read(h,buf,n)` | 返回字节数；`0` = 文件尾；`<0` 错误 |
| `Write(h,buf,n)` | **返回写入字节数**（实机 32 B → `0x20`），判据 `rc == len`；`<0` 错误 |
| `Flush(h)` / `Close(h)` | `0` = 成功；`<0` 错误 |
| `FindFirst(pattern,attr,dta)` / `FindNext(dta)` | DTA `0x828` B；`+0x00` 显示名指针、`+0x08/+0x0c` 大小、`+0x26` 属性、`+0x4a2` 8.3 名 |
| `Remove(path)` | 单参数 `int Remove(const char*)`，`0` = 成功（`0x1a1dc`，反汇编 + 实机双证） |

绝对地址 = 基址 `0x062e8000` + 偏移，`|1` 置 Thumb：

`GetMountDrives 0x06300A0D`、`Close 0x06300FC1`、`Read 0x06301089`、`Write 0x063012A5`、
`Flush 0x06301D39`、`FindFirst 0x06301E89`、`FindNext 0x06302075`、`Remove 0x063021DD`、
`Open 0x0630657D`。

## API

**绑定表** `ZvcFsysApi`：由调用方填函数指针，未用到的可留空（`NULL` 会返回 `EARG`）：
`mounts` / `open` / `read` / `close` / `findfirst` / `findnext` / `write` / `flush` / `remove`。

**便捷函数**

| 函数 | 语义 |
|---|---|
| `zvc_fsys_mounted(api)` | `1` = `B:`（SD）已挂载 |
| `zvc_fsys_list(api, pattern, fi, out, max)` | 按通配枚举，解析 DTA 名字/大小/属性，返回条数 |
| `zvc_fsys_list_dir(api, dir, glob, fi, out, max)` | 目录 + 通配的便捷枚举，`glob` 空视为 `*` |
| `zvc_fsys_find_entry(api, dir, name, want_dir, fi)` | 在父目录中查找指定名称子项（遍历全部条目，不受输出容量限制，`1/0/负`） |
| `zvc_fsys_read_file(api, path, buf, cap, &len)` | 读整个文件；缓冲不足返回 `EFULL` |
| `zvc_fsys_copy_file(api, path, buf, cap, sink, ctx, &len)` | **流式**读，按 `cap` 分块交给 `sink`；不要求装下整个文件 |
| `zvc_fsys_write_file(api, path, data, len)` | 覆盖写整个文件（建立/截断），分块 `Write` + `Flush` |
| `zvc_fsys_remove(api, path)` | 删除文件；`api->remove` 为空返回 `EARG`，库返回负值统一归 `EIO` |
| `zvc_fsys_scan_fixed(api, dir, prefix, ext, …)` | 8.3 固定名（`PREFIX0001.EXT`）存在性枚举，保留旧用法 |

错误码：`ZVC_FSYS_OK=0`、`EARG=-1`、`EIO=-2`、`ENOENT=-3`、`EFULL=-4`、`EBIG=-5`。

`copy_file` 的 `sink` 是 `int (*)(const void *data, uint32_t len, void *ctx)`，返回 `0` 继续、
非 `0` 中止；中止时 `*out_len` 是**已交给 `sink`** 的字节数（含触发中止的那一块）。

## 典型用法

列出 SD 上的 look 包：

```c
static uint8_t fi[ZVC_FSYS_FIND_INFO_BYTES];
ZvcFsysListEntry out[8];
int n = zvc_fsys_list_dir(&api, "B:/7CM/LUTS", "*.BIN", fi, out, 8);
```

大包流式落到 `/tmp` 再走既有导入链（shim 的 4 KiB 写页装不下整包）：

```c
static int to_fd(const void *data, uint32_t len, void *ctx)
{
    int fd = *(int *)ctx;
    return fd_write_all(fd, data, len) == (int)len ? 0 : -1;   /* 调用方自备 */
}

static uint8_t mid[512];
int fd = open("/tmp/zvc_sd_import.bin", O_WRONLY | O_CREAT | O_TRUNC);
uint32_t got = 0;
int rc = zvc_fsys_copy_file(&api, "B:/7CM/LUTS/LOOKPACK.BIN", mid, sizeof(mid),
                            to_fd, &fd, &got);
```

写 + 校验 + 删除（L4，需批准）：

```c
if (zvc_fsys_write_file(&api, "B:/ZVCTEST.BIN", pat, 32) == ZVC_FSYS_OK &&
    zvc_fsys_read_file(&api, "B:/ZVCTEST.BIN", rd, sizeof(rd), &n) == ZVC_FSYS_OK &&
    n == 32 && memcmp(pat, rd, 32) == 0) {
    (void)zvc_fsys_remove(&api, "B:/ZVCTEST.BIN");
}
```

## 体积预算（Thumb `-Os`，2026-12-13 实测）

| 函数 | B | 函数 | B |
|---|---:|---|---:|
| `scan_fixed` | 678 | `list` | 474 |
| `list_dir` | 186 | `read_file` | 194 |
| `copy_file` | 168 | `write_file` | 144 |
| `find_probe` | 66 | `exists` | 64 |
| `remove` | 44 | `mounted` | 20 |
| 字符串常量 | 5 | **合计** | **2043** |

只读路径（`mounted`+`list`+`list_dir`+`find_probe`+`exists`+`copy_file`+`remove`）约 **1022 B**。
持久化 shim 五个 hole 里最大的连续余量只有 762 B（`rbig` 3368−2606），所以接线时要按函数拆到
两个 region，不能整段塞进一个洞。

## 卡上的包格式（`ZVLOOK01`）

8 B magic `ZVLOOK01` + `version=1`(4 B) + `count`(4 B) + `entry size=2156`(4 B) = 20 B 头，
随后 `count × 2156 B` 条目，末尾 4 B CRC32；总长必须等于 `20 + count*2156 + 4`。
常量：`ZVC_SD_MAX_PACKS=8`、`ZVC_SD_NAME_MAX=64`、`ZVC_SD_PACK_MAX=65536`、
`ZVC_SD_ENTRY_SIZE=2156`、`ZVC_SD_MAX_LOOKS=18`、`ZVC_SD_SECTOR=512`。

`zvc_sd` 的校验函数 `zvc_sd_check_bundle(data, size)` 与导入链无关，可直接复用于
`copy_file` 落盘后的整包校验。

## 验证记录

- 2026-12-13 实机（FW 2.02，`im.elf` pid 162，Fsys base `0x062e8000`）：
  `mnt=00000003`；枚举 `B:/`、`B:/PRIVATE`、`B:/DCIM/10061211`、`B:/PRIVATE/M4ROOT`；
  读 `MEDIAPRO.XML` 404 B、`CFG80211.TXT` 512 B/18693 B；
  写 `B:/ZVCTEST.BIN` 32 B（`w=0x20`、`f=0`、`c=0`）→ 回读 `len=0x20`、`diff=0`；
  `Remove` 返回 0，随后只读打开 `0x80000051`。探针形态与站点见
  `a7c_ui/notes/28-SD卡Fsys读写通道.md` §6。
- 主机回环（`tmp/test_fsys.c`，12 条用例）：名称解析（DTA 内 32/64 位分支）、截断计数、
  5000 B 分块写（4096+904，`flushed=1`）、空文件、`copy_file` 正常/中途叫停/参数错误/不存在、
  `remove` 成功/失败/未绑定。

## 尚未闭环的点

| 缺口 | 影响 |
|---|---|
| SD 扫描部分用例未实测 | 旧 `B:/ZVC` 路径的扫描/导入主用例已真机通过（2026-12-17：SD 包显示、导入激活、LUT 选择生效）；改为 `B:/7CM/LUTS` 包库后的真机验收待做，同名 SD 优先、坏包提示与无目录容错仅主机伪 Fsys 单测覆盖 |
| 菜单 action 表 ABI 未定 | 无法固定「SD 导入」行回调 |
| 标签/关闭弹窗函数地址未确认 | `ZvcSdBinding.label_direct`/`close_popup` 仍为空 |
| DA 上下文偏移未取证 | `da_ctx` 不能安全填写 |
| `Fsys_Rename` 未取证 | 「先写临时名再改名」的原子替换策略用不了 |
| 2.03 偏移未复核 | 换固件后所有绝对地址失效 |

热导入仍需持久化 + 重启才全量生效（boot 只在启动时喂一次名字槽）。

## 关联文档

- [SD 热导入：LUT 包选择菜单（方案）](SD热导入-LUT包选择菜单方案.md)
- [SD 卡 Fsys 读写通道（实机验证记录）](../../../a7c_ui/notes/28-SD卡Fsys读写通道.md)
- [常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md)
- [代码版本表](../../docs/archive/90-全局/03-代码版本表.md)
