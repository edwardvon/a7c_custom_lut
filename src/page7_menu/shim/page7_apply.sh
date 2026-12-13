#!/bin/sh
# page7 M1a shard deployment (rendered by deploy_page7.py; do not edit).
exec >/tmp/page7_apply.log 2>&1
BB=/bin/busybox
P=$(pidof im.elf)
HOOK=$((0x16d29bc0))
HOOK_LEN=16
HOOK2=$((0x16d29f5c))
HOOK2_LEN=12
SETTEXT=$((0x64f03a4))
SETTEXT_LEN=8
CC=$((0x17d909b8))
CC_LEN=4
ENTER=$((0x16d2a5bc))
ENTER_LEN=4
CAT=$((0x16815470))
CAT_LEN=4
RESUME1=$((0x16d29bd0))
RESUME2=$((0x16d29bdc))
RECT1=$((0x16f29460))
RECT2=$((0x16f294e0))
RECT_LEN=8
REGIONS=/tmp/page7_regions.txt
NREG=5
HOOK_ORIG_MD5=b478b05f24e6666d8bd8ecd0232d4dbe
HOOK_NEW_MD5=85cf4a864978e1ea59a0b1830d570d5d
HOOK2_ORIG_MD5=089a3aaea08fee73cfc2482c4233dd37
HOOK2_NEW_MD5=84464ef0cb630fd28aff650441c91de2
SETTEXT_ORIG_MD5=771ef378a59b3f6fcd2ac849d2136c70
SETTEXT_NEW_MD5=f65dd96fcf978144caacc6a9453e55d8
CC_ORIG_MD5=11bb110f1fe92e33bf9700d4aa96bcff
CC_NEW_MD5=b2b4c5e1d93b242e79a9f07c16cc826e
ENTER_ORIG_MD5=e109ca22b7157c26214d3ee401b73862
ENTER_NEW_MD5=a2e1bc1040fa66201f113580fff669a4
CAT_ORIG_MD5=8df545c2d651bff7d34748d553cd721a
CAT_NEW_MD5=61dfb12b715760ae32c9f26b956f1b2f
RECT_MD5=c3a0d8ef0abc1229a34e4ab43962ad70
ZERO8_MD5=7dea362b3fac8e00956a4952a3d4f474

md5of() { set -- $($BB md5sum "$1"); echo "$1"; }
memmd5() { set -- $($BB dd if=/proc/$P/mem bs=1 skip=$1 count=$2 2>/dev/null | $BB md5sum); echo "$1"; }
abort() { echo "ABORT $1"; kill -CONT $P 2>/dev/null; exit 1; }

[ "$($BB cat /proc/$P/comm 2>/dev/null)" = "im.elf" ] || abort "pid $P not im.elf"
$BB grep -q '^16529000-.* r-xp .*viewUnified2' /proc/$P/maps || abort "viewUnified2 text mapping changed"

$BB cat >$REGIONS <<'P7EOF'
ra 384872825 1331 853 94c0295ec33e12823bfcf99c6d96488a b12438a7f447ad6e8e34db01a5016a49 6f535d0e7f275d417a2eab8228ffb02b b12438a7f447ad6e8e34db01a5016a49
rb 384651702 1314 1054 9ca91ea2d3cde1cd4c7df587dd52ee82 66d25d0a1715b27bd71e5e568b532c53 e68a8bec377168f60addef103645388e 66d25d0a1715b27bd71e5e568b532c53
rc 384898254 1314 1046 c8ac5b312a8422a8af17e67108d1a803 e6bab379fd9242d15a5288f399547a0a e68a8bec377168f60addef103645388e e6bab379fd9242d15a5288f399547a0a
rbig 384889440 3368 2606 d7b64a1213360c1c2cf15c89aacc92e0 f0999752916dc728ce3e6197220a5467 2e4fb0cbc8e72e2fb3ccc709f3031137 f0999752916dc728ce3e6197220a5467
rd 384648822 1298 1102 9367f6c8e618143f1e4a4a31efb32193 49fb62afc71e394851906e42f6333d25 92d8900222bf63c62b6a78b13d868f76 9b8e6337674d3c94114fd63bc0e97874
P7EOF
[ "$(md5of $REGIONS)" = "0fa2059be271230e0610b7be186cd8ee" ] || abort "pushed region table md5"
while read -r name va hole len src ours zero alt; do
  [ "$(md5of /tmp/page7_$name.bin)" = "$src" ] || abort "pushed region $name md5"
done <$REGIONS
[ "$(md5of /tmp/page7_hook.bin)" = "85cf4a864978e1ea59a0b1830d570d5d" ] || abort "pushed hook patch md5"
[ "$(md5of /tmp/page7_hook2.bin)" = "84464ef0cb630fd28aff650441c91de2" ] || abort "pushed hook2 patch md5"
[ "$(md5of /tmp/page7_settext.bin)" = "f65dd96fcf978144caacc6a9453e55d8" ] || abort "pushed settext patch md5"
[ "$(md5of /tmp/page7_hook4.bin)" = "b2b4c5e1d93b242e79a9f07c16cc826e" ] || abort "pushed hook4 patch md5"
[ "$(md5of /tmp/page7_enter.bin)" = "a2e1bc1040fa66201f113580fff669a4" ] || abort "pushed enter patch md5"
[ "$(md5of /tmp/page7_cat.bin)" = "61dfb12b715760ae32c9f26b956f1b2f" ] || abort "pushed cat patch md5"
[ "$(md5of /tmp/page7_rect.bin)" = "c3a0d8ef0abc1229a34e4ab43962ad70" ] || abort "pushed rect patch md5"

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
  if [ -n "2f2d9089aaecabcf5a1b669ebf5f0d4f" ] && [ "$(memmd5 $((384648860)) 20)" != "2f2d9089aaecabcf5a1b669ebf5f0d4f" ]; then
    kill -STOP $P
    printf "\335\255\121\006\250\320\360\026\251\327\360\026\124\005\000\000\331\327\360\026" > /tmp/page7_cfg.bin
    $BB dd if=/tmp/page7_cfg.bin of=/proc/$P/mem bs=1 seek=$((384648860)) 2>>/tmp/page7_dd.err
    kill -CONT $P
    [ "$(memmd5 $((384648860)) 20)" = "2f2d9089aaecabcf5a1b669ebf5f0d4f" ] || abort "g_cfg repair failed"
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
if [ -n "2f2d9089aaecabcf5a1b669ebf5f0d4f" ]; then
  printf "\335\255\121\006\250\320\360\026\251\327\360\026\124\005\000\000\331\327\360\026" > /tmp/page7_cfg.bin
  [ "$(md5of /tmp/page7_cfg.bin)" = "2f2d9089aaecabcf5a1b669ebf5f0d4f" ] || abort "pushed g_cfg md5"
  $BB dd if=/tmp/page7_cfg.bin of=/proc/$P/mem bs=1 seek=$((384648860)) 2>>/tmp/page7_dd.err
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
if [ -n "2f2d9089aaecabcf5a1b669ebf5f0d4f" ]; then
  post_cfg=$(memmd5 $((384648860)) 20)
  echo "post g_cfg=$post_cfg"
  [ "$post_cfg" = "2f2d9089aaecabcf5a1b669ebf5f0d4f" ] || bad=1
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
