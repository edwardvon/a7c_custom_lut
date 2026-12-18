#!/usr/bin/env python3
"""A7C Custom LUT 卸载工具（persist.disable 的独立入口）。

默认        写入 /setting/zvc/a7c.disable：下次开机跳过插件，文件与用户设置保留。
--remove-preload  另外移除 /etc/ld.so.preload 中的 zvc 行（其他行原样保留，
             例如 Wi-Fi agent 的 boot_agent 行），备份为 /setting/zvc/preload-*.bak。
--purge     彻底删除 /setting/zvc 与 /setting/a7c（含 packs/、微调/包选择记忆）并移除 preload 行；
             --dry-run 只列出将删除的内容。不触碰 /setting/wifi_agent 与 SD 卡 B:/7CM/LUTS。

例：
    python tools/uninstall.py --transport wifi --ip 192.168.23.209
    python tools/uninstall.py --transport wifi --ip 192.168.23.209 --purge --dry-run
"""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

import persist
from camera_install import add_transport_args, camera_for, cli_errors


def main(argv=None):
    p = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    add_transport_args(p)
    p.add_argument("--remove-preload", action="store_true",
                   help="同时从 /etc/ld.so.preload 移除 zvc 预加载行（保留其他行）")
    p.add_argument("--purge", action="store_true",
                   help="删除 /setting/zvc 与 /setting/a7c 全部内容（隐含 --remove-preload）")
    p.add_argument("--dry-run", action="store_true",
                   help="仅配合 --purge：列出将删除的路径，不写设备")
    args = p.parse_args(argv)
    if args.dry_run and not args.purge:
        p.error("--dry-run 需要同时指定 --purge")
    with cli_errors(p, hint="检查相机连接后重试；必要时运行 tools/diagnose.py。"):
        persist.disable(camera_for(args), args.remove_preload, args.purge, args.dry_run)


if __name__ == "__main__":
    main()
