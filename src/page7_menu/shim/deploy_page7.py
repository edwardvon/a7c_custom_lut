"""Plan / apply / undo the page7 M1a shard payload on an A7C (L3, RAM only).

Nothing is contacted unless --apply or --undo is given; --dry-run (and the
default) only prints the exact write list with before/after/rollback md5s.
--emit re-renders the checked-in service-mode copy page7_apply.sh.

Usage: python deploy_page7.py --dry-run
       python deploy_page7.py --emit
       python deploy_page7.py --apply
       python deploy_page7.py --undo
Environment: CAM_IP (default 192.168.1.88), CAM.py via a7c_wifi_agent/cam.py.

The payload is five shards (regions/<name>.bin, fixed VAs inside viewUnified2's
first segment).  Every shard writes only its own hole; before writing, the hole
must be either all zero (stock / style_menu retired) or exactly this build, and
rollback zeroes the whole hole again.  The apply script also writes the 20-byte
P7Cfg block in rd with the same five pointers zvc_boot uses, so a pure-RAM
deployment exercises the real two-row behaviour without boot injection.
"""
import hashlib
import json
import os
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WORKSPACE = HERE.parents[3]
CAM = WORKSPACE / "a7c_wifi_agent" / "cam.py"
IP = os.environ.get("CAM_IP", "192.168.1.88")

M = json.loads((HERE / "shim_manifest.json").read_text(encoding="utf-8"))
BASE_VA = int(M["base_va"])

HOOK_VA = int(M["site"]["hook_va"])
HOOK_OFF = int(M["site"]["hook_file_off"])
HOOK_LEN = int(M["site"]["hook_len"])
WINDOW = bytes.fromhex(M["site"]["window_hex"])
PATCH = bytes.fromhex(M["hook_patch_hex"])
RESUME1 = int(M["site"]["resume1_va"])
RESUME2 = int(M["site"]["resume2_va"])

RECTS = [(int(r["va"]), int(r["file_off"]), int(r["len"]),
          bytes.fromhex(r["orig_hex"]), bytes.fromhex(r["write_hex"]))
         for r in M["rect_slots"]]

H2 = M["hook2"]
HOOK2_VA = int(H2["hook_va"])
HOOK2_OFF = int(H2["file_off"])
HOOK2_LEN = int(H2["len"])
WINDOW2 = bytes.fromhex(H2["window_hex"])
PATCH2 = bytes.fromhex(H2["patch_hex"])
ROW_RESUME = int(H2["resume_va"])

H3 = M["hook3"]
HOOK3_VA = int(H3["hook_va"])
HOOK3_LEN = int(H3["len"])
WINDOW3 = bytes.fromhex(H3["orig_hex"])
PATCH3 = bytes.fromhex(H3["patch_hex"])
SETTEXT_RESUME = int(H3["resume_va"])
SETTEXT_DIRECT = int(H3["direct_va"])

H4 = M["hook4"]
CC_VA = int(H4["hook_va"])
CC_OFF = int(H4["file_off"])
CC_LEN = int(H4["len"])
WINDOW4 = bytes.fromhex(H4["orig_hex"])
PATCH4 = bytes.fromhex(H4["patch_hex"])
CC_RESUME = int(H4["resume_va"])
CC_SKIP_RESUME = int(H4["skip_resume_va"])

H5 = M["hook5"]
ENTER_VA = int(H5["hook_va"])
ENTER_OFF = int(H5["file_off"])
ENTER_LEN = int(H5["len"])
WINDOW5 = bytes.fromhex(H5["orig_hex"])
PATCH5 = bytes.fromhex(H5["patch_hex"])
ENTER_RESUME = int(H5["resume_va"])

# hook6：分类页 OK 派发（PAS_MenuListCategorizedItem::openLevel2Popup）。
# 2026-12-12 实测更正：行按 OK 走哪条路取决于该行 props——克隆「创意风格」的
# 行由原厂直接打开 view 0x20，hook5/hook6 都不经过（日志无 N/M）；「LUT刷新」
# 这种值行才走 hook5(enter) 开二级弹层。hook6 目前仍无实际触发记录，保留待查。
H6 = M["hook6"]
CAT_VA = int(H6["hook_va"])
CAT_OFF = int(H6["file_off"])
CAT_LEN = int(H6["len"])
WINDOW6 = bytes.fromhex(H6["orig_hex"])
PATCH6 = bytes.fromhex(H6["patch_hex"])
CAT_RESUME = int(H6["resume_va"])


def md5(b):
    return hashlib.md5(b).hexdigest()


def zero(n):
    return bytes(n)


def hexdump(tag, data):
    print("%s (%d B, md5 %s)" % (tag, len(data), md5(data)))
    for i in range(0, len(data), 32):
        chunk = data[i:i + 32]
        print("    %04x  %s" % (i, " ".join("%02x" % b for b in chunk)))


# 逐片读取 payload 并按 manifest 校验；同时预先算好「整洞全零」与「整洞是本版本」
# 两个 md5，脚本只做 memmd5 比对就能区分 stock / ours / 被别的载荷占用。
REGIONS = []
for _r in M["regions"]:
    _name = _r["name"]
    _data = (HERE / _r["file"]).read_bytes()
    assert len(_data) == int(_r["len"]), "%s: %d != %d" % (_name, len(_data), _r["len"])
    assert md5(_data) == _r["md5"], "%s: regions/%s.bin does not match manifest" % (
        _name, _name)
    _hole = int(_r["hole_len"])
    assert _hole >= len(_data), "%s: image is larger than its hole" % _name
    REGIONS.append({
        "name": _name, "va": int(_r["va"]), "file_off": int(_r["file_off"]),
        "hole": _hole, "len": len(_data), "src": _r["md5"],
        "kind": _r["kind"], "data": _data,
        "applied": md5(_data + zero(_hole - len(_data))),
        "zero": md5(zero(_hole)),
    })

# zvc_boot 注入时会把 P7Cfg 的运行期字段写进 rd（magic 编译期已写死），
# 所以 boot 装过的 rd 既不是「整洞全零」也不是 shard md5。这里预先算出 boot
# 版本的整洞 md5，让脚本也能识别该状态。deploy 现在也填同一份 g_cfg，这样不
# 经 boot 的纯内存部署（L3）也能验证两行行为；字段值必须与
# src/zvc_boot/build_boot.py 完全一致。面板 manifest 缺失时只写分片、不填。
# 注意 g_cfg 是 {magic; fn_open_view; panel_lv_va; fn_patch_rows;
# panel_armed_off; fn_reload}，boot 只写 magic 之后的 20 B，magic 必须原样保留。
# panel_lv_va + panel_armed_off 就是面板的 armed 字：行按 OK 时 payload 调
# p7_open_panel() 先置 1、再 openView(0x20,0)；面板 lv_on_exit() 清 0，
# 面板据此决定是否接管 view 0x20。
VM_PATH = HERE.parents[1] / "lut_view_v2" / "build" / "lut_view_v2_manifest.json"
CFG_VA = int(M["symbols"]["g_cfg"]) + 4
CFG = None
_cfg_off = CFG_VA - BASE_VA
for _r in REGIONS:
    _r["alt"] = _r["applied"]
    if _r["name"] != "rd" or not VM_PATH.exists():
        continue
    _vm = json.loads(VM_PATH.read_text(encoding="utf-8"))
    _lv = BASE_VA + int(_vm["cave_off"], 16)
    _cfg = struct.pack(
        "<5I",
        (0x063DA000 + 0x140DDC) | 1,                    # fn_open_view（p7_open_panel 调用）
        _lv,                                            # panel LvState
        int(_vm["symbols"]["lv_patch_rows"], 16),       # fn_patch_rows（保留未用）
        _vm["armed_off"],                               # panel_armed_off（点击时武装）
        int(_vm["symbols"]["lv_reload_bundle"], 16))    # fn_reload
    _at = _cfg_off - _r["file_off"]
    assert 0 <= _at <= _r["len"] - len(_cfg), "g_cfg outside the rd image"
    CFG = _cfg
    _data = _r["data"][:_at] + _cfg + _r["data"][_at + len(_cfg):]
    _r["alt"] = md5(_data + zero(_r["hole"] - _r["len"]))

assert len(REGIONS) == 5, "expected five shards"
assert len(WINDOW) == HOOK_LEN == 16
assert len(WINDOW2) == HOOK2_LEN == 12
assert len(WINDOW3) == len(PATCH3) == HOOK3_LEN == 8
assert len(WINDOW4) == len(PATCH4) == CC_LEN == 4
assert len(WINDOW5) == len(PATCH5) == ENTER_LEN == 4
assert len(WINDOW6) == len(PATCH6) == CAT_LEN == 4
assert all(len(o) == ln and len(w) == ln for _, _, ln, o, w in RECTS)
assert M["total_len"] == sum(r["len"] for r in REGIONS)

# 目标机上的分片表：name va hole len src_md5 applied_md5 zero_md5 boot_md5，
# 全部十进制；boot_md5 只在 rd 上与 applied_md5 不同（zvc_boot 会填 g_cfg）。
TABLE = "".join("%s %d %d %d %s %s %s %s\n" %
                (r["name"], r["va"], r["hole"], r["len"],
                 r["src"], r["applied"], r["zero"], r["alt"]) for r in REGIONS)
TABLE_MD5 = md5(TABLE.encode("utf-8"))

VALS = {
    "hook_va": "0x%x" % HOOK_VA, "hook_len": HOOK_LEN,
    "hook2_va": "0x%x" % HOOK2_VA, "hook2_len": HOOK2_LEN,
    "hook3_va": "0x%x" % HOOK3_VA, "hook3_len": HOOK3_LEN,
    "hook4_va": "0x%x" % CC_VA, "hook4_len": CC_LEN,
    "hook5_va": "0x%x" % ENTER_VA, "hook5_len": ENTER_LEN,
    "hook6_va": "0x%x" % CAT_VA, "hook6_len": CAT_LEN,
    "resume1": "0x%x" % RESUME1, "resume2": "0x%x" % RESUME2,
    "rect1": "0x%x" % RECTS[0][0], "rect2": "0x%x" % RECTS[1][0],
    "rect_len": RECTS[0][2],
    "table": TABLE, "table_md5": TABLE_MD5, "nreg": len(REGIONS),
    "hook_orig": md5(WINDOW), "hook_new": md5(PATCH),
    "hook2_orig": md5(WINDOW2), "hook2_new": md5(PATCH2),
    "hook3_orig": md5(WINDOW3), "hook3_new": md5(PATCH3),
    "hook4_orig": md5(WINDOW4), "hook4_new": md5(PATCH4),
    "hook5_orig": md5(WINDOW5), "hook5_new": md5(PATCH5),
    "hook6_orig": md5(WINDOW6), "hook6_new": md5(PATCH6),
    "rect_md5": md5(RECTS[0][4]), "zero8": md5(zero(RECTS[0][2])),
    "cfg_va": CFG_VA, "cfg_len": len(CFG) if CFG else 0,
    "cfg_md5": md5(CFG) if CFG else "",
    "cfg_oct": "".join("\\%03o" % b for b in CFG) if CFG else "",
}

assert "%" not in TABLE, "shard table must not contain %"
assert "P7EOF" not in TABLE, "shard table must not contain the heredoc tag"


def dry_run():
    print("page7 M1a dry-run: NO camera contact, no write\n")
    print("base_va  %#x  total %d B in %d shards" %
          (BASE_VA, M["total_len"], len(REGIONS)))
    print("hook_va  %#x  resume1 %#x  resume2 %#x  add1=%#x add2=%#x" %
          (HOOK_VA, RESUME1, RESUME2,
           int(M["site"]["add1"]), int(M["site"]["add2"])))
    print("rw_page  %#x (%d B, the only mprotect target)" %
          (int(M["rw_page"]["va"]), int(M["rw_page"]["len"])))
    print()
    for i, r in enumerate(REGIONS, 1):
        print("[%d] shard %-4s va=%#x file+%#x hole=%d write=%d kind=%s" %
              (i, r["name"], r["va"], r["file_off"], r["hole"], r["len"],
               r["kind"]))
        print("    before zero  md5=%s" % r["zero"])
        print("    after  page7 md5=%s  (%s)" %
              (r["applied"], "regions/%s.bin" % r["name"]))
        if r["alt"] != r["applied"]:
            print("    after  boot md5=%s  (g_cfg filled by zvc_boot / deploy)" % r["alt"])
        print("    undo   zero  md5=%s" % r["zero"])
    if CFG:
        print("[6] P7Cfg %d B @ %#x (open_view/LvState/patch_rows/armed/reload)" %
              (len(CFG), CFG_VA))
        hexdump("    after ", CFG)
        print("    undo  (covered by the rd hole zero-fill)")
    print()
    for i, (va, off, ln, orig, write) in enumerate(RECTS, 7):
        print("[%d] rect slot %#x" % (i, va))
        print("    va=%#x file+%#x len=%d" % (va, off, ln))
        hexdump("    before", orig)
        hexdump("    after ", write)
        hexdump("    undo  ", orig)
    print()
    print("[9] setText hook %#x (tail-call setTextDirect %#x, before set_root)"
          % (HOOK3_VA, SETTEXT_DIRECT))
    print("    len=%d resume=%#x" % (HOOK3_LEN, SETTEXT_RESUME))
    hexdump("    before", WINDOW3)
    hexdump("    after ", PATCH3)
    hexdump("    undo  ", WINDOW3)
    print()
    print("[10] row-draw hook %#x (post-setValue text, before set_root)" % HOOK2_VA)
    print("    file+%#x len=%d post=%#x" %
          (HOOK2_OFF, HOOK2_LEN, int(H2["post_va"])))
    hexdump("    before", WINDOW2)
    hexdump("    after ", PATCH2)
    hexdump("    undo  ", WINDOW2)
    print()
    print("[11] CautionConfig delayed-commit hook %#x (before set_root)" % CC_VA)
    print("    file+%#x len=%d resume=%#x skip=%#x" %
          (CC_OFF, CC_LEN, CC_RESUME, CC_SKIP_RESUME))
    hexdump("    before", WINDOW4)
    hexdump("    after ", PATCH4)
    hexdump("    undo  ", WINDOW4)
    print()
    print("[12] enter (OK) hook %#x (before set_root)" % ENTER_VA)
    print("    file+%#x len=%d resume=%#x" %
          (ENTER_OFF, ENTER_LEN, ENTER_RESUME))
    hexdump("    before", WINDOW5)
    hexdump("    after ", PATCH5)
    hexdump("    undo  ", WINDOW5)
    print()
    print("[13] categorized popup (OK) hook %#x (before set_root)" % CAT_VA)
    print("    file+%#x len=%d resume=%#x" % (CAT_OFF, CAT_LEN, CAT_RESUME))
    hexdump("    before", WINDOW6)
    hexdump("    after ", PATCH6)
    hexdump("    undo  ", WINDOW6)
    print()
    print("[14] set_root hook %#x (written last, activates the payload)" % HOOK_VA)
    print("    file+%#x len=%d" % (HOOK_OFF, HOOK_LEN))
    hexdump("    before", WINDOW)
    hexdump("    after ", PATCH)
    hexdump("    undo  ", WINDOW)
    print()
    print("write order: ra -> rb -> rc -> rbig -> rd -> g_cfg -> rect1 -> rect2 ->")
    print("             setText -> row -> cc -> enter -> cat -> set_root")
    print("rollback restores all six hook windows, zeroes both rect slots and")
    print("zeroes every shard hole (ra..rd, %d B written of %d B of holes)." %
          (M["total_len"], sum(r["hole"] for r in REGIONS)))
    apply_text()
    undo_text()
    print("script templates render OK (apply=%d B, undo=%d B)" %
          (len(apply_text()), len(undo_text())))
    copy = HERE / "page7_apply.sh"
    if copy.exists():
        same = copy.read_bytes() == apply_text().encode("utf-8")
        print("page7_apply.sh %s" % ("in sync" if same else "STALE -> run --emit"))
    else:
        print("page7_apply.sh missing -> run --emit")
    print("DRY_RUN_OK")


def cam(*args):
    out = subprocess.run([sys.executable, str(CAM)] + list(args),
                         capture_output=True, text=True, encoding="utf-8",
                         errors="replace")
    if out.returncode != 0:
        raise SystemExit("cam failed: %s%s" % (out.stdout, out.stderr))
    return out.stdout


def cam_run(cmd, timeout="120"):
    return cam("run", cmd, "--ip", IP, "--timeout", timeout)


def cam_push(remote, local):
    return cam("push", remote, "--file", str(local), "--ip", IP)


def write_local(name, data):
    stage = HERE / "build" / "staging"
    stage.mkdir(parents=True, exist_ok=True)
    p = stage / name
    p.write_bytes(data)
    return p


APPLY = r"""#!/bin/sh
# page7 M1a shard deployment (rendered by deploy_page7.py; do not edit).
exec >/tmp/page7_apply.log 2>&1
BB=/bin/busybox
P=$(pidof im.elf)
HOOK=$((%(hook_va)s))
HOOK_LEN=%(hook_len)d
HOOK2=$((%(hook2_va)s))
HOOK2_LEN=%(hook2_len)d
SETTEXT=$((%(hook3_va)s))
SETTEXT_LEN=%(hook3_len)d
CC=$((%(hook4_va)s))
CC_LEN=%(hook4_len)d
ENTER=$((%(hook5_va)s))
ENTER_LEN=%(hook5_len)d
CAT=$((%(hook6_va)s))
CAT_LEN=%(hook6_len)d
RESUME1=$((%(resume1)s))
RESUME2=$((%(resume2)s))
RECT1=$((%(rect1)s))
RECT2=$((%(rect2)s))
RECT_LEN=%(rect_len)d
REGIONS=/tmp/page7_regions.txt
NREG=%(nreg)d
HOOK_ORIG_MD5=%(hook_orig)s
HOOK_NEW_MD5=%(hook_new)s
HOOK2_ORIG_MD5=%(hook2_orig)s
HOOK2_NEW_MD5=%(hook2_new)s
SETTEXT_ORIG_MD5=%(hook3_orig)s
SETTEXT_NEW_MD5=%(hook3_new)s
CC_ORIG_MD5=%(hook4_orig)s
CC_NEW_MD5=%(hook4_new)s
ENTER_ORIG_MD5=%(hook5_orig)s
ENTER_NEW_MD5=%(hook5_new)s
CAT_ORIG_MD5=%(hook6_orig)s
CAT_NEW_MD5=%(hook6_new)s
RECT_MD5=%(rect_md5)s
ZERO8_MD5=%(zero8)s

md5of() { set -- $($BB md5sum "$1"); echo "$1"; }
memmd5() { set -- $($BB dd if=/proc/$P/mem bs=1 skip=$1 count=$2 2>/dev/null | $BB md5sum); echo "$1"; }
abort() { echo "ABORT $1"; kill -CONT $P 2>/dev/null; exit 1; }

[ "$($BB cat /proc/$P/comm 2>/dev/null)" = "im.elf" ] || abort "pid $P not im.elf"
$BB grep -q '^16529000-.* r-xp .*viewUnified2' /proc/$P/maps || abort "viewUnified2 text mapping changed"

$BB cat >$REGIONS <<'P7EOF'
%(table)sP7EOF
[ "$(md5of $REGIONS)" = "%(table_md5)s" ] || abort "pushed region table md5"
while read -r name va hole len src ours zero alt; do
  [ "$(md5of /tmp/page7_$name.bin)" = "$src" ] || abort "pushed region $name md5"
done <$REGIONS
[ "$(md5of /tmp/page7_hook.bin)" = "%(hook_new)s" ] || abort "pushed hook patch md5"
[ "$(md5of /tmp/page7_hook2.bin)" = "%(hook2_new)s" ] || abort "pushed hook2 patch md5"
[ "$(md5of /tmp/page7_settext.bin)" = "%(hook3_new)s" ] || abort "pushed settext patch md5"
[ "$(md5of /tmp/page7_hook4.bin)" = "%(hook4_new)s" ] || abort "pushed hook4 patch md5"
[ "$(md5of /tmp/page7_enter.bin)" = "%(hook5_new)s" ] || abort "pushed enter patch md5"
[ "$(md5of /tmp/page7_cat.bin)" = "%(hook6_new)s" ] || abort "pushed cat patch md5"
[ "$(md5of /tmp/page7_rect.bin)" = "%(rect_md5)s" ] || abort "pushed rect patch md5"

cur=$(memmd5 $HOOK $HOOK_LEN)
cur2=$(memmd5 $HOOK2 $HOOK2_LEN)
cur3=$(memmd5 $SETTEXT $SETTEXT_LEN)
cur4=$(memmd5 $CC $CC_LEN)
cur5=$(memmd5 $ENTER $ENTER_LEN)
cur6=$(memmd5 $CAT $CAT_LEN)
echo "hook=$cur hook2=$cur2 settext=$cur3 cc=$cur4 enter=$cur5 cat=$cur6"
applied=0; stale=0
while read -r name va hole len src ours zero alt; do
  rcur=$(memmd5 $va $hole)
  echo "region $name va=$va hole=$hole md5=$rcur"
  if [ "$rcur" = "$ours" ] || [ "$rcur" = "$alt" ]; then applied=$((applied + 1)); continue; fi
  [ "$rcur" = "$zero" ] || abort "region $name is neither zero nor page7"
  stale=$((stale + 1))
done <$REGIONS
echo "region applied=$applied stale=$stale of $NREG"

if [ "$cur" = "$HOOK_NEW_MD5" ] && [ "$cur2" = "$HOOK2_NEW_MD5" ] && \
   [ "$cur3" = "$SETTEXT_NEW_MD5" ] && [ "$cur4" = "$CC_NEW_MD5" ] && \
   [ "$cur5" = "$ENTER_NEW_MD5" ] && [ "$cur6" = "$CAT_NEW_MD5" ]; then
  [ "$applied" -eq "$NREG" ] || abort "hooks are ours but some regions differ"
  [ "$(memmd5 $RECT1 $RECT_LEN)" = "$RECT_MD5" ] || abort "hooks are ours but rect1 differs"
  [ "$(memmd5 $RECT2 $RECT_LEN)" = "$RECT_MD5" ] || abort "hooks are ours but rect2 differs"
  if [ -n "%(cfg_md5)s" ] && [ "$(memmd5 $((%(cfg_va)d)) %(cfg_len)d)" != "%(cfg_md5)s" ]; then
    kill -STOP $P
    printf "%(cfg_oct)s" > /tmp/page7_cfg.bin
    $BB dd if=/tmp/page7_cfg.bin of=/proc/$P/mem bs=1 seek=$((%(cfg_va)d)) 2>>/tmp/page7_dd.err
    kill -CONT $P
    [ "$(memmd5 $((%(cfg_va)d)) %(cfg_len)d)" = "%(cfg_md5)s" ] || abort "g_cfg repair failed"
    echo "g_cfg repaired"
  fi
  echo "already applied"; exit 0
fi
[ "$cur" = "$HOOK_ORIG_MD5" ] || abort "hook window is neither stock nor page7"
[ "$cur2" = "$HOOK2_ORIG_MD5" ] || abort "hook2 window is neither stock nor page7"
[ "$cur3" = "$SETTEXT_ORIG_MD5" ] || abort "setText window is neither stock nor page7"
[ "$cur4" = "$CC_ORIG_MD5" ] || abort "cc window is neither stock nor page7"
[ "$cur5" = "$ENTER_ORIG_MD5" ] || abort "enter window is neither stock nor page7"
[ "$cur6" = "$CAT_ORIG_MD5" ] || abort "cat window is neither stock nor page7"
[ "$applied" -eq 0 ] || abort "regions already patched but hooks are stock; run undo first"
[ "$(memmd5 $RECT1 $RECT_LEN)" = "$ZERO8_MD5" ] || abort "rect1 is not zero"
[ "$(memmd5 $RECT2 $RECT_LEN)" = "$ZERO8_MD5" ] || abort "rect2 is not zero"

$BB dd if=/proc/$P/mem bs=1 skip=$HOOK count=$HOOK_LEN of=/tmp/page7_hook_orig.bin 2>/dev/null
[ "$(md5of /tmp/page7_hook_orig.bin)" = "$HOOK_ORIG_MD5" ] || abort "orig hook backup mismatch"
$BB dd if=/proc/$P/mem bs=1 skip=$HOOK2 count=$HOOK2_LEN of=/tmp/page7_hook2_orig.bin 2>/dev/null
[ "$(md5of /tmp/page7_hook2_orig.bin)" = "$HOOK2_ORIG_MD5" ] || abort "orig hook2 backup mismatch"
$BB dd if=/proc/$P/mem bs=1 skip=$SETTEXT count=$SETTEXT_LEN of=/tmp/page7_settext_orig.bin 2>/dev/null
[ "$(md5of /tmp/page7_settext_orig.bin)" = "$SETTEXT_ORIG_MD5" ] || abort "orig settext backup mismatch"
$BB dd if=/proc/$P/mem bs=1 skip=$CC count=$CC_LEN of=/tmp/page7_cc_orig.bin 2>/dev/null
[ "$(md5of /tmp/page7_cc_orig.bin)" = "$CC_ORIG_MD5" ] || abort "orig cc backup mismatch"
$BB dd if=/proc/$P/mem bs=1 skip=$ENTER count=$ENTER_LEN of=/tmp/page7_enter_orig.bin 2>/dev/null
[ "$(md5of /tmp/page7_enter_orig.bin)" = "$ENTER_ORIG_MD5" ] || abort "orig enter backup mismatch"
$BB dd if=/proc/$P/mem bs=1 skip=$CAT count=$CAT_LEN of=/tmp/page7_cat_orig.bin 2>/dev/null
[ "$(md5of /tmp/page7_cat_orig.bin)" = "$CAT_ORIG_MD5" ] || abort "orig cat backup mismatch"

( $BB usleep 10000000; $BB kill -CONT $P ) >/tmp/page7_wd.log 2>&1 &
kill -STOP $P
i=0; bad=0
while [ $i -lt 15 ]; do
  bad=0
  for f in /proc/$P/task/*/status; do
    $BB grep -q '^State:.*T' $f || bad=1
  done
  [ $bad -eq 0 ] && break
  $BB usleep 100000
  i=$((i + 1))
done
echo "frozen ticks=$i bad=$bad"
[ $bad -eq 0 ] || { kill -CONT $P; abort "not fully stopped"; }

while read -r name va hole len src ours zero alt; do
  [ "$(memmd5 $va $hole)" = "$ours" ] && continue
  [ "$(memmd5 $va $hole)" = "$alt" ] && continue
  $BB dd if=/tmp/page7_$name.bin of=/proc/$P/mem bs=1 seek=$va 2>>/tmp/page7_dd.err
done <$REGIONS
if [ -n "%(cfg_md5)s" ]; then
  printf "%(cfg_oct)s" > /tmp/page7_cfg.bin
  [ "$(md5of /tmp/page7_cfg.bin)" = "%(cfg_md5)s" ] || abort "pushed g_cfg md5"
  $BB dd if=/tmp/page7_cfg.bin of=/proc/$P/mem bs=1 seek=$((%(cfg_va)d)) 2>>/tmp/page7_dd.err
fi
$BB dd if=/tmp/page7_rect.bin of=/proc/$P/mem bs=1 seek=$RECT1 2>>/tmp/page7_dd.err
$BB dd if=/tmp/page7_rect.bin of=/proc/$P/mem bs=1 seek=$RECT2 2>>/tmp/page7_dd.err
$BB dd if=/tmp/page7_settext.bin of=/proc/$P/mem bs=1 seek=$SETTEXT 2>>/tmp/page7_dd.err
$BB dd if=/tmp/page7_hook2.bin of=/proc/$P/mem bs=1 seek=$HOOK2 2>>/tmp/page7_dd.err
$BB dd if=/tmp/page7_hook4.bin of=/proc/$P/mem bs=1 seek=$CC 2>>/tmp/page7_dd.err
$BB dd if=/tmp/page7_enter.bin of=/proc/$P/mem bs=1 seek=$ENTER 2>>/tmp/page7_dd.err
$BB dd if=/tmp/page7_cat.bin of=/proc/$P/mem bs=1 seek=$CAT 2>>/tmp/page7_dd.err
$BB dd if=/tmp/page7_hook.bin of=/proc/$P/mem bs=1 seek=$HOOK 2>>/tmp/page7_dd.err
$BB cat /tmp/page7_dd.err 2>/dev/null

bad=0
while read -r name va hole len src ours zero alt; do
  got=$(memmd5 $va $hole)
  echo "post region $name md5=$got"
  [ "$got" = "$ours" ] || [ "$got" = "$alt" ] || bad=1
done <$REGIONS
post_cfg=none
if [ -n "%(cfg_md5)s" ]; then
  post_cfg=$(memmd5 $((%(cfg_va)d)) %(cfg_len)d)
  echo "post g_cfg=$post_cfg"
  [ "$post_cfg" = "%(cfg_md5)s" ] || bad=1
fi
post_r1=$(memmd5 $RECT1 $RECT_LEN)
post_r2=$(memmd5 $RECT2 $RECT_LEN)
post_hook=$(memmd5 $HOOK $HOOK_LEN)
post_hook2=$(memmd5 $HOOK2 $HOOK2_LEN)
post_hook3=$(memmd5 $SETTEXT $SETTEXT_LEN)
post_hook4=$(memmd5 $CC $CC_LEN)
post_hook5=$(memmd5 $ENTER $ENTER_LEN)
post_hook6=$(memmd5 $CAT $CAT_LEN)
echo "post rect1=$post_r1 rect2=$post_r2 hook=$post_hook hook2=$post_hook2 settext=$post_hook3 cc=$post_hook4 enter=$post_hook5 cat=$post_hook6 cfg=$post_cfg"

if [ "$bad" -ne 0 ] || [ "$post_r1" != "$RECT_MD5" ] || \
   [ "$post_r2" != "$RECT_MD5" ] || [ "$post_hook" != "$HOOK_NEW_MD5" ] || \
   [ "$post_hook2" != "$HOOK2_NEW_MD5" ] || [ "$post_hook3" != "$SETTEXT_NEW_MD5" ] || \
   [ "$post_hook4" != "$CC_NEW_MD5" ] || [ "$post_hook5" != "$ENTER_NEW_MD5" ] || \
   [ "$post_hook6" != "$CAT_NEW_MD5" ]; then
  echo "MISMATCH -> rollback"
  $BB dd if=/tmp/page7_hook_orig.bin of=/proc/$P/mem bs=1 seek=$HOOK 2>/dev/null
  $BB dd if=/tmp/page7_hook2_orig.bin of=/proc/$P/mem bs=1 seek=$HOOK2 2>/dev/null
  $BB dd if=/tmp/page7_settext_orig.bin of=/proc/$P/mem bs=1 seek=$SETTEXT 2>/dev/null
  $BB dd if=/tmp/page7_cc_orig.bin of=/proc/$P/mem bs=1 seek=$CC 2>/dev/null
  $BB dd if=/tmp/page7_enter_orig.bin of=/proc/$P/mem bs=1 seek=$ENTER 2>/dev/null
  $BB dd if=/tmp/page7_cat_orig.bin of=/proc/$P/mem bs=1 seek=$CAT 2>/dev/null
  $BB dd if=/dev/zero of=/proc/$P/mem bs=1 seek=$RECT1 count=$RECT_LEN 2>/dev/null
  $BB dd if=/dev/zero of=/proc/$P/mem bs=1 seek=$RECT2 count=$RECT_LEN 2>/dev/null
  while read -r name va hole len src ours zero alt; do
    $BB dd if=/dev/zero of=/proc/$P/mem bs=1 seek=$va count=$hole 2>/dev/null
  done <$REGIONS
  echo "restored hook=$(memmd5 $HOOK $HOOK_LEN) hook2=$(memmd5 $HOOK2 $HOOK2_LEN) settext=$(memmd5 $SETTEXT $SETTEXT_LEN) cc=$(memmd5 $CC $CC_LEN) enter=$(memmd5 $ENTER $ENTER_LEN) cat=$(memmd5 $CAT $CAT_LEN)"
  kill -CONT $P
  exit 1
fi

kill -CONT $P
$BB sleep 1
echo "state=$($BB grep '^State' /proc/$P/status) pid=$($BB pidof im.elf)"
echo "RESULT_OK"
"""

UNDO = r"""#!/bin/sh
# page7 M1a shard rollback (rendered by deploy_page7.py; do not edit).
exec >/tmp/page7_undo.log 2>&1
BB=/bin/busybox
P=$(pidof im.elf)
HOOK=$((%(hook_va)s))
HOOK_LEN=%(hook_len)d
HOOK2=$((%(hook2_va)s))
HOOK2_LEN=%(hook2_len)d
SETTEXT=$((%(hook3_va)s))
SETTEXT_LEN=%(hook3_len)d
CC=$((%(hook4_va)s))
CC_LEN=%(hook4_len)d
ENTER=$((%(hook5_va)s))
ENTER_LEN=%(hook5_len)d
CAT=$((%(hook6_va)s))
CAT_LEN=%(hook6_len)d
RECT1=$((%(rect1)s))
RECT2=$((%(rect2)s))
RECT_LEN=%(rect_len)d
REGIONS=/tmp/page7_regions.txt
HOOK_ORIG_MD5=%(hook_orig)s
HOOK_NEW_MD5=%(hook_new)s
HOOK2_ORIG_MD5=%(hook2_orig)s
HOOK2_NEW_MD5=%(hook2_new)s
SETTEXT_ORIG_MD5=%(hook3_orig)s
SETTEXT_NEW_MD5=%(hook3_new)s
CC_ORIG_MD5=%(hook4_orig)s
CC_NEW_MD5=%(hook4_new)s
ENTER_ORIG_MD5=%(hook5_orig)s
ENTER_NEW_MD5=%(hook5_new)s
CAT_ORIG_MD5=%(hook6_orig)s
CAT_NEW_MD5=%(hook6_new)s
ZERO8_MD5=%(zero8)s

md5of() { set -- $($BB md5sum "$1"); echo "$1"; }
memmd5() { set -- $($BB dd if=/proc/$P/mem bs=1 skip=$1 count=$2 2>/dev/null | $BB md5sum); echo "$1"; }
abort() { echo "ABORT $1"; kill -CONT $P 2>/dev/null; exit 1; }

[ "$($BB cat /proc/$P/comm 2>/dev/null)" = "im.elf" ] || abort "pid $P not im.elf"
$BB grep -q '^16529000-.* r-xp .*viewUnified2' /proc/$P/maps || abort "viewUnified2 text mapping changed"
[ "$(md5of /tmp/page7_hook_orig.bin)" = "$HOOK_ORIG_MD5" ] || abort "pushed orig hook md5"
[ "$(md5of /tmp/page7_hook2_orig.bin)" = "$HOOK2_ORIG_MD5" ] || abort "pushed orig hook2 md5"
[ "$(md5of /tmp/page7_settext_orig.bin)" = "$SETTEXT_ORIG_MD5" ] || abort "pushed orig settext md5"
[ "$(md5of /tmp/page7_cc_orig.bin)" = "$CC_ORIG_MD5" ] || abort "pushed orig cc md5"
[ "$(md5of /tmp/page7_enter_orig.bin)" = "$ENTER_ORIG_MD5" ] || abort "pushed orig enter md5"
[ "$(md5of /tmp/page7_cat_orig.bin)" = "$CAT_ORIG_MD5" ] || abort "pushed orig cat md5"

$BB cat >$REGIONS <<'P7EOF'
%(table)sP7EOF
[ "$(md5of $REGIONS)" = "%(table_md5)s" ] || abort "pushed region table md5"

cur=$(memmd5 $HOOK $HOOK_LEN)
cur2=$(memmd5 $HOOK2 $HOOK2_LEN)
cur3=$(memmd5 $SETTEXT $SETTEXT_LEN)
cur4=$(memmd5 $CC $CC_LEN)
cur5=$(memmd5 $ENTER $ENTER_LEN)
cur6=$(memmd5 $CAT $CAT_LEN)
echo "hook=$cur hook2=$cur2 settext=$cur3 cc=$cur4 enter=$cur5 cat=$cur6 expect_stock=$HOOK_ORIG_MD5 expect_ours=$HOOK_NEW_MD5"
[ "$cur" = "$HOOK_ORIG_MD5" ] || [ "$cur" = "$HOOK_NEW_MD5" ] || abort "hook is not ours"
[ "$cur2" = "$HOOK2_ORIG_MD5" ] || [ "$cur2" = "$HOOK2_NEW_MD5" ] || abort "hook2 is not ours"
[ "$cur3" = "$SETTEXT_ORIG_MD5" ] || [ "$cur3" = "$SETTEXT_NEW_MD5" ] || abort "settext is not ours"
[ "$cur4" = "$CC_ORIG_MD5" ] || [ "$cur4" = "$CC_NEW_MD5" ] || abort "cc is not ours"
[ "$cur5" = "$ENTER_ORIG_MD5" ] || [ "$cur5" = "$ENTER_NEW_MD5" ] || abort "enter is not ours"
[ "$cur6" = "$CAT_ORIG_MD5" ] || [ "$cur6" = "$CAT_NEW_MD5" ] || abort "cat is not ours"
while read -r name va hole len src ours zero alt; do
  rcur=$(memmd5 $va $hole)
  echo "region $name va=$va hole=$hole md5=$rcur"
  # rd 是 .data 页，运行期会被写入 selected_idx 等字段，字节不可能恒等于镜像；
  # undo 会整洞清零，属权威写入，因此不按 md5 放行。
  [ "$rcur" = "$zero" ] || [ "$rcur" = "$ours" ] || [ "$rcur" = "$alt" ] || [ "$name" = rd ] || abort "region $name is not ours"
done <$REGIONS

( $BB usleep 10000000; $BB kill -CONT $P ) >/tmp/page7_undo_wd.log 2>&1 &
kill -STOP $P
i=0; bad=0
while [ $i -lt 15 ]; do
  bad=0
  for f in /proc/$P/task/*/status; do
    $BB grep -q '^State:.*T' $f || bad=1
  done
  [ $bad -eq 0 ] && break
  $BB usleep 100000
  i=$((i + 1))
done
echo "frozen ticks=$i bad=$bad"
[ $bad -eq 0 ] || { kill -CONT $P; abort "not fully stopped"; }

$BB dd if=/tmp/page7_hook_orig.bin of=/proc/$P/mem bs=1 seek=$HOOK 2>/dev/null
$BB dd if=/tmp/page7_hook2_orig.bin of=/proc/$P/mem bs=1 seek=$HOOK2 2>/dev/null
$BB dd if=/tmp/page7_settext_orig.bin of=/proc/$P/mem bs=1 seek=$SETTEXT 2>/dev/null
$BB dd if=/tmp/page7_cc_orig.bin of=/proc/$P/mem bs=1 seek=$CC 2>/dev/null
$BB dd if=/tmp/page7_enter_orig.bin of=/proc/$P/mem bs=1 seek=$ENTER 2>/dev/null
$BB dd if=/tmp/page7_cat_orig.bin of=/proc/$P/mem bs=1 seek=$CAT 2>/dev/null
$BB dd if=/dev/zero of=/proc/$P/mem bs=1 seek=$RECT1 count=$RECT_LEN 2>/dev/null
$BB dd if=/dev/zero of=/proc/$P/mem bs=1 seek=$RECT2 count=$RECT_LEN 2>/dev/null
while read -r name va hole len src ours zero alt; do
  $BB dd if=/dev/zero of=/proc/$P/mem bs=1 seek=$va count=$hole 2>/dev/null
done <$REGIONS

bad=0
while read -r name va hole len src ours zero alt; do
  got=$(memmd5 $va $hole)
  echo "post region $name md5=$got"
  [ "$got" = "$zero" ] || [ "$got" = "$alt" ] || bad=1
done <$REGIONS
post_hook=$(memmd5 $HOOK $HOOK_LEN)
post_hook2=$(memmd5 $HOOK2 $HOOK2_LEN)
post_hook3=$(memmd5 $SETTEXT $SETTEXT_LEN)
post_hook4=$(memmd5 $CC $CC_LEN)
post_hook5=$(memmd5 $ENTER $ENTER_LEN)
post_hook6=$(memmd5 $CAT $CAT_LEN)
post_r1=$(memmd5 $RECT1 $RECT_LEN)
post_r2=$(memmd5 $RECT2 $RECT_LEN)
echo "post hook=$post_hook hook2=$post_hook2 settext=$post_hook3 cc=$post_hook4 enter=$post_hook5 cat=$post_hook6 rect1=$post_r1 rect2=$post_r2"
if [ "$bad" -ne 0 ] || [ "$post_hook" != "$HOOK_ORIG_MD5" ] || \
   [ "$post_hook2" != "$HOOK2_ORIG_MD5" ] || [ "$post_hook3" != "$SETTEXT_ORIG_MD5" ] || \
   [ "$post_hook4" != "$CC_ORIG_MD5" ] || [ "$post_hook5" != "$ENTER_ORIG_MD5" ] || \
   [ "$post_hook6" != "$CAT_ORIG_MD5" ] || \
   [ "$post_r1" != "$ZERO8_MD5" ] || [ "$post_r2" != "$ZERO8_MD5" ]; then
  kill -CONT $P; abort "undo verification failed"
fi
kill -CONT $P
$BB sleep 1
echo "state=$($BB grep '^State' /proc/$P/status) pid=$($BB pidof im.elf)"
echo "RESULT_OK"
"""


def push_and_run(name, text, files):
    p = write_local(name, text.encode("utf-8"))
    for remote, data in files:
        cam_push(remote, write_local(Path(remote).name, data))
    cam_push("/tmp/" + name, p)
    print(cam_run("sh /tmp/" + name, "60"))
    print(cam_run("/bin/busybox cat /tmp/%s.log 2>/dev/null" %
                  name.replace(".sh", ""), "15"))


def apply_text():
    return APPLY % VALS


def undo_text():
    return UNDO % VALS


def emit():
    p = HERE / "page7_apply.sh"
    p.write_bytes(apply_text().encode("utf-8"))
    print("wrote %s (%d B)" % (p, len(apply_text().encode("utf-8"))))


def apply():
    files = [("/tmp/page7_%s.bin" % r["name"], r["data"]) for r in REGIONS]
    files += [
        ("/tmp/page7_hook.bin", PATCH),
        ("/tmp/page7_hook2.bin", PATCH2),
        ("/tmp/page7_settext.bin", PATCH3),
        ("/tmp/page7_hook4.bin", PATCH4),
        ("/tmp/page7_enter.bin", PATCH5),
        ("/tmp/page7_cat.bin", PATCH6),
        ("/tmp/page7_rect.bin", RECTS[0][4]),
    ]
    push_and_run("page7_apply.sh", apply_text(), files)


def undo():
    push_and_run("page7_undo.sh", undo_text(), [
        ("/tmp/page7_hook_orig.bin", WINDOW),
        ("/tmp/page7_hook2_orig.bin", WINDOW2),
        ("/tmp/page7_settext_orig.bin", WINDOW3),
        ("/tmp/page7_cc_orig.bin", WINDOW4),
        ("/tmp/page7_enter_orig.bin", WINDOW5),
        ("/tmp/page7_cat_orig.bin", WINDOW6),
    ])


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "--dry-run"
    if mode == "--dry-run":
        dry_run()
    elif mode == "--emit":
        emit()
    elif mode == "--apply":
        apply()
    elif mode == "--undo":
        undo()
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
