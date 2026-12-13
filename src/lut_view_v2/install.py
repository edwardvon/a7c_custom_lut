"""把 lut_view_v2 blob 注入 im.elf 运行期内存（L3，不落 flash）。

四个站点：action 0x86F2E4、exit 0x86DD2C、cursor 0x86C9E8、render 0x86CAD8，
外加 set_vis 0x86E0CC（按 num_slots 过滤行可见性）。
每站点以 `ldr.w pc,[pc,#0]` + 运行期 tramp 地址覆盖前 8 字节；exit 剩余 2 字节、
render 剩余 4 字节保持原样（trampoline 已重放）。

流程：
  1. push build/lut_view_v2.bin -> /tmp/lutv.bin，push 生成的设备脚本
  2. 设备端校验：pid、viewUnified2 基址 == 0x16529000、cave (blob 长度 + 512，
     上限 8632 B) 全零、各站点 8 字节为原厂或本版补丁
  3. SIGSTOP 并等待全部线程进入 T 态 -> 写 blob -> 写各站点 -> 回读 md5
     -> 可选写 g_lv.active=1 -> CONT
  4. 任一步不符则自动还原全部站点与 cave

回退：`python install.py --undo` 逐站点恢复原厂字节并把 cave 清零；
     或直接重启机身（内存改动全部消失）。

V2-32：`--looks N`（0..18）会同时写 g_lv.num_slots = N+1，
面板据此用 U2 set_vis 隐藏多余的尾部行（默认不写 = 19 行全显示）。

阶段 4（V2-40..44）测试注入（可选，均需 --preview N）：
  --preview N            预览槽号（写 g_lv.preview_sel；0 = 关闭槽）
  --focus N              焦点位 0..7（写 g_lv.focus_row）
  --vals "c,h,s,f,sa,sh" 对比度,高光,阴影,褪色,饱和度,锐度（写 adjust[槽] + sharpness[槽]；
                         锐度 -5..+5，127 = 跟随相机原厂）
  --strength N           强度 1..10（写 adjust[槽].strength10）

槽名（动态名字，可与上面参数同时使用）：
  --names "名字1,名字2"   按序写槽 1..N 的 UTF-8 名字（槽 0 恒为「关闭」；
                         空项/未给 = 面板回退显示「自定义」）
  --names-from <bundle>  从 ZVLOOK01 bundle 每一项的 name 字段取槽名
                         （第 i 项 → 槽 i+1，与 load_looks 槽序一致）；
                         同时把该项 id 字段的 CRC32 写进 LvState.look_id[槽]（C03，只存不发）
"""
from __future__ import annotations

import binascii
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WORKSPACE = HERE.parents[2]
BUILD = HERE / "build"
BLOB = BUILD / "lut_view_v2.bin"
MANIFEST = BUILD / "lut_view_v2_manifest.json"

CAM = WORKSPACE / "a7c_wifi_agent" / "cam.py"
REMOTE_BLOB = "/tmp/lutv.bin"
REMOTE_SH = "/tmp/lutv_install.sh"
ZERO_SLACK = 512
# cave 0x9E40A8 起只有 8632 B 归面板所有：其后 0x9E6260 是 page7 的 rbig hole，
# 运行期那里已被 page7 blob 占用。零区校验/清零一律不得越过该边界。
PANEL_LIMIT = 0x9E6260 - 0x9E40A8   # 8632


def zero_span(length: int) -> int:
    return min(length + ZERO_SLACK, PANEL_LIMIT)


def m5(data: bytes) -> str:
    return hashlib.md5(data).hexdigest()


def cam_run(cmd: str) -> str:
    out = subprocess.run(
        [sys.executable, str(CAM), "run", cmd, "--timeout", "90"],
        capture_output=True, text=True, encoding="utf-8", errors="replace")
    if out.returncode != 0:
        raise SystemExit(f"cam run failed: {out.stdout}{out.stderr}")
    return out.stdout


def cam_push(remote: str, local: Path) -> str:
    out = subprocess.run(
        [sys.executable, str(CAM), "push", remote, "--file", str(local)],
        capture_output=True, text=True, encoding="utf-8", errors="replace")
    if out.returncode != 0:
        raise SystemExit(f"cam push failed: {out.stdout}{out.stderr}")
    return out.stdout.strip()


def octets(data: bytes) -> str:
    return "".join("\\%03o" % b for b in data)


def subst(text: str, mapping: dict) -> str:
    for key, val in mapping.items():
        text = text.replace("@" + key + "@", str(val))
    return text


def state_block(writes: list[tuple[int, bytes]]) -> str:
    """生成「SIGSTOP 期间写 LvState 字段」的脚本片段（每个字段独立 md5 回读）。"""
    out = ""
    for i, (off, data) in enumerate(writes):
        out += '  printf "%s" > /tmp/lutv_st%d.bin\n' % (octets(data), i)
        out += ('  $BB dd if=/tmp/lutv_st%d.bin of=/proc/$P/mem bs=1 seek=$((C + %d)) '
                '2>/dev/null\n') % (i, off)
        out += ('  echo "state[0x%X]=$(memmd5 $((C + %d)) %d) expect=%s"\n'
                % (off, off, len(data), m5(data)))
    return out


def parse_state_writes(manifest: dict) -> list[tuple[int, bytes]]:
    """解析阶段 4 测试参数，返回 (LvState 偏移, 字节) 列表。"""
    args = sys.argv

    def opt(name: str):
        if name not in args:
            return None
        i = args.index(name)
        if i + 1 >= len(args):
            raise SystemExit(f"{name} 需要参数")
        return args[i + 1]

    preview = opt("--preview")
    focus = opt("--focus")
    vals = opt("--vals")
    strength = opt("--strength")
    if preview is None:
        if focus is not None or vals is not None or strength is not None:
            raise SystemExit("--focus/--vals/--strength 需配合 --preview 使用")
        return []

    ns_default = int(manifest.get("num_slots_default", 19))
    try:
        p = int(preview)
    except ValueError:
        raise SystemExit("--preview 需要整数槽号")
    if not 0 <= p < ns_default:
        raise SystemExit(f"--preview 超出 0..{ns_default - 1}")

    writes: list[tuple[int, bytes]] = [
        (int(manifest.get("preview_sel_off", 0x14)), p.to_bytes(4, "little"))]
    if focus is not None:
        try:
            fv = int(focus)
        except ValueError:
            raise SystemExit("--focus 需要 0..7 的整数")
        if not 0 <= fv <= 7:
            raise SystemExit("--focus 超出 0..7")
        writes.append((int(manifest.get("focus_row_off", 0x1C)), fv.to_bytes(4, "little")))

    if vals is not None:
        try:
            parts = [int(x) for x in vals.split(",")]
        except ValueError:
            raise SystemExit("--vals 需要逗号分隔的整数")
        if len(parts) != 6:
            raise SystemExit("--vals 需要 6 个整数：对比度,高光,阴影,褪色,饱和度,锐度")
        names = ("对比度", "高光", "阴影", "褪色", "饱和度", "锐度")
        bounds = ((-9, 9), (-9, 9), (-9, 9), (0, 9), (-9, 9), (-5, 5))
        for nm, val, (lo, hi) in zip(names, parts, bounds):
            if not lo <= val <= hi and not (nm == "锐度" and val == 127):
                raise SystemExit(f"{nm} 超出 {lo}..{hi}（锐度另有 127 = 跟随原厂）")
        c, h, sh, fd, sa, sharp = parts
        st = 10
        if strength is not None:
            try:
                st = int(strength)
            except ValueError:
                raise SystemExit("--strength 需要 1..10 的整数")
            if not 1 <= st <= 10:
                raise SystemExit("--strength 超出 1..10")
        # ZvcLookAdjust: contrast, saturation, highlights, shadows, fade, strength10
        adj = bytes([c & 0xFF, sa & 0xFF, h & 0xFF, sh & 0xFF, fd & 0xFF, st])
        stride = int(manifest.get("adjust_stride", 6))
        writes.append((int(manifest.get("adjust_off", 0x20)) + p * stride, adj))
        writes.append((int(manifest.get("sharpness_off", 0x104)) + p, bytes([sharp & 0xFF])))
    elif strength is not None:
        try:
            st = int(strength)
        except ValueError:
            raise SystemExit("--strength 需要 1..10 的整数")
        if not 1 <= st <= 10:
            raise SystemExit("--strength 超出 1..10")
        stride = int(manifest.get("adjust_stride", 6))
        writes.append((int(manifest.get("adjust_off", 0x20)) + p * stride + 5, bytes([st])))
    return writes


def _name_slot(manifest: dict, slot: int, text: str) -> tuple[int, bytes]:
    """生成单个槽名的 (LvState 偏移, 32 B 定长)。UTF-8 字符边界截断到 31 B。"""
    stride = int(manifest.get("names_stride", 32))
    off = int(manifest.get("names_off", 0x2F4)) + slot * stride
    raw = bytearray()
    for ch in text:
        b = ch.encode("utf-8")
        if len(raw) + len(b) > stride - 1:
            break
        raw += b
    return off, bytes(raw).ljust(stride, b"\0")


def parse_names_from(manifest: dict) -> list[tuple[int, bytes]]:
    """`--names-from <bundle>`：从 ZVLOOK01 bundle 每项的 name 字段生成槽名。

    槽序与 load_looks 一致（bundle 第 i 项 → 槽 i+1，槽 0 恒「关闭」）。
    名字为空则跳过（面板回退「自定义」）；与 `--names` 同时给时后者后写覆盖。
    """
    args = sys.argv
    if "--names-from" not in args:
        return []
    i = args.index("--names-from")
    if i + 1 >= len(args):
        raise SystemExit("--names-from 需要 bundle 路径")
    path = Path(args[i + 1])
    data = path.read_bytes()
    if len(data) < 20 or data[:8] != b"ZVLOOK01":
        raise SystemExit(f"{path} 不是 ZVLOOK01 bundle")
    _, _ver, n, esz = struct.unpack("<8sIII", data[:20])
    if esz < 96 or len(data) < 20 + n * esz:
        raise SystemExit(f"{path} 条目大小/长度不合法")
    count = int(manifest.get("names_count", 19))
    if n > count - 1:
        raise SystemExit(f"bundle 含 {n} 项，超出槽上限 {count - 1}")
    writes: list[tuple[int, bytes]] = []
    for k in range(n):
        start = 20 + k * esz
        name = data[start + 32:start + 96].split(b"\0", 1)[0]
        text = name.decode("utf-8", "replace").strip()
        if text:
            writes.append(_name_slot(manifest, k + 1, text))
    return writes


def parse_ids_from(manifest: dict) -> list[tuple[int, bytes]]:
    """`--names-from <bundle>` 同源：从 ZVLOOK01 bundle 每项的 id 字段写稳定 look id。

    条目 +0..+32 为 32 B 定长 id（NUL 结尾），取其 CRC32 低 32 位写入
    LvState.look_id[槽]（槽 0 恒 0 = 关闭；bundle 第 i 项 → 槽 i+1）。
    只存不发：面板当前不回读该 id，留给 M10.4 ABI 定稿后的持久化。
    """
    args = sys.argv
    if "--names-from" not in args:
        return []
    i = args.index("--names-from")
    if i + 1 >= len(args):
        raise SystemExit("--names-from 需要 bundle 路径")
    path = Path(args[i + 1])
    data = path.read_bytes()
    if len(data) < 20 or data[:8] != b"ZVLOOK01":
        raise SystemExit(f"{path} 不是 ZVLOOK01 bundle")
    _, _ver, n, esz = struct.unpack("<8sIII", data[:20])
    if esz < 96 or len(data) < 20 + n * esz:
        raise SystemExit(f"{path} 条目大小/长度不合法")
    count = int(manifest.get("ids_count", 19))
    if n > count - 1:
        raise SystemExit(f"bundle 含 {n} 项，超出槽上限 {count - 1}")
    off = int(manifest.get("ids_off", 0x558))
    stride = int(manifest.get("ids_stride", 4))
    writes: list[tuple[int, bytes]] = []
    for k in range(n):
        start = 20 + k * esz
        raw = data[start:start + 32].split(b"\0", 1)[0]
        if not raw:
            continue
        val = binascii.crc32(raw) & 0xFFFFFFFF
        if val == 0:
            val = 1
        writes.append((off + (k + 1) * stride, val.to_bytes(4, "little")))
    return writes


def parse_names_writes(manifest: dict) -> list[tuple[int, bytes]]:
    """`--names "名字1,名字2,..."`：按序写槽 1..N 的槽名（槽 0 恒为「关闭」）。

    名字来自调用方（当前测试手工给；将来由 bundle 的 name 字段或 SD 导入名提供），
    运行期面板只读 g_lv.names[idx]，不在代码里写死。空项跳过（回退「自定义」），
    超过 31 B 的按 UTF-8 字符边界截断并补结尾 0。
    """
    args = sys.argv
    if "--names" not in args:
        return []
    i = args.index("--names")
    if i + 1 >= len(args):
        raise SystemExit("--names 需要逗号分隔的槽名")
    items = args[i + 1].split(",")
    count = int(manifest.get("names_count", 19))
    if len(items) > count - 1:
        raise SystemExit(f"--names 最多 {count - 1} 项（槽 1..{count - 1}）")
    writes: list[tuple[int, bytes]] = []
    for k, text in enumerate(items):
        text = text.strip()
        if text:
            writes.append(_name_slot(manifest, k + 1, text))
    return writes


def load_sites(manifest: dict) -> list[dict]:
    out = []
    for s in manifest["sites"]:
        orig = bytes.fromhex(s["original"])
        patch = bytes.fromhex(s["patch"])
        assert len(patch) == 8, f"{s['name']} patch must be 8 bytes"
        assert patch[:4] == bytes.fromhex("dff800f0"), f"{s['name']} bad ldr"
        out.append({"name": s["name"], "off": int(s["va"], 16),
                    "orig": orig, "stock8": orig[:8], "patch": patch})
    return out


def site_decls(sites: list[dict]) -> str:
    t = ""
    for i, s in enumerate(sites):
        t += "S%d=$((0x$B + 0x%X))\n" % (i, s["off"])
        t += "STOCK%d=%s\n" % (i, m5(s["stock8"]))
        t += "NEW%d=%s\n" % (i, m5(s["patch"]))
        t += "W%d=8\n" % i
        t += 'OCT%d="%s"\n' % (i, octets(s["patch"]))
    return t


BASE = r"""#!/bin/sh
exec >/tmp/lutv.log 2>&1
BB=/bin/busybox
md5of() { set -- $($BB md5sum "$1"); echo "$1"; }
memmd5() { set -- $($BB dd if=/proc/$P/mem bs=1 skip=$1 count=$2 2>/dev/null | $BB md5sum); echo "$1"; }

# 取「映射了 viewUnified2 的那个 im.elf」。整机上可能有第二个同名进程
# （无该库映射），不能按遍历顺序取最后一个。
P=
for p in /proc/[0-9]*; do
  n=$($BB cat $p/comm 2>/dev/null)
  [ "$n" = "im.elf" ] || continue
  $BB grep -q viewUnified2 $p/maps 2>/dev/null && P=${p#/proc/}
done
[ -n "$P" ] || { echo "ABORT no im.elf"; exit 1; }
B=
while read -r line; do
  case "$line" in
    *r-xp*viewUnified2*) [ -z "$B" ] && B=${line%%-*} ;;
  esac
done < /proc/$P/maps
[ -n "$B" ] || { echo "ABORT no vu2 base"; exit 1; }
[ "$B" = "16529000" ] || { echo "ABORT unexpected vu2 base 0x$B (blob linked for 0x16529000)"; exit 1; }
C=$((0x$B + @cave_off_hex@))
"""


def deploy_script(sites: list[dict], md5: str, length: int, cave_off: int,
                  activate: bool, force: bool = False,
                  num_slots: int | None = None, ns_off: int = 0x18,
                  state_writes: list[tuple[int, bytes]] | None = None) -> str:
    n = len(sites)
    zero_len = zero_span(length)
    t = subst(BASE, {"cave_off_hex": f"{cave_off:#x}"})
    t += site_decls(sites)
    t += 'echo "pid=$P vu2=0x$B cave=0x$(printf %x $C)"\n'
    t += "".join("S%d_ADDR=0x$(printf %%x $S%d)\n" % (i, i) for i in range(n))
    t += 'echo "sites: ' + " ".join("$S%d_ADDR" % i for i in range(n)) + '"\n'
    t += "ZERO_MD5=%s\nBLOB_MD5=%s\nBLOB_LEN=%d\nZERO_LEN=%d\nACT_MD5=%s\n" % (
        m5(bytes(zero_len)), md5, length, zero_len, m5(b"\x01\x00\x00\x00"))
    t += "pre_zero=$(memmd5 $C $ZERO_LEN)\n"
    for i in range(n):
        t += "pre%d=$(memmd5 $S%d $W%d)\n" % (i, i, i)
    t += 'echo "pre zero=$pre_zero ' + " ".join("s%d=$pre%d" % (i, i) for i in range(n)) + '"\n'

    t += '[ "$(md5of /tmp/lutv.bin)" = "$BLOB_MD5" ] || { echo "ABORT blob md5"; exit 1; }\n'
    if force:
        t += 'echo "force: skip zero/site prechecks"\n'
    else:
        t += '[ "$pre_zero" = "$ZERO_MD5" ] || { echo "ABORT cave not zero"; exit 1; }\n'
        for i in range(n):
            t += ('case "$pre%d" in "$STOCK%d"|"$NEW%d") ;; '
                  '*) echo "ABORT site%d unexpected"; exit 1 ;; esac\n') % (i, i, i, i)

    for i in range(n):
        t += ("$BB dd if=/proc/$P/mem bs=1 skip=$S%d count=$W%d "
              "of=/tmp/lutv_s%d.bak 2>/dev/null\n") % (i, i, i)
    t += ("$BB dd if=/proc/$P/mem bs=1 skip=$C count=$ZERO_LEN "
          "of=/tmp/lutv_cave.bak 2>/dev/null\n")
    t += 'echo "backup cave=$(md5of /tmp/lutv_cave.bak)"\n'

    t += r"""kill -STOP $P
i=0; bad=0
while [ $i -lt 20 ]; do
  bad=0
  for f in /proc/$P/task/*/status; do
    $BB grep -q '^State:[[:space:]]*T' $f || bad=1
  done
  [ $bad -eq 0 ] && break
  $BB sleep 1
  i=$((i + 1))
done
echo "frozen ticks=$i bad=$bad"
if [ $bad -ne 0 ]; then
  kill -CONT $P
  echo "ABORT not fully stopped"
  exit 1
fi
"""
    t += "$BB dd if=/tmp/lutv.bin of=/proc/$P/mem bs=1 seek=$C 2>/tmp/lutv_dd_blob.err\n"
    for i in range(n):
        t += 'printf "$OCT%d" > /tmp/lutv_s%d.new\n' % (i, i)
        t += ('[ "$(md5of /tmp/lutv_s%d.new)" = "$NEW%d" ] || '
              '{ echo "ABORT site%d bytes"; kill -CONT $P; exit 1; }\n') % (i, i, i)
        t += ("$BB dd if=/tmp/lutv_s%d.new of=/proc/$P/mem bs=1 seek=$S%d "
              "2>/tmp/lutv_dd%d.err\n") % (i, i, i)

    t += "post_blob=$(memmd5 $C $BLOB_LEN)\n"
    for i in range(n):
        t += "post%d=$(memmd5 $S%d $W%d)\n" % (i, i, i)
    t += 'echo "post blob=$post_blob ' + " ".join("s%d=$post%d" % (i, i) for i in range(n)) + '"\n'
    t += ("$BB cat /tmp/lutv_dd_blob.err "
          + " ".join("/tmp/lutv_dd%d.err" % i for i in range(n)) + " 2>/dev/null\n")

    cond = '[ "$post_blob" = "$BLOB_MD5" ]'
    for i in range(n):
        cond += ' && [ "$post%d" = "$NEW%d" ]' % (i, i)
    t += "if %s; then\n" % cond
    if activate:
        t += r"""  printf '\001\000\000\000' > /tmp/lutv_active.bin
  $BB dd if=/tmp/lutv_active.bin of=/proc/$P/mem bs=1 seek=$((C + 8)) 2>/dev/null
  echo "active md5=$(memmd5 $((C + 8)) 4) expect=$ACT_MD5"
"""
    if num_slots is not None:
        ns_bytes = int(num_slots).to_bytes(4, "little")
        t += '  printf "%s" > /tmp/lutv_ns.bin\n' % octets(ns_bytes)
        t += ('  $BB dd if=/tmp/lutv_ns.bin of=/proc/$P/mem bs=1 seek=$((C + %d)) '
              '2>/dev/null\n') % ns_off
        t += ('  echo "num_slots md5=$(memmd5 $((C + %d)) 4) expect=%s"\n'
              % (ns_off, m5(ns_bytes)))
    t += state_block(state_writes or [])
    t += '  echo "INJECT_OK"\nelse\n  echo "MISMATCH -> restore"\n'
    for i in range(n):
        t += "  $BB dd if=/tmp/lutv_s%d.bak of=/proc/$P/mem bs=1 seek=$S%d 2>/dev/null\n" % (i, i)
    t += "  $BB dd if=/tmp/lutv_cave.bak of=/proc/$P/mem bs=1 seek=$C 2>/dev/null\n"
    t += '  echo "restored blob=$(memmd5 $C $BLOB_LEN)"\n'
    t += "fi\n"
    t += r"""
k=0
while [ $k -lt 5 ]; do
  kill -CONT $P
  $BB sleep 1
  st=$($BB grep '^State' /proc/$P/status)
  echo "cont try=$k state=$st"
  case "$st" in
    *T*) k=$((k + 1)) ;;
    *) break ;;
  esac
done
[ $k -ge 5 ] && echo "WARN still stopped after 5 CONT"
echo "== lutv install end"
"""
    return t


def activate_script(blob: bytes, cave_off: int, value: int,
                    num_slots: int | None = None, ns_off: int = 0x18,
                    state_size: int = 0x100,
                    state_writes: list[tuple[int, bytes]] | None = None) -> str:
    """只切换 g_lv.active（cave+8），不动 blob/site；先确认代码区已在位。

    状态区（前 state_size 字节）会被 active/num_slots 改写，故只校验其后的代码区。
    --looks N 同时把已加载 look 数写进 g_lv.num_slots（cave + ns_off）。"""
    ns_block = ""
    if num_slots is not None:
        ns_bytes = int(num_slots).to_bytes(4, "little")
        ns_block = (
            'printf "%s" > /tmp/lutv_ns.bin\n' % octets(ns_bytes)
            + '$BB dd if=/tmp/lutv_ns.bin of=/proc/$P/mem bs=1 seek=$((C + %d)) '
              '2>/dev/null\n' % ns_off
            + 'echo "num_slots md5=$(memmd5 $((C + %d)) 4) expect=%s"\n'
              % (ns_off, m5(ns_bytes)))
    code_len = len(blob) - state_size
    return subst(r"""#!/bin/sh
exec >/tmp/lutv.log 2>&1
BB=/bin/busybox
CODE_MD5=@code_md5@
ACT=@act@
ACT_MD5=@act_md5@

md5of() { set -- $($BB md5sum "$1"); echo "$1"; }
memmd5() { set -- $($BB dd if=/proc/$P/mem bs=1 skip=$1 count=$2 2>/dev/null | $BB md5sum); echo "$1"; }

# 取「映射了 viewUnified2 的那个 im.elf」。整机上可能有第二个同名进程
# （无该库映射），不能按遍历顺序取最后一个。
P=
for p in /proc/[0-9]*; do
  n=$($BB cat $p/comm 2>/dev/null)
  [ "$n" = "im.elf" ] || continue
  $BB grep -q viewUnified2 $p/maps 2>/dev/null && P=${p#/proc/}
done
[ -n "$P" ] || { echo "ABORT no im.elf"; exit 1; }
B=
while read -r line; do
  case "$line" in
    *r-xp*viewUnified2*) [ -z "$B" ] && B=${line%%-*} ;;
  esac
done < /proc/$P/maps
[ "$B" = "16529000" ] || { echo "ABORT base 0x$B"; exit 1; }
C=$((0x$B + @cave_off_hex@))
A=$((C + 8))
echo "pid=$P cave=0x$(printf %x $C) active=0x$(printf %x $A)"
cur=$(memmd5 $((C + @state_size@)) @code_len@)
echo "code md5=$cur"
[ "$cur" = "$CODE_MD5" ] || { echo "ABORT code not in cave"; exit 1; }

if [ "$ACT" = "1" ]; then printf '\001\000\000\000' > /tmp/lutv_act.bin; else printf '\000\000\000\000' > /tmp/lutv_act.bin; fi
kill -STOP $P
$BB dd if=/tmp/lutv_act.bin of=/proc/$P/mem bs=1 seek=$A 2>/dev/null
echo "active md5=$(memmd5 $A 4) expect=$ACT_MD5"
@ns_block@@state_block@kill -CONT $P
echo "== lutv activate end"
""", {"code_md5": m5(blob[state_size:]), "cave_off_hex": f"{cave_off:#x}",
      "act": value, "code_len": code_len, "state_size": state_size,
      "ns_block": ns_block,
      "state_block": state_block(state_writes or []),
      "act_md5": m5(b"\x01\x00\x00\x00" if value else b"\x00" * 4)})


def check_script(sites: list[dict], cave_off: int, length: int) -> str:
    """只读核对：pid / 基址 / cave (blob+512，上限 8632) 全零 / 各站点原厂或补丁。"""
    n = len(sites)
    zero_len = zero_span(length)
    t = subst(BASE, {"cave_off_hex": f"{cave_off:#x}"})
    t += "".join("S%d=$((0x$B + 0x%X))\nSTOCK%d=%s\nNEW%d=%s\n" % (
        i, s["off"], i, m5(s["stock8"]), i, m5(s["patch"])) for i, s in enumerate(sites))
    t += 'echo "cave=0x$(printf %x $C)"\n'
    t += "".join('echo "site%d=0x$(printf %%x $S%d)"\n' % (i, i) for i in range(n))
    t += "z=$(memmd5 $C %d)\nZERO_MD5=%s\n" % (zero_len, m5(bytes(zero_len)))
    t += 'echo "cave_zero=$z expect=$ZERO_MD5"\n'
    t += 'case "$z" in "$ZERO_MD5") echo "CAVE_ZERO_OK" ;; *) echo "CAVE_NOT_ZERO" ;; esac\n'
    for i in range(n):
        t += "s%d=$(memmd5 $S%d 8)\necho \"site%d8=$s%d stock=$STOCK%d new=$NEW%d\"\n" % (
            i, i, i, i, i, i)
        t += ('case "$s%d" in "$STOCK%d") echo "SITE%d_STOCK_OK" ;; '
              '"$NEW%d") echo "SITE%d_PATCHED" ;; *) echo "SITE%d_UNKNOWN" ;; esac\n') % (
                  i, i, i, i, i, i)
    t += '[ -f /tmp/lutv.bin ] && echo "tmp blob md5=$(md5of /tmp/lutv.bin)"\n'
    t += 'echo "== lutv check end"\n'
    return t


def undo_script(sites: list[dict], cave_off: int, length: int) -> str:
    n = len(sites)
    zero_len = zero_span(length)
    t = subst(BASE, {"cave_off_hex": f"{cave_off:#x}"})
    t += "".join("S%d=$((0x$B + 0x%X))\nSTOCK%d=%s\nOCT%d=\"%s\"\n" % (
        i, s["off"], i, m5(s["stock8"]), i, octets(s["orig"]))
        for i, s in enumerate(sites))
    t += 'echo "cave=0x$(printf %x $C)"\n'
    t += "".join('printf "$OCT%d" > /tmp/lutv_s%d.stock\n' % (i, i) for i in range(n))
    t += "kill -STOP $P\n"
    for i, s in enumerate(sites):
        t += ("$BB dd if=/tmp/lutv_s%d.stock of=/proc/$P/mem bs=1 seek=$S%d "
              "2>/dev/null\n") % (i, i)
        _ = s
    t += ("$BB dd if=/dev/zero of=/proc/$P/mem bs=1 seek=$C count=%d 2>/dev/null\n"
          % zero_len)
    for i in range(n):
        t += 'echo "site%d8=$(memmd5 $S%d 8) expect=$STOCK%d"\n' % (i, i, i)
    t += 'z=$(memmd5 $C %d)\nZERO_MD5=%s\n' % (zero_len, m5(bytes(zero_len)))
    t += 'echo "cave_zero=$z expect=$ZERO_MD5"\n'
    t += 'case "$z" in\n  "$ZERO_MD5") echo "CAVE_ZERO_OK" ;;\n  *) echo "WARN cave not zero" ;;\nesac\n'
    t += "kill -CONT $P\n"
    t += 'echo "== lutv undo end"\n'
    return t


def main() -> int:
    undo = "--undo" in sys.argv
    check = "--check" in sys.argv
    toggle = "--activate" in sys.argv or "--deactivate" in sys.argv
    activate = "--no-activate" not in sys.argv
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    blob = BLOB.read_bytes()
    md5 = m5(blob)
    assert md5 == manifest["blob_md5"], "blob 与 manifest 不一致，请先重跑 build.py"
    cave_off = int(manifest["cave_off"], 16)
    sites = load_sites(manifest)
    syms = manifest["symbols"]
    for s in sites:
        tramp = int(syms[{"action": "lv_tramp_action", "exit": "lv_tramp_exit",
                          "cursor": "lv_tramp_cursor", "render": "lv_tramp_render",
                          "setvis": "lv_tramp_setvis",
                          "scroll": "lv_tramp_scroll"}[s["name"]]], 16)
        assert s["patch"] == bytes.fromhex("dff800f0") + (tramp | 1).to_bytes(4, "little")

    if check:
        script = check_script(sites, cave_off, len(blob))
    elif undo:
        script = undo_script(sites, cave_off, len(blob))
    else:
        looks = None
        if "--looks" in sys.argv:
            i = sys.argv.index("--looks")
            try:
                looks = int(sys.argv[i + 1])
            except (IndexError, ValueError):
                raise SystemExit("--looks 需要 0..18 的整数")
            if not 0 <= looks <= 18:
                raise SystemExit("--looks 超出 0..18")
        ns_off = int(manifest.get("num_slots_off", 0x18))
        ns_default = int(manifest.get("num_slots_default", 19))
        num_slots = None if looks is None else min(looks + 1, ns_default)
        if num_slots is not None:
            print("num_slots = %d（已加载 look 数 %d + 关闭槽）" % (num_slots, looks))
        state_writes = (parse_names_from(manifest) + parse_ids_from(manifest)
                        + parse_state_writes(manifest) + parse_names_writes(manifest))
        for off, data in state_writes:
            print("state[0x%X] = %s" % (off, data.hex()))
        if toggle:
            # 代码区从 .lv_data 结束处开始：g_lv 之后还有 g_child_orig 等快照，
            # 运行期 patch_names 会改写它们，因此只能用 data_size 而非 state_size。
            data_size = int(manifest.get("data_size", manifest["state_size"]))
            script = activate_script(blob, cave_off,
                                     1 if "--activate" in sys.argv else 0,
                                     num_slots, ns_off, data_size, state_writes)
        else:
            script = deploy_script(sites, md5, len(blob), cave_off, activate,
                                   "--force" in sys.argv, num_slots, ns_off,
                                   state_writes)
    local_sh = BUILD / "lutv_install.sh"
    local_sh.write_text(script, encoding="utf-8", newline="\n")

    if not (undo or check or toggle):
        print("push blob:", cam_push(REMOTE_BLOB, BLOB))
    print("push script:", cam_push(REMOTE_SH, local_sh))
    print(cam_run("sh " + REMOTE_SH))
    # 所有模式都写 lutv.log；只回显本次日志，避免把上一次的内容误读成本次结果。
    print(cam_run("/bin/busybox cat /tmp/lutv.log 2>/dev/null"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
