"""E01/E02 离线单测：zvc.cfg 的编码/校验/逐槽映射（host 编译 zvc_cfg.h）。

面板本身只跑在 ARM 上，但配置 ABI 是纯函数，用 zig 以 host 目标编译
src/zvc_cfg.h 里的 encode/seal/valid/apply，验证：

  * ZvcConfigState / ZvcCfgLook 布局；
  * 编码后 CRC 自洽，改一个字节 / 改 magic 即判坏；
  * 按 look_id 逐槽映射（槽重排后仍对齐）；
  * 冷启动裸 blob（look_id 全 0）按槽位回退，选中槽用保存的槽号。

运行：python -m pytest tools/test_zvc_cfg.py -q
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TMP = ROOT / "tmp"

HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include "zvc_cfg.h"

static int fails;
#define CHECK(c) do { if (!(c)) { \
    printf("FAIL %d: %s\n", __LINE__, #c); fails++; } } while (0)

static ZvcLookAdjust mkadj(int a, int b, int c, int d, int e, int s)
{
    ZvcLookAdjust x;
    x.contrast = (int8_t)a; x.saturation = (int8_t)b;
    x.highlights = (int8_t)c; x.shadows = (int8_t)d;
    x.fade = (uint8_t)e; x.strength10 = (uint8_t)s;
    return x;
}

int main(void)
{
    CHECK(sizeof(ZvcCfgLook) == 12);
    CHECK(sizeof(ZvcConfigState) == 268);

    uint32_t ids[ZVC_CFG_SLOTS];
    ZvcLookAdjust adj[ZVC_CFG_SLOTS];
    int8_t sharp[ZVC_CFG_SLOTS];
    memset(ids, 0, sizeof(ids));
    memset(sharp, 0, sizeof(sharp));
    for (unsigned i = 0; i < ZVC_CFG_SLOTS; i++)
        adj[i] = mkadj(0, 0, 0, 0, 0, 10);

    ids[0] = 0u; ids[1] = 0x11111111u; ids[2] = 0x22222222u;
    adj[1] = mkadj(1, -2, 3, -4, 5, 8);
    adj[2] = mkadj(-1, 2, -3, 4, 6, 9);
    sharp[1] = 4; sharp[2] = -7;

    ZvcConfigState cfg;
    zvc_cfg_encode(&cfg, ids, adj, sharp, 3u, 2u);
    CHECK(cfg.magic == ZVC_CFG_MAGIC);
    CHECK(cfg.version == ZVC_CFG_VERSION);
    CHECK(cfg.count == 3u);
    CHECK(cfg.selected_id == 0x22222222u);
    CHECK(cfg.sel_slot == 2u);
    CHECK(zvc_cfg_valid(&cfg));

    /* 改一个字节 -> CRC 失配 */
    ZvcConfigState bad = cfg;
    ((uint8_t *)&bad)[7] ^= 0x01u;
    CHECK(!zvc_cfg_valid(&bad));

    /* 错 magic（如残留 ZV-E10 蓝本 cfg）-> 丢弃 */
    bad = cfg;
    bad.magic = 0x4343565Au; /* "ZVCC" */
    CHECK(!zvc_cfg_valid(&bad));

    /* 槽重排后按 look_id 对齐：当前 [关闭, 22, 11]，应映射回 adj[2]->slot1 */
    uint32_t cur[ZVC_CFG_SLOTS];
    memset(cur, 0, sizeof(cur));
    cur[0] = 0u; cur[1] = 0x22222222u; cur[2] = 0x11111111u;
    ZvcLookAdjust out[ZVC_CFG_SLOTS];
    int8_t osharp[ZVC_CFG_SLOTS];
    for (unsigned i = 0; i < ZVC_CFG_SLOTS; i++) {
        out[i] = mkadj(9, 9, 9, 9, 9, 1); /* 哨兵 */
        osharp[i] = 0;
    }
    uint32_t sel = 99u;
    uint32_t matched = zvc_cfg_apply(&cfg, cur, 3u, out, osharp, &sel);
    CHECK(matched == 3u);                   /* 槽 0（id 0）+ 两个已分配槽 */
    CHECK(sel == 1u);                       /* 选中 22 -> 当前槽 1 */
    CHECK(out[1].contrast == -1);           /* cfg 槽 2 的 adjust */
    CHECK(out[1].strength10 == 9u);
    CHECK(osharp[1] == -7);
    CHECK(out[2].contrast == 1);            /* cfg 槽 1 的 adjust */
    CHECK(osharp[2] == 4);
    CHECK(out[3].contrast == 9);            /* 越界槽保持哨兵 */

    /* 冷启动裸 blob（look_id 全 0）：按槽位回退恢复 */
    uint32_t cold[ZVC_CFG_SLOTS];
    memset(cold, 0, sizeof(cold));
    for (unsigned i = 0; i < ZVC_CFG_SLOTS; i++) {
        out[i] = mkadj(9, 9, 9, 9, 9, 1); /* 哨兵 */
        osharp[i] = 0;
    }
    sel = 99u;
    matched = zvc_cfg_apply(&cfg, cold, 3u, out, osharp, &sel);
    CHECK(matched == 3u);
    CHECK(sel == 2u);                       /* id 找不到 -> 用保存的槽号 */
    CHECK(out[1].contrast == 1);            /* cfg 槽 1 按槽位回填 */
    CHECK(out[1].strength10 == 8u);
    CHECK(osharp[1] == 4);
    CHECK(out[2].contrast == -1);           /* cfg 槽 2 按槽位回填 */
    CHECK(osharp[2] == -7);
    CHECK(out[3].contrast == 9);            /* 越界槽保持哨兵 */

    if (fails)
        printf("%d check(s) failed\n", fails);
    else
        printf("zvc_cfg OK\n");
    return fails ? 1 : 0;
}
"""


def _zig() -> Path:
    env = os.environ.get("ZVC_ZIG")
    if env:
        p = Path(env)
        if p.is_file():
            return p
    found = shutil.which("zig")
    if found:
        return Path(found)
    cand = ROOT.parent / "a7c_wifi_agent" / "toolchain" / "zig" / "ziglang" / (
        "zig.exe" if os.name == "nt" else "zig")
    if cand.is_file():
        return cand
    raise SystemExit("No zig found: set ZVC_ZIG")


def test_zvc_cfg_host():
    TMP.mkdir(exist_ok=True)
    src = TMP / "test_zvc_cfg_host.c"
    exe = TMP / ("test_zvc_cfg_host.exe" if os.name == "nt" else "test_zvc_cfg_host")
    src.write_text(HARNESS, encoding="utf-8")
    try:
        subprocess.run(
            [str(_zig()), "cc", "-O1", "-I", str(ROOT / "src"), str(src), "-o", str(exe)],
            check=True,
        )
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
        assert "zvc_cfg OK" in out.stdout, out.stdout + out.stderr
    finally:
        for p in (src, exe, exe.with_suffix(".pdb")):
            if p.exists():
                p.unlink()


if __name__ == "__main__":
    sys.exit(subprocess.call([sys.executable, "-m", "pytest", __file__, "-q"]))
