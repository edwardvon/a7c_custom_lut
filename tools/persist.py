#!/usr/bin/env python3
"""Persistent install flow: install / uninstall / verify / status.

install   write verified payloads flat into /setting/zvc/ and (unless
          --skip-preload) add the ld.so.preload line. A legacy releases/ tree
          is removed after the new files are verified. LUT data lives in
          /setting/a7c/ (migrated from old /setting/zvc state); zvc_fl4.ko and
          a7c_looks.bin are SD-deployed under B:/7CM/LUTSEL/ and no longer
          written to flash. User state survives: a7c.cfg and a7c.disable.
uninstall disable auto-start, remove the preload line, or purge /setting/zvc
          and /setting/a7c entirely (--purge [--dry-run]).
verify    read /version.txt on the camera (optionally require a substring, --device
          adds runtime object checks).
status    dump a read-only diagnostic report (JSON to stdout or --output).

Runtime-only actions (activate / recon / import) live in runtime.py.
"""
import argparse
import json
from pathlib import Path
from secrets import token_hex
import shutil
import sys

from camera_install import (
    BUNDLE, CONFIG, CameraError, DEVICE_DIR, DISABLED, FILES, GUARD, LOCK,
    LUT_CONFIG, LUT_DATA_DIR, MANIFEST, PRELOAD, PRELOAD_LINE, ROOT, SvcCamera,
    UnknownResult, Progress,
    add_transport_args, camera_for, check_space, cleanup, cli_errors, device_entries,
    device_path, installed_matches, log, maintenance_lock, md5, prune_after_install,
    quote, read_payloads, remove_leftovers, remove_preload_entry,
    result_banner, write_manifest,
)


VIEW_BASE_EXPECT = 0x16529000
LIB_OBJ_BASE_EXPECT = 0x063DA000
KERNEL_SYMBOLS = ("kallsyms_lookup_name", "capable", "__copy_from_user", "sys_call_table", "sys_write")


# --------------------------------------------------------------------------
# install
# --------------------------------------------------------------------------
def clean_previous_backups():
    """Drop the local rollback backups left by the previous install."""
    for path in (ROOT / "tmp").glob("zvc-backup-*"):
        shutil.rmtree(path, ignore_errors=True)


def migrate_lut_data(camera):
    """把旧 /setting/zvc 下的 LUT 数据复制到 /setting/a7c。

    只补缺失文件，不覆盖新目录已有内容，也不删除旧文件；迁移失败只告警。
    """
    script = (
        f"busybox mkdir -p {LUT_DATA_DIR}; "
        f"busybox mkdir -p {LUT_DATA_DIR}/packs; "
        f"busybox mkdir -p {LUT_DATA_DIR}/import; "
        "for f in last-sd-lut look_adj.bin pack_sel.bin a7c_looks.bin; do "
        f"if [ -f {DEVICE_DIR}/$f ] && [ ! -f {LUT_DATA_DIR}/$f ]; then "
        f"busybox cp {DEVICE_DIR}/$f {LUT_DATA_DIR}/$f; fi; done; "
        f"if [ -f {DEVICE_DIR}/zvc.cfg ] && [ ! -f {LUT_CONFIG} ]; then "
        f"busybox cp {DEVICE_DIR}/zvc.cfg {LUT_CONFIG}; fi; "
        f"for f in {DEVICE_DIR}/packs/*.bin; do [ -f \"$f\" ] || continue; "
        f"n=${{f##*/}}; if [ ! -f {LUT_DATA_DIR}/packs/$n ]; then "
        f"busybox cp \"$f\" {LUT_DATA_DIR}/packs/$n; fi; done; "
        f"for f in {DEVICE_DIR}/import/*.bin; do [ -f \"$f\" ] || continue; "
        f"n=${{f##*/}}; if [ ! -f {LUT_DATA_DIR}/import/$n ]; then "
        f"busybox cp \"$f\" {LUT_DATA_DIR}/import/$n; fi; done; "
        "sync && echo __a7c_migrated__"
    )
    out = camera.shell(script)
    if "__a7c_migrated__" not in (out or ""):
        log(f"Warning: LUT 数据目录迁移失败（{out!r}）", error=True)
        return False
    return True


def migrate_look_conf(camera):
    """把旧活动包状态迁移到 /setting/a7c/look.conf（已存在则绝不覆盖）。

    旧版 last-sd-lut 存包名，实际文件在 /setting/a7c/packs/<name>.bin；新契约
    look.conf 存设备绝对路径（<=80 B）。无法安全迁移时保留缺失状态，LUTSEL
    会按契约回退 a7c_looks.bin。
    """
    conf = f"{LUT_DATA_DIR}/look.conf"
    try:
        files = camera.pull_files([conf, f"{LUT_DATA_DIR}/last-sd-lut"])
    except (CameraError, UnknownResult) as exc:
        log(f"Warning: 无法读取 look.conf 现状（{exc}），跳过迁移", error=True)
        return False
    if files.get(conf) is not None:
        return False
    raw = files.get(f"{LUT_DATA_DIR}/last-sd-lut") or b""
    name = raw.decode("utf-8", "replace").strip()
    if (not name or len(name.encode("utf-8")) > 56 or name[0] == "." or
            any(ord(c) < 0x20 or c in "/\\" for c in name) or ".." in name):
        if raw:
            log(f"Warning: last-sd-lut={name!r} 不是可迁移的包名，跳过 look.conf 迁移",
                error=True)
        return False
    cache = f"{LUT_DATA_DIR}/packs/{name}.bin"
    try:
        if camera.digest(cache) is None:
            log(f"Warning: 旧活动包 {cache} 不存在，跳过 look.conf 迁移", error=True)
            return False
    except (CameraError, UnknownResult) as exc:
        log(f"Warning: 无法确认旧活动包 {cache}（{exc}），跳过 look.conf 迁移",
            error=True)
        return False
    if len(cache.encode("utf-8")) > 79:
        log(f"Warning: 旧活动包路径超过 look.conf 上限，跳过迁移：{cache}", error=True)
        return False
    out = camera.shell(
        f"printf '%s\\n' {quote(cache)} > {conf}.tmp && "
        f"busybox mv {conf}.tmp {conf} && sync && echo __a7c_look_conf__"
    )
    if "__a7c_look_conf__" not in (out or ""):
        log(f"Warning: look.conf 迁移写入失败（{out!r}），保留旧状态", error=True)
        return False
    log(f"迁移活动包指针：last-sd-lut -> look.conf ({cache})")
    return True


def seed_default_pack(camera):
    """迁移旧 /setting/zvc/a7c_looks.bin 到多包存储并把旧活动名迁为 look.conf。

    仅当 /setting/a7c/a7c_looks.bin（旧版本迁移源）存在且尚无多包状态时，把它
    复制成 packs/Default.bin 并把活动包设为 Default；全新安装不再包含该旧单包，
    运行时回退由 SD 7CM/LUTSEL/a7c_looks.bin 提供。已有活动包名或任意包文件时
    不动用户状态。最后按新契约把旧 last-sd-lut 迁移为 /setting/a7c/look.conf
    （已有 look.conf 不动）。
    """
    migrate_lut_data(camera)
    probe = camera.shell(
        f"if [ -e {LUT_DATA_DIR}/last-sd-lut ]; then echo active; "
        f"elif busybox ls {LUT_DATA_DIR}/packs/*.bin >/dev/null 2>&1; then echo packs; "
        f"elif [ -f {LUT_DATA_DIR}/a7c_looks.bin ]; then echo legacy; "
        "else echo none; fi"
    )
    lines = [line.strip() for line in (probe or "").splitlines() if line.strip()]
    state = lines[-1] if lines else "none"
    seeded = False
    if state == "legacy":
        log("初始化多包目录：a7c_looks.bin -> packs/Default.bin（活动包 Default）")
        out = camera.shell(
            f"busybox mkdir -p {LUT_DATA_DIR}/packs && "
            f"busybox cp {LUT_DATA_DIR}/a7c_looks.bin {LUT_DATA_DIR}/packs/Default.bin.tmp && "
            f"busybox mv {LUT_DATA_DIR}/packs/Default.bin.tmp {LUT_DATA_DIR}/packs/Default.bin && "
            f"printf Default > {LUT_DATA_DIR}/last-sd-lut.tmp && "
            f"busybox mv {LUT_DATA_DIR}/last-sd-lut.tmp {LUT_DATA_DIR}/last-sd-lut && "
            "sync && echo __a7c_seeded__"
        )
        if "__a7c_seeded__" not in (out or ""):
            log(f"Warning: 多包目录初始化失败，运行期回退旧 a7c_looks.bin（{out!r}）",
                error=True)
        else:
            seeded = True
    migrate_look_conf(camera)
    return seeded


def pull_snapshot(camera, paths):
    """Read the current device files once; used for the match check and rollback."""
    snapshot = camera.pull_files(paths)
    present = sum(1 for data in snapshot.values() if data is not None)
    log(f"        现有文件 {present}/{len(paths)} 个（缺失的会按“新增”处理）")
    return snapshot


DEFAULT_STEPS = (
    "检查相机连接与剩余空间",
    "读取相机现有文件（比对与回滚备份）",
    "检查已安装内容",
    "上传临时文件到设备",
    "校验旧文件并写入旁路标志",
    "落位载荷并校验（含 boot 可执行检查）",
    "写入 ld.so.preload 自启动钩子",
    "写入安装清单并清理旧残留",
)


def install(camera, payloads, replace_bundle=False, skip_preload=False, progress=None):
    progress = progress or Progress(DEFAULT_STEPS)
    progress.step("检查相机连接与剩余空间")
    camera.check()
    if isinstance(camera, SvcCamera):
        log("提示：USB 服务模式下载荷会一次性批量上传，旧文件会先拉回本地用于比对和回滚备份；"
            "目录清理与落位仍会让相机画面在相册和 USB 模式界面之间来回切换多次。"
            "这是正常现象，期间不要拔线或关机。")
    check_space(camera, sum(len(data) for data in payloads.values()))
    clean_previous_backups()
    camera.shell(f"busybox mkdir -p {DEVICE_DIR}")
    with maintenance_lock(camera):
        paths = {name: device_path(name) for name in FILES}
        progress.step("读取相机现有文件（比对与回滚备份）",
                      hint=f"一次会话读取 {len(paths) + 3} 个文件，服务模式通常 10–30 s")
        snapshot = pull_snapshot(camera, [CONFIG, MANIFEST, PRELOAD, *paths.values()])
        preload = snapshot.get(PRELOAD) or b""
        if skip_preload and PRELOAD_LINE in {line.strip() for line in preload.splitlines()}:
            log(f"Warning: {PRELOAD} still contains {PRELOAD_LINE.decode()}; the camera will "
                "auto-start the plugin. Run persist.py uninstall --remove-preload first for a "
                "manual-only test install.", error=True)
        progress.step("检查已安装内容")
        entries = device_entries(camera)
        if installed_matches(camera, payloads, replace_bundle, skip_preload, snapshot, entries):
            progress.skip("文件与安装清单一致，无需写入（其余步骤跳过）")
            leftovers = remove_leftovers(camera)
            for path in leftovers:
                log(f"已清理残留 {path}")
            log("相机上的文件已与安装清单一致，无需改动。"
                if not leftovers else "相机上的文件已与安装清单一致；旧残留已清理。")
            seed_default_pack(camera)
            progress.done()
            return "unchanged"
        # 先迁移旧 /setting/zvc 用户态：a7c_looks.bin 不再在安装清单内，prune 会在
        # install_locked 内删除它，必须在此之前复制到 /setting/a7c/。
        migrate_lut_data(camera)
        digests = install_locked(camera, payloads, replace_bundle, skip_preload, snapshot, progress)
        progress.step("写入安装清单并清理旧残留")
        write_manifest(camera, digests)
        seed_default_pack(camera)
    progress.done()
    return "installed"


def install_locked(camera, payloads, replace_bundle, skip_preload, snapshot, progress=None):
    """Stage, verify and atomically promote the release.

    ``snapshot`` is the state read back before anything was written; it drives
    the unchanged-file check and is the source for rollback. Nothing on the
    camera is deleted before every new file is staged, and any failure puts the
    managed files back exactly as they were, so a half-written release is never
    left behind for the boot loader to pick up. The ld.so.preload hook is
    written last, only after every payload file and the boot binary have been
    verified in place.
    """
    progress = progress or Progress(DEFAULT_STEPS)
    paths = {name: device_path(name) for name in FILES}
    config = f"{DEVICE_DIR}/zvc.cfg"

    def stored(path):
        data = snapshot.get(path)
        return None if data is None else md5(data)

    protected = {config: stored(config)}
    # a7c_looks.bin 已迁到 SD（B:/7CM/LUTSEL/a7c_looks.bin），不再作为 flash 载荷保护。
    previous = {path: stored(path) for path in paths.values() if path not in protected}
    preload = None
    if not skip_preload:
        existing = snapshot.get(PRELOAD)
        if PRELOAD_LINE not in {line.strip() for line in (existing or b"").splitlines()}:
            previous[PRELOAD] = stored(PRELOAD)
            preload = (existing or b"") + (
                b"\n" if existing and not existing.endswith(b"\n") else b""
            ) + PRELOAD_LINE + b"\n"

    payloads_by_path = {paths[n]: payloads[n] for n in FILES if paths[n] in previous}
    if preload is not None:
        payloads_by_path[PRELOAD] = preload
    boot = paths["zvc_boot.elf"]
    boot_executable = previous[boot] is not None and camera.shell(
        f"if [ -x {boot} ]; then echo yes; else echo no; fi"
    ) == "yes"
    changed = {
        path: data for path, data in payloads_by_path.items()
        if previous[path] != md5(data) or (path == boot and not boot_executable)
    }
    if not changed:
        log("已安装文件与清单一致，用户设置保持不变。")
        return {path: protected.get(path) or previous[path] for path in paths.values()}

    def mode_of(path):
        if path == paths["zvc_boot.elf"]:
            return "755"
        if path in (PRELOAD, paths["libzvc_preload.so"]):
            return "644"
        return "600"

    tx = token_hex(4)
    stage = f"{DEVICE_DIR}/stage-{tx}"
    preload_stage = f"/etc/.zvc-{tx}"
    backup_dir = ROOT / "tmp" / f"zvc-backup-{tx}"
    total_bytes = sum(len(data) for data in changed.values())
    log(f"旧文件备份：{backup_dir}（仅用于本次回滚；下次安装时自动清理）")
    labels = {path: name for name, path in paths.items()}
    labels[PRELOAD] = "ld.so.preload"
    staged = {}
    pending = []
    for index, (path, data) in enumerate(changed.items()):
        label = labels.get(path, Path(path).name)
        log(f"        准备 {index + 1}/{len(changed)}：{label} ({len(data)} B) -> {path}")
        if previous[path] is not None:
            saved = backup_dir / ("ld.so.preload" if path == PRELOAD else Path(path).name)
            saved.parent.mkdir(parents=True, exist_ok=True)
            saved.write_bytes(snapshot[path])
            log(f"        备份旧文件 {label}")
        staged[path] = f"{stage}/{index}"
        if path == PRELOAD:
            staged[path] = preload_stage
        pending.append((staged[path], data, label, mode_of(path)))
    was_disabled = camera.digest(DISABLED) is not None
    attempted = []
    owns_disable = False
    try:
        progress.step("上传临时文件到设备",
                      hint=f"{len(pending)} 个文件、共 {total_bytes} B；"
                           "USB 服务模式先整批上传到 /tmp，期间请勿拔线")
        camera.shell(f"busybox mkdir {stage}")
        camera.write_stages(pending)
        camera.shell("sync")
        progress.step("校验旧文件并写入旁路标志")
        # 只校验这次没有重写的文件；重写的文件由 promote_many 落位后校验。
        checks = {
            path: checksum
            for path, checksum in (previous | protected).items()
            if path not in changed and checksum is not None
        }
        if checks:
            print(f"校验 {len(checks)} 个文件...", flush=True)
            actual = camera.digests(list(checks))
            for path, checksum in checks.items():
                if actual.get(path) != checksum:
                    raise CameraError(f"readback mismatch: {path}")
        if not was_disabled:
            camera.shell(f"(set -C; : > {DISABLED}); sync")
            owns_disable = True
            camera.verify(DISABLED, md5(b""))
        payload_changed = {p: d for p, d in changed.items() if p != PRELOAD}
        preload_change = changed.get(PRELOAD)
        attempted.extend(payload_changed)
        progress.step("落位载荷并校验（含 boot 可执行检查）",
                      hint=f"原子重命名 {len(payload_changed)} 个文件，随后逐字节校验")
        if payload_changed:
            camera.promote_many(
                [(staged[path], path, md5(data)) for path, data in payload_changed.items()]
            )
        if protected:
            actual = camera.digests(list(protected))
            for path, checksum in protected.items():
                if actual.get(path) != checksum:
                    raise CameraError(f"readback mismatch: {path}")
        boot_check = camera.shell(
            f"if [ -x {boot} ]; then echo __zvc_ok__; else echo __zvc_missing__; fi; sync"
        )
        if "__zvc_ok__" not in boot_check:
            raise CameraError(f"{boot} is not executable after install")
        if preload_change is not None:
            # 自启动钩子最后写：全部载荷已落盘并校验、boot 可执行之后，
            # 才允许开机加载插件。
            progress.step("写入 ld.so.preload 自启动钩子",
                          hint="载荷已全部校验通过，这是最后一步设备写入")
            attempted.append(PRELOAD)
            camera.promote_many([(staged[PRELOAD], PRELOAD, md5(preload_change))])
        else:
            progress.skip("本次不写 preload（测试安装或已存在 zvc 行）")
    except BaseException as exc:
        # Anything that interrupts the write phase (device error, USB unplug,
        # Ctrl+C) must restore the previous install before propagating.
        log(f"安装失败：{exc}。开始回滚...", error=True)
        restored = True
        rollback = []
        for index, path in enumerate(reversed(attempted)):
            data = snapshot.get(path)
            try:
                current = camera.digest(path)
            except (CameraError, UnknownResult):
                current = None
                restored = False  # 现状不可确认，不能宣称已回滚
            if data is None:
                if current is not None:
                    try:
                        camera.remove(path)
                    except (CameraError, UnknownResult) as rm_exc:
                        restored = False
                        log(f"[!] 回滚删除失败 {path}: {rm_exc}", error=True)
                continue
            if current == md5(data):
                continue
            target = preload_stage + ".old" if path == PRELOAD else f"{stage}/rollback-{index}"
            rollback.append((target, path, data, labels.get(path, Path(path).name)))
        if rollback:
            log(f"恢复 {len(rollback)} 个旧文件...", error=True)
            try:
                camera.write_stages([
                    (target, data, label, mode_of(path))
                    for target, path, data, label in rollback
                ])
                camera.promote_many([
                    (target, path, md5(data)) for target, path, data, _ in rollback
                ])
                for target, _, _, _ in rollback:
                    if target.startswith("/etc/"):
                        camera.shell(f"busybox rm -f {quote(target)}")
            except (CameraError, UnknownResult) as rb_exc:
                restored = False
                log(
                    f"[!] 回滚未完成：{rb_exc}。相机可能停在半安装状态；"
                    "请保持 USB 连接后重新运行安装或“一键清理”。",
                    error=True,
                )
        if owns_disable and restored:
            try:
                camera.shell(f"busybox rm -f {DISABLED}; sync")
            except (CameraError, UnknownResult):
                pass
        elif owns_disable:
            # 回滚没完成时绝不能删掉旁路标志：留着它，下次开机会跳过整个自定义
            # LUT（preload 见到 a7c.disable 直接放行），相机仍能按原厂 UI 启动。
            log(
                f"[!] 回滚未完成，已保留 {DISABLED}，下次开机将整体旁路自定义 LUT；"
                "请保持 USB 连接后重新运行安装或“一键清理”。",
                error=True,
            )
        try:
            camera.shell(
                f"busybox rm -rf {stage}; busybox rm -f {preload_stage} {preload_stage}.old; sync"
            )
        except (CameraError, UnknownResult):
            pass
        if restored:
            log(f"已回滚本次改动，相机保持安装前状态；旧文件备份在 {backup_dir}", error=True)
        setattr(exc, "rolled_back", restored)
        raise
    log("安装校验通过，正在收尾...")
    if owns_disable:
        camera.shell(f"busybox rm -f {DISABLED}")
        if camera.digest(DISABLED) is not None:
            raise CameraError(f"failed to clear {DISABLED}")
    if was_disabled:
        log("原有的 a7c.disable 标志仍然存在，本次安装没有删除它。")
    try:
        removed = prune_after_install(camera)
    except (CameraError, UnknownResult) as exc:
        print(f"Warning: 安装已完成，但清理旧残留失败（{exc}）", file=sys.stderr)
        removed = []
    for path in removed:
        print(f"已清理 {path}", flush=True)
    camera.shell("sync")
    final = {}
    for path in paths.values():
        if path in protected:
            final[path] = protected[path]
        elif path in changed:
            final[path] = md5(changed[path])
        else:
            final[path] = previous[path]
    return final


# --------------------------------------------------------------------------
# uninstall
# --------------------------------------------------------------------------
def disable(camera, remove_preload=False, purge=False, dry_run=False):
    camera.check()
    if purge:
        report = cleanup(camera, dry_run)
        verb = "Would remove" if dry_run else "Removed"
        manifest = report["manifest"]
        if manifest is None:
            print("No usable install manifest; treating every entry under the device directory as residue.")
        else:
            print(f"Manifest {manifest.get('schema')} created {manifest.get('created')}")
        for path in report["removed"]:
            print(f"{verb} {path}", flush=True)
        if report["preload"]:
            print(f"{verb} the zvc line from {PRELOAD}", flush=True)
        if not report["removed"] and not report["preload"]:
            print("Nothing to clean.")
        elif not dry_run:
            print("Custom LUT removed; reboot to return to the factory UI.")
        return
    if camera.shell(f"if [ -d {DEVICE_DIR} ]; then echo yes; else echo no; fi") == "no":
        raise CameraError(f"{DEVICE_DIR} does not exist; Custom LUT is not installed")
    with maintenance_lock(camera):
        disable_locked(camera, remove_preload)
    print("Custom LUT disabled for the next startup. Camera files and settings preserved.")
    print(
        "Release files and backup-*/stage-* leftovers stay on the camera; run "
        "uninstall --purge (or setup.py cleanup) to remove them."
    )


def disable_locked(camera, remove_preload):
    original = camera.digest(DISABLED)
    if original is None:
        camera.shell(f"(set -C; : > {DISABLED})")
    camera.verify(DISABLED, original if original is not None else md5(b""))
    camera.shell("sync")
    if remove_preload:
        remove_preload_entry(camera, backup=f"{DEVICE_DIR}/preload-{token_hex(4)}.bak")


# --------------------------------------------------------------------------
# verify
# --------------------------------------------------------------------------
def check_version(camera, expected, failures, version=None):
    if version is None:
        version = camera.cat("/version.txt")
    print(f"[INFO] /version.txt: {version or '(empty)'}")
    if not version:
        print("[FAIL] cannot read /version.txt")
        failures.append("version")
    elif expected and expected not in version:
        print(f"[FAIL] version lacks {expected!r}")
        failures.append("version")


def parse_base(maps, needle):
    """First executable mapping of ``needle`` in /proc/<pid>/maps."""
    for line in maps.splitlines():
        parts = line.split()
        if len(parts) >= 2 and needle in line and "r-xp" in parts[1]:
            return int(parts[0].split("-")[0], 16)
    return None


def ask(camera, command):
    return camera.shell(f"{command} 2>/dev/null || true").strip()


def check_device(args, camera, failures):
    pid = ask(camera, "pidof im.elf").split()
    if not pid:
        print("[FAIL] im.elf is not running")
        failures.append("im.elf")
        return
    pid = pid[0]
    print(f"[OK]   im.elf pid {pid}")

    maps = ask(camera, f"grep -E 'viewUnified2.so|libObj.so' /proc/{pid}/maps")
    view_base = parse_base(maps, "viewUnified2.so")
    libobj_base = parse_base(maps, "libObj.so")
    for label, actual, expected in (
        ("viewUnified2", view_base, VIEW_BASE_EXPECT),
        ("libObj", libobj_base, LIB_OBJ_BASE_EXPECT),
    ):
        if actual == expected:
            print(f"[OK]   {label} base {actual:#x}")
        else:
            shown = "missing" if actual is None else f"{actual:#x}"
            print(f"[FAIL] {label} base {shown}, expected {expected:#x}")
            failures.append(label)

    loaded = ask(camera, "grep -q '^zvc_fl4 ' /proc/modules && echo yes || echo no")
    print(f"[INFO] zvc_fl4 loaded: {loaded}")

    for symbol in KERNEL_SYMBOLS:
        found = ask(camera, f"grep -qw {symbol} /proc/kallsyms && echo yes || echo no")
        if found == "yes":
            print(f"[OK]   kallsyms {symbol}")
        else:
            print(f"[FAIL] kallsyms {symbol} missing")
            failures.append(symbol)

    preload = ask(camera, "grep -q 'zvc/libzvc_preload' /etc/ld.so.preload && echo yes || echo no")
    mode = "persistent (auto-start)" if preload == "yes" else "manual (no auto-start)"
    print(f"[INFO] preload line: {mode}")

    disable = ask(camera, "[ -e /setting/zvc/a7c.disable ] && echo yes || echo no")
    if disable == "yes":
        print("[WARN] /setting/zvc/a7c.disable exists; runtime.py activate will clear it")

    boot = ask(camera, "[ -x /setting/zvc/zvc_boot.elf ] && echo yes || echo no")
    print(f"[INFO] zvc_boot installed: {boot}")
    if boot == "yes":
        print("[INFO] byte-level gates: python tools/runtime.py recon")


# --------------------------------------------------------------------------
# status
# --------------------------------------------------------------------------
def _safe_shell(camera, command):
    try:
        return {"ok": True, "output": camera.shell(command)}
    except (CameraError, UnknownResult) as exc:
        return {"ok": False, "error": str(exc)}


def collect_diagnostics(camera):
    modules = _safe_shell(camera, "cat /proc/modules")
    if modules.get("ok"):
        zvc_lines = [line for line in modules["output"].splitlines() if "zvc" in line]
        lsmod_zvc = {"ok": True, "loaded": bool(zvc_lines), "output": "\n".join(zvc_lines)}
    else:
        lsmod_zvc = modules

    report = {
        "version_txt": _safe_shell(camera, "cat /version.txt"),
        "preload": _safe_shell(camera, f"cat {PRELOAD}"),
        "device_dir": _safe_shell(camera, f"ls -la {DEVICE_DIR}"),
        "md5": {},
        "flags": {
            "disabled": _safe_shell(camera, f"ls -la {DISABLED}"),
            "maintenance_lock": _safe_shell(camera, f"ls -ld {LOCK}"),
            "boot_guard": _safe_shell(camera, f"ls -la {GUARD}"),
        },
        "lsmod_zvc": lsmod_zvc,
        "boot_log": _safe_shell(camera, "cat /tmp/zvc_boot.log"),
        # E01：确认真值落盘且原子临时文件已清理。A7C 的 busybox 没有 od，
        # 用 xxd -p 输出连续十六进制（实测 2026-12-01：od/hexdump 均 applet not found）。
        "a7c_cfg": {
            "ls": _safe_shell(camera, f"ls -la {LUT_CONFIG} {LUT_CONFIG}.new"),
            "hex": _safe_shell(camera, f"busybox xxd -p {LUT_CONFIG}"),
        },
    }
    for name in (*FILES, "a7c.cfg"):
        path = LUT_CONFIG if name == "a7c.cfg" else f"{DEVICE_DIR}/{name}"
        report["md5"][name] = _safe_shell(camera, f"busybox md5sum {path}")
    return report


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------
def cmd_install(args):
    payloads = read_payloads(args.payload_dir, args.allow_boot_mismatch)
    status = install(camera_for(args), payloads, args.replace_bundle, args.skip_preload)
    if status == "unchanged":
        result_banner("无需改动：相机上已是目标版本", (
            "文件与安装清单一致，本次没有写入任何内容。",
        ))
    elif args.skip_preload:
        result_banner("写入完成（未启用开机自启动）", (
            "载荷已写入 /setting/zvc，但没有修改 /etc/ld.so.preload。",
            "下一步：运行 python tools/runtime.py activate --transport ... "
            "才会在本次开机生效。",
        ))
    else:
        result_banner("安装完成（持久化）", (
            "已写入 /setting/zvc，并把插件加入 /etc/ld.so.preload（开机自启动）。",
            "下一步：结束服务会话/断开 USB，然后手动关机再开机。",
            "开机后自定义 LUT 菜单自动生效（不要用 busybox reboot）。",
        ))


def cmd_uninstall(args):
    disable(camera_for(args), args.remove_preload, args.purge, args.dry_run)


def cmd_verify(args):
    camera = camera_for(args)
    failures = []
    check_version(camera, args.expect_version, failures)
    if args.device:
        check_device(args, camera, failures)
    if failures:
        raise SystemExit(1)
    print("version check passed")


def cmd_status(args):
    report = collect_diagnostics(camera_for(args))
    text = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding="utf-8")
        print(f"Diagnostics saved to {args.output}")
    else:
        sys.stdout.write(text)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    subs = p.add_subparsers(dest="command", required=True)

    sp = subs.add_parser("install", help="Write verified payloads and the preload line")
    add_transport_args(sp)
    sp.add_argument("--payload-dir", type=Path, default=ROOT / "prebuilt")
    sp.add_argument("--skip-preload", action="store_true",
                    help="Do not add the ld.so.preload line (manual activation only)")
    sp.add_argument("--replace-bundle", action="store_true",
                    help="兼容保留（looks 包已改为 SD 部署，不再写入 /setting/zvc）")
    sp.add_argument("--allow-boot-mismatch", action="store_true",
                    help="developer override: accept a hand-assembled package whose zvc_boot.elf "
                         "was not linked against these payloads")
    sp.set_defaults(func=cmd_install, parser=sp,
                    hint="Inspect backups and current file hashes before retrying.")

    sp = subs.add_parser("uninstall",
                         help="Disable auto-start, drop preload, or purge /setting/zvc and /setting/a7c")
    add_transport_args(sp)
    sp.add_argument("--remove-preload", action="store_true",
                    help="Also remove the plugin's preload entry")
    sp.add_argument("--purge", action="store_true",
                    help="Remove /setting/zvc and /setting/a7c entirely (implies --remove-preload)")
    sp.add_argument("--dry-run", action="store_true",
                    help="With --purge: list what would be removed and change nothing")
    sp.set_defaults(func=cmd_uninstall, parser=sp, hint="")

    sp = subs.add_parser("verify", help="Read /version.txt on the camera (degraded check)")
    add_transport_args(sp)
    sp.add_argument("--device", action="store_true",
                    help="Also inspect runtime objects on the camera (bases, modules, symbols)")
    sp.set_defaults(func=cmd_verify, parser=sp, hint="")

    sp = subs.add_parser("status", help="Dump a read-only diagnostic report")
    add_transport_args(sp)
    sp.add_argument("--output", type=Path,
                    help="Optional JSON file path to save the diagnostic report")
    sp.set_defaults(func=cmd_status, parser=sp, hint="")

    args = p.parse_args(argv)
    if args.command == "uninstall" and args.dry_run and not args.purge:
        args.parser.error("--dry-run requires --purge")
    with cli_errors(args.parser, args.hint):
        args.func(args)


if __name__ == "__main__":
    main()
