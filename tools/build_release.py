#!/usr/bin/env python3
"""A7C Custom LUT 发布构建：重建载荷 -> 离线测试 -> 打包发布树。

步骤：
  1. python tools/build_all.py --prebuilt（可 --skip-build 跳过）
  2. 用 camera_install.read_payloads 校验 prebuilt/ 清单与 boot gate
  3. 运行离线测试（test_look_v2 / test_pack_offline / test_upstream_import / test_install）
  4. 按公开白名单收集源码树，禁止 docs/、training/、tmp/、baseline/、reports/、
     prebuilt/ 等内部目录进入发布树；生成发布目录 + zip + SHA256SUMS + release.json

发布树默认输出到 tmp/release/<name>/（不进入公开分支）；公开分支同步仍按
.trae/rules/a7c发布分支.md 执行：public 只跟踪 src tools looks README.md
AGENTS.md .gitignore requirements.txt LICENSE 等公开文件，不跟踪 prebuilt/。

用法：
    python tools/build_release.py
    python tools/build_release.py --skip-build --out tmp/release/a7c
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time
import zipfile

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))

from camera_install import FILES, read_payloads

# 公开分支白名单（与规则文件一致）；prebuilt/ 仅进入发布包，不进入公开 git 树。
PUBLIC_ENTRIES = ("src", "tools", "looks", "README.md", "INSTALL.md", "AGENTS.md",
                  ".gitignore", "requirements.txt", "LICENSE")
FORBIDDEN_TOP = {"docs", "training", "tmp", "baseline", "reports"}
SKIP_PARTS = {"build", "__pycache__", ".pytest_cache"}
SKIP_SUFFIX = {".pyc", ".pyo", ".o", ".obj", ".dll", ".pdb"}
TESTS = ("test_look_v2.py", "test_pack_offline.py", "test_upstream_import.py",
         "test_install.py", "test_prebuilt.py", "test_ui_modules.py")


def run(cmd, cwd=ROOT):
    print("==> " + " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], cwd=str(cwd), check=True)


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 16), b""):
            digest.update(chunk)
    return digest.hexdigest()


def publishable_files():
    """Collect workspace files allowed into the public tree, skipping build junk."""
    files = []
    for entry in PUBLIC_ENTRIES:
        path = ROOT / entry
        if path.is_file():
            files.append(path.relative_to(ROOT))
        elif path.is_dir():
            for child in sorted(path.rglob("*")):
                if not child.is_file():
                    continue
                rel = child.relative_to(ROOT)
                parts = set(rel.parts)
                if parts & SKIP_PARTS:
                    continue
                if child.suffix.lower() in SKIP_SUFFIX:
                    continue
                files.append(rel)
    return files


def check_tree(files):
    for rel in files:
        if rel.parts[0] in FORBIDDEN_TOP or rel.parts[0] == "prebuilt":
            raise SystemExit(f"forbidden path leaked into release tree: {rel}")


def git_commit():
    try:
        return subprocess.check_output(
            ["git", "rev-parse", "--short", "HEAD"], cwd=str(ROOT), text=True).strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def zip_tree(src, archive):
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path in sorted(src.rglob("*")):
            if path.is_file():
                zf.write(path, path.relative_to(src.parent))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--skip-build", action="store_true", help="复用已有 prebuilt/，不重建")
    parser.add_argument("--skip-tests", action="store_true", help="跳过离线测试（不推荐）")
    parser.add_argument("--out", type=Path, default=None, help="发布目录（默认 tmp/release/<name>）")
    args = parser.parse_args(argv)

    if not args.skip_build:
        run([sys.executable, ROOT / "tools" / "build_all.py", "--prebuilt"])

    payloads = read_payloads(ROOT / "prebuilt")
    print(f"prebuilt/ 校验通过：{len(payloads)} 个载荷")

    if not args.skip_tests:
        for name in TESTS:
            test = ROOT / "tools" / name
            if not test.is_file():
                raise SystemExit(f"missing offline test: {test}")
            run([sys.executable, test])

    files = publishable_files()
    check_tree(files)
    name = f"a7c-custom-lut-{time.strftime('%Y%m%d-%H%M%S')}-{git_commit()}"
    out = (args.out or (ROOT / "tmp" / "release" / name)).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    for rel in files:
        target = out / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / rel, target)
    prebuilt_out = out / "prebuilt"
    prebuilt_out.mkdir()
    for name in (*FILES, "manifest.json"):
        shutil.copy2(ROOT / "prebuilt" / name, prebuilt_out / name)
    sd_tree = ROOT / "prebuilt" / "sd"
    if sd_tree.is_dir():
        shutil.copytree(sd_tree, prebuilt_out / "sd")

    sums = []
    for path in sorted(out.rglob("*")):
        if path.is_file() and path.name != "SHA256SUMS":
            sums.append(f"{sha256_file(path)}  {path.relative_to(out).as_posix()}")
    (out / "SHA256SUMS").write_text("\n".join(sums) + "\n", encoding="utf-8")

    manifest = json.loads((ROOT / "prebuilt" / "manifest.json").read_text(encoding="utf-8"))
    release = {
        "schema": "a7c-release/1",
        "name": out.name,
        "created": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "commit": git_commit(),
        "files": len(files),
        "payloads": manifest.get("files", {}),
        "tests": [] if args.skip_tests else list(TESTS),
        "notes": "prebuilt/ 只随本发布包分发，不进入 public git 分支。",
    }
    (out / "release.json").write_text(
        json.dumps(release, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    archive = out.with_suffix(".zip")
    if archive.exists():
        archive.unlink()
    zip_tree(out, archive)
    print(f"发布目录：{out}")
    print(f"发布压缩包：{archive}")
    print(f"共 {len(sums)} 个文件（含 prebuilt/ 与 SHA256SUMS）")


if __name__ == "__main__":
    main()
