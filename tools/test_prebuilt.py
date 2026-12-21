#!/usr/bin/env python3
"""Offline checks for the unified prebuilt/ tree and manifest contract."""
import contextlib
import hashlib
import io
import json
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

import hot_import  # noqa: E402
import make_prebuilt  # noqa: E402
from build_ui_mod import MAGIC as MOD_MAGIC  # noqa: E402
from camera_install import FILES  # noqa: E402


class PrebuiltLayoutTest(unittest.TestCase):
    def setUp(self):
        self.dir = ROOT / "prebuilt"
        self.manifest = json.loads(
            (self.dir / "manifest.json").read_text(encoding="utf-8")
        )

    def test_payload_manifest_contract(self):
        files = self.manifest["files"]
        self.assertEqual(set(files), set(FILES))
        for name, rec in files.items():
            data = (self.dir / name).read_bytes()
            self.assertEqual(rec["bytes"], len(data), name)
            self.assertEqual(rec["sha256"], hashlib.sha256(data).hexdigest(), name)

    def test_sd_tree_and_manifest(self):
        sd_files = self.manifest.get("sd_files")
        self.assertIsInstance(sd_files, dict)
        self.assertEqual(set(sd_files), set(make_prebuilt.SD_MANIFEST_FILES))
        for rel, rec in sd_files.items():
            data = (self.dir / rel).read_bytes()
            self.assertEqual(rec["bytes"], len(data), rel)
            self.assertEqual(rec["sha256"], hashlib.sha256(data).hexdigest(), rel)
        for name in make_prebuilt.MOD_SOURCES:
            rel = (make_prebuilt.MODS_REL_DIR / name).as_posix()
            self.assertTrue(sd_files[rel]["bytes"] >= 48, rel)
            data = (self.dir / rel).read_bytes()
            self.assertTrue(data.startswith(MOD_MAGIC), rel)
        bundle_rel = (make_prebuilt.SD_REL_DIR / make_prebuilt.BUNDLE).as_posix()
        _, digest = hot_import.check_bundle((self.dir / bundle_rel).read_bytes())
        self.assertEqual(f"{digest:08x}", "bf02c312")

    def test_refresh_is_idempotent(self):
        tmp_parent = ROOT / "tmp"
        tmp_parent.mkdir(exist_ok=True)
        tmp = Path(tempfile.mkdtemp(dir=tmp_parent, prefix="prebuilt_test_"))
        try:
            dst = tmp / "prebuilt"
            shutil.copytree(self.dir, dst)
            before = json.loads((dst / "manifest.json").read_text(encoding="utf-8"))
            with contextlib.redirect_stdout(io.StringIO()):
                make_prebuilt.refresh(dst)
            after = json.loads((dst / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(before, after)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
