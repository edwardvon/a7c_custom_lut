#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""A7C Custom LUT 图形化安装工具。

复用 tools/ 下已有逻辑，不重复实现设备协议：
  persist.py        持久化安装（写 /setting/zvc，自带回滚）、禁用与只读诊断
  runtime.py        运行期激活（不写启动钩子，仅本次开机生效）
  hot_import.py     USB service mode 终端 shell 适配
  camera_install.py 连接、校验、原子写入、维护锁

运行：
  python tools/gui_installer.py
"""
import contextlib
import json
import os
import queue
import sys
import threading
import time
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk
from types import SimpleNamespace

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import camera_install as ci  # noqa: E402
import hot_import  # noqa: E402
import persist  # noqa: E402
import runtime  # noqa: E402

# 通道暂时只保留两个：USB service mode 终端 shell 与 Wi-Fi Agent。
CHANNELS = (
    ("svc", "USB 服务模式（service mode shell）"),
    ("wifi", "Wi-Fi Agent"),
)
MODES = (
    ("full", "持久化完整安装",
     "写入 /setting/zvc，重启后生效；任一步失败自动回滚。"),
    ("temp", "临时安装（重启恢复）",
     "写入 /setting/zvc 整套组件但不写 /etc/ld.so.preload，随后为本次开机激活；"
     "无需重启即可生效，关机或重启后恢复原厂 UI。仍会写 flash。"),
    ("looks", "仅替换 look 文件",
     "只覆盖设备上的 a7c_looks.bin，其余组件不动，重启后生效。"),
)
# 与 camera_install.FILES 一致的完整组件清单。
COMPONENTS = (
    ("zvc_boot.elf", "启动注入器", "完整安装必需"),
    ("zvc_fl4.ko", "成像接管模块", "完整安装必需"),
    ("style_menu.bin", "菜单扩展", "完整安装必需"),
    ("lut_view.bin", "LUT 面板", "完整安装必需"),
    ("libzvc_preload.so", "启动预加载钩子", "完整安装可选：取消则不自动启用"),
    ("a7c_looks.bin", "滤镜数据", "完整安装可选：取消则保留设备现有 looks"),
)
REQUIRED = ("zvc_boot.elf", "zvc_fl4.ko", "style_menu.bin", "lut_view.bin")
OPTIONAL = ("libzvc_preload.so", "a7c_looks.bin")
FONT = ("Microsoft YaHei UI", 9)


class SvcCamera(ci.Camera):
    """USB service mode 终端 shell 适配，供持久化操作使用。"""

    def __init__(self, args):
        super().__init__(args)
        self.term = hot_import.SvcShell(script=args.pmca_script)

    def shell(self, command):
        return self.term.run(command).decode("utf-8", "replace")

    def write_stage(self, data, path):
        # SvcShell.push 自带 gzip+base64 分批上传和临时文件清理，比逐 120 字节快。
        self.term.push(path, data)
        self.verify(path, ci.md5(data))


class InstallerApp:
    def __init__(self, root):
        self.root = root
        self.q = queue.Queue()
        self.busy = False
        self.buttons = []

        root.title("A7C Custom LUT 安装工具")
        root.minsize(900, 540)
        root.columnconfigure(0, weight=1)
        root.rowconfigure(0, weight=1)
        root.rowconfigure(1, weight=1)

        self.channel = tk.StringVar(value=CHANNELS[0][1])
        self.ip = tk.StringVar(value=os.environ.get("CAM_IP", ""))
        self.port = tk.StringVar(value="7777")
        self.timeout = tk.StringVar(value="60")
        self.mode = tk.StringVar(value="full")
        self.mode_desc = tk.StringVar()
        self.payload_dir = tk.StringVar(value=str(ROOT / "prebuilt"))
        self.bundle_path = tk.StringVar(value=str(ROOT / "prebuilt" / ci.BUNDLE))
        self.comp_vars = {}
        self.comp_checks = {}
        self.size_vars = {}
        self.note_vars = {}
        self.device_status = tk.StringVar(value="未检测")
        self._detect_summary = None
        self._detect_pending = False
        self.status = tk.StringVar(value="就绪")

        self._build_scroll_area()
        self._build_connection()
        self._build_mode()
        self._build_payload()
        self._build_actions()
        self._build_log()
        self._build_status()
        self._bind_wheel(self.config)

        self._sync_channel()
        self._apply_mode()
        self._refresh_sizes()

        # 初始尺寸按内容计算，并限制在屏幕可用范围内；窗口本身可自由缩放。
        self.config.update_idletasks()
        self._canvas.configure(height=self.config.winfo_reqheight(),
                               width=self.config.winfo_reqwidth())
        root.update_idletasks()
        width = max(980, root.winfo_reqwidth())
        height = min(root.winfo_reqheight(), root.winfo_screenheight() - 140)
        root.geometry(f"{width}x{max(height, 540)}")
        root.after(100, self._poll)

    def _build_scroll_area(self):
        """配置区放在画布内，窗口变矮时出现内部滚动条。"""
        container = ttk.Frame(self.root)
        container.grid(row=0, column=0, sticky="nsew")
        container.columnconfigure(0, weight=1)
        container.rowconfigure(0, weight=1)
        self._canvas = tk.Canvas(container, highlightthickness=0, borderwidth=0,
                                 background=self.root.cget("background"))
        bar = ttk.Scrollbar(container, orient="vertical", command=self._canvas.yview)
        self._canvas.configure(yscrollcommand=bar.set)
        self._canvas.grid(row=0, column=0, sticky="nsew")
        bar.grid(row=0, column=1, sticky="ns")
        self.config = ttk.Frame(self._canvas)
        self.config.columnconfigure(0, weight=1)
        self._config_window = self._canvas.create_window(
            (0, 0), window=self.config, anchor="nw")
        self.config.bind("<Configure>", self._on_config_configure)
        self._canvas.bind("<Configure>", self._on_canvas_configure)
        self._canvas.bind("<MouseWheel>", self._on_wheel)

    def _on_config_configure(self, _event):
        self._canvas.configure(scrollregion=self._canvas.bbox("all"))

    def _on_canvas_configure(self, event):
        self._canvas.itemconfigure(self._config_window, width=event.width)

    def _bind_wheel(self, widget):
        widget.bind("<MouseWheel>", self._on_wheel)
        for child in widget.winfo_children():
            self._bind_wheel(child)

    def _on_wheel(self, event):
        self._canvas.yview_scroll(int(-event.delta / 120), "units")

    # ---------- 界面 ----------
    def _build_connection(self):
        box = ttk.LabelFrame(self.config, text="相机连接", padding=8)
        box.grid(row=0, column=0, sticky="ew", padx=10, pady=(10, 4))
        box.columnconfigure(3, weight=1)

        ttk.Label(box, text="通道").grid(row=0, column=0, sticky="w")
        combo = ttk.Combobox(box, textvariable=self.channel, state="readonly", width=24,
                             values=[label for _, label in CHANNELS])
        combo.grid(row=0, column=1, sticky="w", padx=(6, 16))
        combo.bind("<<ComboboxSelected>>", lambda _e: self._sync_channel())

        ttk.Label(box, text="IP").grid(row=0, column=2, sticky="w")
        self.ip_entry = ttk.Entry(box, textvariable=self.ip)
        self.ip_entry.grid(row=0, column=3, sticky="ew", padx=(6, 16))
        ttk.Label(box, text="端口").grid(row=0, column=4, sticky="w")
        self.port_entry = ttk.Entry(box, textvariable=self.port, width=8)
        self.port_entry.grid(row=0, column=5, sticky="w", padx=(6, 16))
        ttk.Label(box, text="超时(秒)").grid(row=0, column=6, sticky="w")
        self.timeout_entry = ttk.Entry(box, textvariable=self.timeout, width=8)
        self.timeout_entry.grid(row=0, column=7, sticky="w", padx=(6, 0))

        detect_row = ttk.Frame(box)
        detect_row.grid(row=1, column=0, columnspan=8, sticky="ew", pady=(6, 0))
        self._button(detect_row, "设备检测", self.act_detect, width=12).pack(side="left")
        ttk.Label(detect_row, textvariable=self.device_status, foreground="#0a5a9a").pack(
            side="left", padx=10)

        ttk.Label(
            box,
            text="USB 服务模式走 service mode 终端 shell（pmca_control.py exec）；"
                 "Wi-Fi Agent 走 TCP 7777，需要填 IP。持久化操作会写 /setting/zvc。",
            foreground="#666666", font=("Microsoft YaHei UI", 8),
        ).grid(row=2, column=0, columnspan=8, sticky="w", pady=(6, 0))

    def _build_mode(self):
        box = ttk.LabelFrame(self.config, text="安装模式", padding=8)
        box.grid(row=1, column=0, sticky="ew", padx=10, pady=4)
        for index, (value, label, _desc) in enumerate(MODES):
            ttk.Radiobutton(box, text=label, value=value, variable=self.mode,
                            command=self._apply_mode).grid(
                row=0, column=index, sticky="w", padx=(0, 24))
        ttk.Label(box, textvariable=self.mode_desc, foreground="#666666",
                  font=("Microsoft YaHei UI", 8)).grid(
            row=1, column=0, columnspan=len(MODES), sticky="w", pady=(6, 0))

    def _build_payload(self):
        box = ttk.LabelFrame(self.config, text="载荷选择", padding=8)
        box.grid(row=2, column=0, sticky="ew", padx=10, pady=4)
        box.columnconfigure(1, weight=1)

        ttk.Label(box, text="载荷目录").grid(row=0, column=0, sticky="w")
        self.payload_entry = ttk.Entry(box, textvariable=self.payload_dir)
        self.payload_entry.grid(row=0, column=1, sticky="ew", padx=6)
        self._button(box, "浏览…", self._pick_payload_dir).grid(row=0, column=2, padx=(0, 4))
        self._button(box, "刷新清单", self._refresh_sizes).grid(row=0, column=3)

        comp = ttk.Frame(box)
        comp.grid(row=1, column=0, columnspan=4, sticky="ew", pady=(8, 0))
        comp.columnconfigure(2, weight=1)
        for row, (name, desc, note) in enumerate(COMPONENTS):
            var = tk.BooleanVar(value=True)
            self.comp_vars[name] = var
            check = ttk.Checkbutton(comp, text=name, variable=var)
            check.grid(row=row, column=0, sticky="w")
            self.comp_checks[name] = check
            note_var = tk.StringVar(value=f"{desc}（{note}）")
            self.note_vars[name] = note_var
            ttk.Label(comp, textvariable=note_var, foreground="#555555",
                      font=("Microsoft YaHei UI", 8)).grid(
                row=row, column=1, sticky="w", padx=(8, 16))
            size = tk.StringVar(value="…")
            self.size_vars[name] = size
            ttk.Label(comp, textvariable=size, width=12, anchor="e").grid(
                row=row, column=2, sticky="e")

        ttk.Label(box, text="looks 包").grid(row=2, column=0, sticky="w", pady=(8, 0))
        self.bundle_entry = ttk.Entry(box, textvariable=self.bundle_path)
        self.bundle_entry.grid(row=2, column=1, sticky="ew", padx=6, pady=(8, 0))
        self._button(box, "选择…", self._pick_bundle).grid(
            row=2, column=2, columnspan=2, sticky="ew", pady=(8, 0))

    def _build_actions(self):
        box = ttk.LabelFrame(self.config, text="操作", padding=8)
        box.grid(row=3, column=0, sticky="ew", padx=10, pady=4)

        self._button(box, "开始执行", self.act_execute, width=16).grid(
            row=0, column=0, sticky="w", padx=4, pady=2)
        self._button(box, "只读诊断", self.act_diagnose, width=12).grid(
            row=0, column=1, padx=4, pady=2)
        self._button(box, "禁用（下次启动恢复）", self.act_disable, width=20).grid(
            row=0, column=2, padx=4, pady=2)
        self._button(box, "卸载并清理", self.act_cleanup, width=14).grid(
            row=0, column=3, padx=4, pady=2)

        ttk.Label(
            box,
            text="持久化操作会写 flash 并重启生效；临时安装会写 /setting/zvc 做运行期激活，"
                 "不写启动钩子，关机或重启后恢复。",
            foreground="#666666", font=("Microsoft YaHei UI", 8),
        ).grid(row=1, column=0, columnspan=4, sticky="w", pady=(6, 0))

    def _build_log(self):
        box = ttk.LabelFrame(self.root, text="日志", padding=6)
        box.grid(row=1, column=0, sticky="nsew", padx=10, pady=4)
        box.columnconfigure(0, weight=1)
        box.rowconfigure(0, weight=1)
        self.log = scrolledtext.ScrolledText(
            box, height=10, wrap="word", font=("Consolas", 9), state="disabled")
        self.log.grid(row=0, column=0, sticky="nsew")
        self.log.tag_configure("err", foreground="#b00020")
        self.log.tag_configure("ok", foreground="#0a7a2f")

    def _build_status(self):
        bar = ttk.Frame(self.root)
        bar.grid(row=2, column=0, sticky="ew", padx=10, pady=(0, 10))
        bar.columnconfigure(0, weight=1)
        ttk.Label(bar, textvariable=self.status, font=FONT).grid(row=0, column=0, sticky="w")

    def _button(self, parent, text, command, width=None):
        btn = ttk.Button(parent, text=text, command=command, width=width)
        self.buttons.append(btn)
        return btn

    # ---------- 文件选择 ----------
    def _pick_payload_dir(self):
        chosen = filedialog.askdirectory(initialdir=self.payload_dir.get() or str(ROOT))
        if chosen:
            self.payload_dir.set(chosen)
            candidate = Path(chosen) / ci.BUNDLE
            if candidate.is_file():
                self.bundle_path.set(str(candidate))
            self._refresh_sizes()

    def _pick_bundle(self):
        initial = Path(self.bundle_path.get()).parent
        chosen = filedialog.askopenfilename(
            initialdir=str(initial) if initial.is_dir() else str(ROOT),
            filetypes=[("ZVLOOK01 包", "*.bin"), ("所有文件", "*.*")],
        )
        if chosen:
            self.bundle_path.set(chosen)
            self._check_bundle_now()

    def _check_bundle_now(self):
        try:
            _, data, count, digest = self._load_bundle()
            self._append(f"looks 校验通过：{len(data)} 字节，{count} 条，CRC32 {digest:08x}\n", "ok")
            self.status.set(f"looks 包有效：{count} 条")
        except Exception as exc:  # 选择阶段只提示，不弹窗打断
            self._append(f"looks 校验失败：{exc}\n", "err")
            self.status.set("looks 包无效")

    def _refresh_sizes(self):
        directory = Path(self.payload_dir.get().strip() or ".")
        for name, var in self.size_vars.items():
            path = directory / name
            try:
                var.set(f"{path.stat().st_size:,} B")
            except OSError:
                var.set("缺失")

    # ---------- 状态联动 ----------
    def _channel_value(self):
        label = self.channel.get()
        for value, text in CHANNELS:
            if text == label:
                return value
        return CHANNELS[0][0]

    def _sync_channel(self):
        is_wifi = self._channel_value() == "wifi"
        state = "normal" if is_wifi else "disabled"
        for entry in (self.ip_entry, self.port_entry, self.timeout_entry):
            entry.configure(state=state)
        self.device_status.set("未检测")

    def _apply_mode(self):
        mode = self.mode.get()
        for value, _label, desc in MODES:
            if value == mode:
                self.mode_desc.set(desc)
                break
        full = mode == "full"
        temp = mode == "temp"
        for name, desc, note in COMPONENTS:
            var = self.comp_vars[name]
            check = self.comp_checks[name]
            if full or temp:
                # 运行期激活同样需要整套组件，只是不写启动钩子。
                optional = name == "libzvc_preload.so"
                enabled = full or not optional
                var.set(enabled)
                check.configure(state="normal" if enabled else "disabled")
                if enabled:
                    self.note_vars[name].set(f"{desc}（{note}）")
                else:
                    self.note_vars[name].set(f"{desc}（临时安装不写启动钩子）")
            else:
                var.set(name == ci.BUNDLE)
                check.configure(state="disabled")
                if name == ci.BUNDLE:
                    self.note_vars[name].set(f"{desc}（本模式必需，使用下方 looks 包）")
                else:
                    self.note_vars[name].set(f"{desc}（本模式不需要）")

    # ---------- 参数与校验 ----------
    def _args(self):
        return SimpleNamespace(
            transport=self._channel_value(),
            ip=self.ip.get().strip(),
            port=int(self.port.get() or 7777),
            timeout=float(self.timeout.get() or 60),
            expect_version=None,
            pmca_script=ROOT.parent / "Sony-PMCA-RE-master" / "pmca_control.py",
        )

    def _camera(self, args):
        if args.transport == "svc":
            return SvcCamera(args)
        if args.transport == "wifi" and not args.ip:
            raise RuntimeError("Wi-Fi Agent 通道需要填写相机 IP")
        return ci.camera_for(args)

    def _load_bundle(self):
        path = Path(self.bundle_path.get().strip())
        if not path.is_file():
            raise RuntimeError(f"looks 包不存在：{path}")
        data = path.read_bytes()
        count, digest = hot_import.check_bundle(data)
        return path, data, count, digest

    def _load_payloads(self, bundle=None):
        payloads = ci.read_payloads(Path(self.payload_dir.get().strip()))
        payloads[ci.BUNDLE] = bundle if bundle is not None else payloads[ci.BUNDLE]
        return payloads

    # ---------- 具体任务（在后台线程执行） ----------
    def task_detect(self):
        """只读检查设备与安装状态，不写任何文件。"""
        camera = self._camera(self._args())
        warnings = []
        probes = 0
        first = "未知设备"

        try:
            version = camera.shell("cat /version.txt 2>/dev/null || true").strip()
            probes += 1
        except Exception as exc:
            version = ""
            warnings.append(f"/version.txt 读取失败：{exc}")
        if version:
            first = version.splitlines()[0].strip()[:40] or "未知设备"
            print(f"[检测] 版本：{first}")
        else:
            print("[检测] 版本：未读到 /version.txt")
            if not warnings:
                warnings.append("/version.txt 为空")

        try:
            writable = camera.shell(
                "if [ -d /setting ] && [ -w /setting ]; then echo yes; else echo no; fi").strip()
            probes += 1
            if writable == "yes":
                print("[检测] /setting：可写")
            else:
                print("[检测] /setting：不可写")
                warnings.append("/setting 不可写，无法持久化安装")
        except Exception as exc:
            warnings.append(f"检查 /setting 失败：{exc}")

        loaded = False
        try:
            modules = camera.shell("cat /proc/modules")
            probes += 1
            loaded = any(line.startswith("zvc_fl4 ") for line in modules.splitlines())
            print(f"[检测] zvc_fl4 模块：{'已加载' if loaded else '未加载'}")
        except Exception as exc:
            warnings.append(f"读取 /proc/modules 失败：{exc}")

        present = []
        try:
            script = (
                f"for f in {' '.join(ci.FILES)}; do "
                f'if [ -e "{ci.DEVICE_DIR}/$f" ]; then echo "$f present"; '
                f'else echo "$f missing"; fi; done'
            )
            listing = camera.shell(script)
            probes += 1
            present = [line.split()[0] for line in listing.splitlines()
                       if line.endswith(" present")]
            missing = [name for name in ci.FILES if name not in present]
            print(f"[检测] 组件：{len(present)}/{len(ci.FILES)}")
            if missing:
                print(f"[检测] 缺失：{', '.join(missing)}")
                warnings.append("缺少组件：" + "、".join(missing))
        except Exception as exc:
            warnings.append(f"检查组件失败：{exc}")

        try:
            # grep 无匹配时退出码为 1；必须显式忽略，否则 Wi-Fi 通道会把“未启用”
            # 误判成命令失败（[exit=1] → CameraError: if failed）。
            hook = camera.shell(
                f"if [ -r {ci.PRELOAD} ]; then "
                f"grep -F {ci.quote(ci.PRELOAD_LINE.decode())} {ci.PRELOAD} || true; fi").strip()
            probes += 1
            if hook:
                print("[检测] 启动钩子：已启用")
            else:
                print("[检测] 启动钩子：未启用")
        except Exception as exc:
            warnings.append(f"检查启动钩子失败：{exc}")

        try:
            lock = camera.shell(
                f"if [ -d {ci.LOCK} ]; then echo present; else echo absent; fi").strip()
            probes += 1
            if lock == "present":
                print("[检测] 维护锁：存在")
                warnings.append("存在维护锁，可能有中断的操作")
            else:
                print("[检测] 维护锁：无")
        except Exception as exc:
            warnings.append(f"检查维护锁失败：{exc}")

        if probes == 0:
            raise RuntimeError("未检测到设备或通道不可用")

        summary = (f"{first}｜模块{'已加载' if loaded else '未加载'}"
                   f"｜组件 {len(present)}/{len(ci.FILES)}")
        if warnings:
            for item in warnings:
                print(f"[检测] 警告：{item}")
            summary += "（有警告）"
        self._detect_summary = summary
        return ("检测完成（有警告）：" if warnings else "检测完成：") + summary

    def task_install(self):
        args = self._args()
        _, bundle, count, digest = self._load_bundle()
        replace = self.comp_vars[ci.BUNDLE].get()
        skip_preload = not self.comp_vars["libzvc_preload.so"].get()
        payloads = self._load_payloads(bundle if replace else None)
        camera = self._camera(args)
        print(f"持久化安装：{count} 条 looks，CRC32 {digest:08x}，"
              f"覆盖设备 looks={replace}，启用启动钩子={not skip_preload}")
        persist.install(camera, payloads, replace_bundle=replace, skip_preload=skip_preload)
        return "持久化安装完成。请退出服务模式并重启相机。"

    def task_temp_install(self):
        """运行期激活：整套组件写入 /setting/zvc，不写启动钩子，仅本次开机生效。"""
        args = self._args()
        _, bundle, count, digest = self._load_bundle()
        replace = self.comp_vars[ci.BUNDLE].get()
        payloads = self._load_payloads(bundle if replace else None)
        camera = self._camera(args)
        if ci.preload_has_line(camera):
            raise RuntimeError(
                f"{ci.PRELOAD} 已含 zvc 自启动行，临时安装会变成开机自启；"
                "请先执行“卸载并清理”，或改用“持久化完整安装”。")
        print(f"临时安装（运行期激活）：{count} 条 looks，CRC32 {digest:08x}，"
              f"覆盖设备 looks={replace}，不写启动钩子")
        persist.install(camera, payloads, replace_bundle=replace, skip_preload=True)
        runtime.run(camera)
        return "临时安装完成：本次开机已生效；关机或重启后恢复原厂 UI。"

    def task_replace_bundle(self):
        args = self._args()
        path, bundle, count, digest = self._load_bundle()
        camera = self._camera(args)
        camera.check()
        camera.shell(f"busybox mkdir -p {ci.DEVICE_DIR}")
        target = f"{ci.DEVICE_DIR}/{ci.BUNDLE}"
        with ci.maintenance_lock(camera):
            old = camera.digest(target)
            camera.write_stage(bundle, target)
            camera.shell(f"busybox chmod 600 {ci.quote(target)}")
            camera.shell("sync")
            camera.verify(target, ci.md5(bundle))
        print(f"已写入 {target}：{len(bundle)} 字节，{count} 条，CRC32 {digest:08x}")
        print(f"原文件 MD5：{old or '（此前不存在）'}")
        return f"looks 已替换为 {path.name}；重启相机后生效。"

    def task_diagnose(self):
        camera = self._camera(self._args())
        report = persist.collect_diagnostics(camera)
        print(json.dumps(report, ensure_ascii=False, indent=2))
        return "诊断完成（只读，未写入设备）。"

    def task_disable(self):
        persist.disable(self._camera(self._args()))
        return "已禁用；相机下次启动恢复原厂 UI（文件仍保留）。"

    def task_cleanup(self):
        camera = self._camera(self._args())
        camera.check()
        report = ci.cleanup(camera)
        for path in report["removed"]:
            print(f"Removed {path}")
        if report["preload"]:
            print(f"Removed zvc line from {ci.PRELOAD}")
        if not report["removed"] and not report["preload"]:
            print("Nothing to clean.")
        return "卸载完成；重启后恢复原厂 UI。"

    # ---------- 动作包装 ----------
    def act_detect(self):
        if self.busy:
            return
        self._detect_pending = True
        self.device_status.set("检测中…")
        self._start(self.task_detect)

    def act_execute(self):
        mode = self.mode.get()
        if mode == "full":
            if not messagebox.askyesno(
                    "风险提示",
                    "即将把整套载荷持久化写入相机 /setting/zvc（flash），"
                    "并可能追加 /etc/ld.so.preload 启动钩子。\n\n"
                    "写入失败会自动回滚，但断电、拔线或强制结束仍可能导致相机无法启动。\n"
                    "请确认电量充足、通道稳定。\n\n继续？"):
                return
            if not messagebox.askyesno("再次确认", "再次确认：现在开始写入相机？"):
                return
            self._start(self.task_install)
        elif mode == "looks":
            if not messagebox.askyesno(
                    "风险提示",
                    "即将只覆盖设备上的 a7c_looks.bin（写 flash，重启后生效），"
                    "其余组件不动。\n\n写入中断可能导致 looks 文件损坏。\n\n继续？"):
                return
            if not messagebox.askyesno("再次确认", "再次确认：现在开始写入相机？"):
                return
            self._start(self.task_replace_bundle)
        else:
            if not messagebox.askyesno(
                    "风险提示",
                    "临时安装会向 /setting/zvc 写入整套组件（flash），但不写 "
                    "/etc/ld.so.preload，然后为本次开机激活。\n\n"
                    "无需重启即可生效；关机或重启后恢复原厂 UI。"
                    "写入失败会自动回滚，但断电或拔线仍可能损坏文件。\n\n继续？"):
                return
            if not messagebox.askyesno("再次确认", "再次确认：现在开始写入相机？"):
                return
            self._start(self.task_temp_install)

    def act_diagnose(self):
        self._start(self.task_diagnose)

    def act_disable(self):
        self._start(self.task_disable,
                    "禁用后下次启动恢复原厂 UI，已安装文件保留。\n继续？")

    def act_cleanup(self):
        self._start(self.task_cleanup,
                    "将从 /setting/zvc 删除全部安装内容并移除 ld.so.preload 行。\n继续？")

    # ---------- 后台执行与日志 ----------
    def _start(self, fn, confirm=None):
        if self.busy:
            return
        if confirm and not messagebox.askyesno("请确认", confirm):
            return
        self._set_busy(True)
        self.status.set("执行中…")
        self._append("\n" + "-" * 60 + "\n")
        writer = _QueueWriter(self.q)

        def work():
            try:
                with contextlib.redirect_stdout(writer), contextlib.redirect_stderr(writer):
                    result = fn()
                self.q.put(("ok", result))
            except BaseException as exc:  # 包含 SystemExit，确保按钮与状态一定能恢复
                if not isinstance(exc, Exception):
                    exc = RuntimeError(f"{type(exc).__name__}: {exc}")
                self.q.put(("err", exc))

        threading.Thread(target=work, daemon=True).start()

    def _set_busy(self, busy):
        self.busy = busy
        state = "disabled" if busy else "normal"
        for btn in self.buttons:
            btn.configure(state=state)

    def _poll(self):
        try:
            while True:
                kind, payload = self.q.get_nowait()
                if kind == "log":
                    self._append(payload)
                elif kind == "ok":
                    if self._detect_pending:
                        self._detect_pending = False
                        self.device_status.set(self._detect_summary or "检测完成")
                        self._detect_summary = None
                    self._append(f"完成：{payload}\n", "ok")
                    self.status.set(payload)
                    self._set_busy(False)
                elif kind == "err":
                    if self._detect_pending:
                        self._detect_pending = False
                        self._detect_summary = None
                        self.device_status.set("检测失败")
                    self._append(f"失败：{type(payload).__name__}: {payload}\n", "err")
                    self.status.set("失败")
                    self._set_busy(False)
                    messagebox.showerror("操作失败", f"{type(payload).__name__}: {payload}")
        except queue.Empty:
            pass
        self.root.after(100, self._poll)

    def _append(self, text, tag=None):
        self.log.configure(state="normal")
        self.log.insert("end", text, tag or ())
        self.log.see("end")
        self.log.configure(state="disabled")


class _QueueWriter:
    """把后台线程的 print 输出转成队列消息。"""

    def __init__(self, q):
        self.q = q

    def write(self, text):
        if text:
            self.q.put(("log", text))

    def flush(self):
        pass


def main():
    root = tk.Tk()
    try:
        ttk.Style().theme_use("vista")
    except tk.TclError:
        pass
    InstallerApp(root)
    root.mainloop()


if __name__ == "__main__":
    main()
