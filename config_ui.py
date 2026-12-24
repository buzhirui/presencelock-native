#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
摄像头 Presence 锁屏 - 可视化配置界面（tkinter，Python 标准库，无额外依赖）

用法:
  python config_ui.py                 # 打开配置窗口，保存后可直接启动监控
  config.bat                          # 双击打开

也可由 presence_lock.py 在运行时按 O 调起，保存后立即热应用到正在运行的监控。
配置统一保存在同目录 config.json；命令行参数优先级高于配置文件。
"""

import os
import subprocess
import sys
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from presence_lock import (  # noqa: E402
    CONFIG_PATH, DEFAULT_CONFIG, DETECTOR_META,
    app_dir, is_frozen, list_camera_devices, load_config, save_config,
)

SCRIPT_DIR = app_dir()


def _launch_monitor(inspect: bool = False) -> None:
    """启动监控进程；打包模式下直接调用同目录对应的 exe。"""
    if is_frozen():
        name = "PresenceLockInspect.exe" if inspect else "PresenceLock.exe"
        target = os.path.join(SCRIPT_DIR, name)
        if os.path.isfile(target):
            subprocess.Popen([target], cwd=SCRIPT_DIR)
            return
        cmd = [sys.executable] + (["--inspect"] if inspect else [])
    else:
        cmd = [sys.executable, os.path.join(SCRIPT_DIR, "presence_lock.py")]
        if inspect:
            cmd.append("--inspect")
    subprocess.Popen(cmd, cwd=SCRIPT_DIR)
FONT = ("Microsoft YaHei UI", 10)
FONT_SMALL = ("Microsoft YaHei UI", 9)
FONT_TITLE = ("Microsoft YaHei UI", 13, "bold")


def _section(parent, title: str):
    box = ttk.LabelFrame(parent, text=title, padding=(12, 10, 12, 12))
    box.pack(fill="x", padx=14, pady=(0, 10))
    return box


def _camera_value(spec: str, devices) -> str:
    """把 config 里的摄像头编号/名称映射到下拉框选项。"""
    low = str(spec).strip().lower()
    for idx, name in devices:
        text = f"#{idx}  {name}"
        if low == str(idx) or low == name.lower() or low in name.lower():
            return text
    return f"#{spec}" if spec else ""


def _parse_camera_choice(text: str) -> str:
    text = text.strip()
    if text.startswith("#"):
        head = text[1:].split(" ", 1)[0].strip()
        if head.isdigit():
            return head
    return text


def open_config_window(initial=None, devices=None, on_apply=None, standalone=False):
    """显示配置窗口。

    on_apply: 传入时进入「热更新」模式，保存后调用 on_apply(new_cfg) 并关闭窗口。
    standalone: 传入 True 时显示「保存并启动监控 / 观察模式」按钮。
    """
    cfg = load_config(CONFIG_PATH)
    if initial:
        cfg.update({k: v for k, v in initial.items() if k in DEFAULT_CONFIG})
    if devices is None:
        devices = list_camera_devices()

    root = tk.Tk()
    root.title("摄像头 Presence 锁屏 - 可视化配置")
    screen_h = root.winfo_screenheight()
    root.geometry(f"640x{min(1020, max(700, screen_h - 90))}")
    root.minsize(620, 560)
    try:
        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure("TLabelFrame.Label", font=("Microsoft YaHei UI", 10, "bold"),
                        foreground="#1f5f99")
        style.configure("TButton", font=FONT)
        style.configure("TCheckbutton", font=FONT)
        style.configure("TRadiobutton", font=FONT)
        style.configure("TLabel", font=FONT)
    except Exception:
        pass

    # 顶部标题与说明
    header = tk.Frame(root, bg="#1f5f99", height=52)
    header.pack(side="top", fill="x")
    header.pack_propagate(False)
    tk.Label(header, text="摄像头 Presence 锁屏 · 可视化配置",
             font=FONT_TITLE, fg="white", bg="#1f5f99").pack(side="left", padx=16)
    tk.Label(header, text="配置保存在 config.json", font=FONT_SMALL,
             fg="#d6e8f7", bg="#1f5f99").pack(side="right", padx=16)

    # 可滚动内容区 + 固定在底部的操作栏
    scroller = tk.Canvas(root, highlightthickness=0, bg="#f4f6f8", height=1)
    scrollbar = ttk.Scrollbar(root, orient="vertical", command=scroller.yview)
    scroller.configure(yscrollcommand=scrollbar.set)
    scrollbar.pack(side="right", fill="y")
    scroller.pack(side="left", fill="both", expand=True)
    body = ttk.Frame(scroller)
    win_id = scroller.create_window((0, 0), window=body, anchor="nw")
    body.bind("<Configure>", lambda _: scroller.configure(scrollregion=scroller.bbox("all")))
    scroller.bind("<Configure>", lambda e: scroller.itemconfigure(win_id, width=e.width))

    # ---------------- 1. 摄像头 ----------------
    sec_cam = _section(body, "1. 摄像头")
    cam_opts = [f"#{idx}  {name}" for idx, name in devices]
    if not cam_opts:
        cam_opts = ["3", "0", "1", "2"]
    cam_var = tk.StringVar(value=_camera_value(cfg["camera"], devices) or cam_opts[0])
    cam_combo = ttk.Combobox(sec_cam, textvariable=cam_var, values=cam_opts,
                             font=FONT, state="normal", width=52)
    cam_combo.pack(fill="x")
    ttk.Label(sec_cam, text="固定使用该设备；可直接输入编号或名称关键字，重连不会切换到其他摄像头",
              font=FONT_SMALL, foreground="#666666").pack(anchor="w", pady=(4, 0))

    # ---------------- 2. 锁屏与采样 ----------------
    sec_time = _section(body, "2. 锁屏阈值与采样间隔")
    row = ttk.Frame(sec_time)
    row.pack(fill="x")
    ttk.Label(row, text="持续无人多少秒后锁屏：").pack(side="left")
    timeout_var = tk.IntVar(value=int(round(float(cfg["timeout"]))))
    timeout_spin = ttk.Spinbox(row, from_=1, to=600, textvariable=timeout_var,
                               width=7, font=FONT)
    timeout_spin.pack(side="left", padx=6)
    ttk.Label(row, text="秒").pack(side="left")
    timeout_scale = tk.Scale(sec_time, from_=5, to=120, orient="horizontal",
                             variable=timeout_var, showvalue=False,
                             length=550, sliderlength=16, bg="#f4f6f8",
                             highlightthickness=0)
    timeout_scale.pack(fill="x", pady=(6, 2))

    sep = ttk.Separator(sec_time, orient="horizontal")
    sep.pack(fill="x", pady=8)

    interval_auto = tk.BooleanVar(value=cfg["interval"] is None)
    interval_var = tk.DoubleVar(value=0.0 if cfg["interval"] is None else float(cfg["interval"]))
    ttk.Radiobutton(sec_time, text="自动（调试模式全速，实际使用每 1 秒检测一次）",
                    variable=interval_auto, value=True).pack(anchor="w")
    row2 = ttk.Frame(sec_time)
    row2.pack(fill="x", pady=(4, 0))
    ttk.Radiobutton(row2, text="自定义间隔：", variable=interval_auto,
                    value=False).pack(side="left")
    interval_spin = ttk.Spinbox(row2, from_=0, to=60, increment=0.1,
                                textvariable=interval_var, width=7, font=FONT)
    interval_spin.pack(side="left", padx=4)
    ttk.Label(row2, text="秒（0 = 全速）", font=FONT_SMALL).pack(side="left")
    quick = ttk.Frame(sec_time)
    quick.pack(anchor="w", pady=(6, 0))
    ttk.Label(quick, text="快捷：", font=FONT_SMALL).pack(side="left")
    for label, val in [("全速", 0.0), ("0.5s", 0.5), ("1s", 1.0), ("2s", 2.0), ("5s", 5.0)]:
        ttk.Button(quick, text=label, width=6,
                   command=lambda v=val: (interval_auto.set(False), interval_var.set(v))
                   ).pack(side="left", padx=3)

    # ---------------- 3. 判定与检测器 ----------------
    sec_det = _section(body, "3. 判定规则与检测器（YOLO + 任一传统检测器 = 有人）")
    row = ttk.Frame(sec_det)
    row.pack(fill="x")
    ttk.Label(row, text="YOLO 置信度阈值：").pack(side="left")
    yolo_var = tk.DoubleVar(value=float(cfg["yolo_conf"]))
    yolo_lbl = ttk.Label(row, text=f"{yolo_var.get():.2f}", width=5, foreground="#1f5f99")
    yolo_lbl.pack(side="left")
    ttk.Label(row, text="（越高越保守，低于此分数不算检出）",
              font=FONT_SMALL, foreground="#666666").pack(side="left")
    yolo_scale = tk.Scale(sec_det, from_=0.10, to=0.95, resolution=0.05,
                          orient="horizontal", variable=yolo_var, showvalue=False,
                          length=550, sliderlength=16, bg="#f4f6f8",
                          highlightthickness=0,
                          command=lambda _: yolo_lbl.config(text=f"{yolo_var.get():.2f}"))
    yolo_scale.pack(fill="x", pady=(4, 6))

    row = ttk.Frame(sec_det)
    row.pack(fill="x")
    ttk.Label(row, text="Haar 严格度 minNeighbors：").pack(side="left")
    nb_var = tk.IntVar(value=int(cfg["min_neighbors"]))
    nb_lbl = ttk.Label(row, text=str(nb_var.get()), width=4, foreground="#1f5f99")
    nb_lbl.pack(side="left")
    ttk.Label(row, text="（1 最灵敏，8 最严格）", font=FONT_SMALL,
              foreground="#666666").pack(side="left")
    nb_scale = tk.Scale(sec_det, from_=1, to=8, orient="horizontal",
                        variable=nb_var, showvalue=False, length=550,
                        sliderlength=16, bg="#f4f6f8", highlightthickness=0,
                        command=lambda _: nb_lbl.config(text=str(nb_var.get())))
    nb_scale.pack(fill="x", pady=(4, 8))

    det_vars = {}
    det_grid = ttk.Frame(sec_det)
    det_grid.pack(fill="x")
    flags = cfg.get("detectors") or DEFAULT_CONFIG["detectors"]
    for i, (key, label, _) in enumerate(DETECTOR_META):
        v = tk.BooleanVar(value=bool(flags.get(key, True)))
        det_vars[key] = v
        hint = "（必需）" if key == "YOLO" else ("（易误检，不建议）" if key == "BODY" else "")
        ttk.Checkbutton(det_grid, text=f"{label}{hint}", variable=v).grid(
            row=i // 2, column=i % 2, sticky="w", padx=(0, 12), pady=3)
    ttk.Label(sec_det, text="说明：YOLO 识别侧身/背对；传统检测器作第二道确认以抑制误报。",
              font=FONT_SMALL, foreground="#666666").pack(anchor="w", pady=(6, 0))

    # ---------------- 4. 运行方式 ----------------
    sec_run = _section(body, "4. 运行方式")
    inspect_var = tk.BooleanVar(value=bool(cfg["inspect"]))
    preview_var = tk.BooleanVar(value=not bool(cfg["no_preview"]))
    dry_var = tk.BooleanVar(value=bool(cfg["dry_run"]))
    debug_var = tk.BooleanVar(value=bool(cfg["debug"]))
    ttk.Checkbutton(sec_run, text="观察模式（暂停锁屏，全速检测，方便调试）",
                    variable=inspect_var).pack(anchor="w", pady=2)
    ttk.Checkbutton(sec_run, text="显示实时调试窗口（取消勾选则纯后台运行）",
                    variable=preview_var).pack(anchor="w", pady=2)
    ttk.Checkbutton(sec_run, text="DRY-RUN 安全测试（到时间只打印日志，不真正锁屏）",
                    variable=dry_var).pack(anchor="w", pady=2)
    ttk.Checkbutton(sec_run, text="输出详细控制台日志",
                    variable=debug_var).pack(anchor="w", pady=2)

    # ---------------- 5. 漏检留样 ----------------
    sec_sample = _section(body, "5. 漏检留样（键鼠有动作但判无人时自动保存）")
    samples_var = tk.BooleanVar(value=bool(cfg["samples"]))
    ttk.Checkbutton(sec_sample, text="启用留样（原图 + 标注图 + samples.jsonl）",
                    variable=samples_var).pack(anchor="w", pady=(0, 6))
    dir_row = ttk.Frame(sec_sample)
    dir_row.pack(fill="x")
    ttk.Label(dir_row, text="保存目录：").pack(side="left")
    sample_dir_var = tk.StringVar(value=str(cfg["sample_dir"]))
    ttk.Entry(dir_row, textvariable=sample_dir_var, font=FONT).pack(
        side="left", fill="x", expand=True, padx=4)
    ttk.Button(dir_row, text="浏览...", width=8,
               command=lambda: sample_dir_var.set(
                   filedialog.askdirectory(title="选择留样目录") or sample_dir_var.get())
               ).pack(side="left")
    input_row = ttk.Frame(sec_sample)
    input_row.pack(fill="x", pady=(6, 0))
    ttk.Label(input_row, text="键鼠输入视为「肯定有人」的时间窗口：").pack(side="left")
    input_var = tk.DoubleVar(value=float(cfg["input_window"]))
    ttk.Spinbox(input_row, from_=0.1, to=30, increment=0.5,
                textvariable=input_var, width=7, font=FONT).pack(side="left", padx=4)
    ttk.Label(input_row, text="秒", font=FONT_SMALL).pack(side="left")

    def collect() -> dict:
        iv = None if interval_auto.get() else max(0.0, float(interval_var.get()))
        return {
            "camera": _parse_camera_choice(cam_var.get()),
            "timeout": max(1.0, float(timeout_var.get())),
            "interval": iv,
            "yolo_conf": round(max(0.1, min(0.95, float(yolo_var.get()))), 2),
            "min_neighbors": max(1, min(8, int(nb_var.get()))),
            "detectors": {k: bool(v.get()) for k, v in det_vars.items()},
            "inspect": bool(inspect_var.get()),
            "no_preview": not bool(preview_var.get()),
            "dry_run": bool(dry_var.get()),
            "debug": bool(debug_var.get()),
            "input_window": max(0.1, float(input_var.get())),
            "samples": bool(samples_var.get()),
            "sample_dir": sample_dir_var.get().strip() or "E:/presence_lock_samples",
        }

    def load_vars(c):
        cam_var.set(_camera_value(c["camera"], devices) or cam_opts[0])
        timeout_var.set(int(round(float(c["timeout"]))))
        interval_auto.set(c["interval"] is None)
        interval_var.set(0.0 if c["interval"] is None else float(c["interval"]))
        yolo_var.set(float(c["yolo_conf"]))
        yolo_lbl.config(text=f"{yolo_var.get():.2f}")
        nb_var.set(int(c["min_neighbors"]))
        nb_lbl.config(text=str(nb_var.get()))
        for k, v in det_vars.items():
            v.set(bool(c["detectors"].get(k, True)))
        inspect_var.set(bool(c["inspect"]))
        preview_var.set(not bool(c["no_preview"]))
        dry_var.set(bool(c["dry_run"]))
        debug_var.set(bool(c["debug"]))
        samples_var.set(bool(c["samples"]))
        sample_dir_var.set(str(c["sample_dir"]))
        input_var.set(float(c["input_window"]))

    def do_save(action="save"):
        try:
            new_cfg = collect()
        except (ValueError, tk.TclError) as exc:
            messagebox.showerror("输入有误", f"请检查数值输入：{exc}", parent=root)
            return
        final = save_config(new_cfg, CONFIG_PATH)
        if on_apply is not None:
            root.destroy()
            on_apply(final)
            return
        if action == "start":
            root.destroy()
            _launch_monitor(False)
        elif action == "inspect":
            root.destroy()
            _launch_monitor(True)
        else:
            messagebox.showinfo("已保存", "配置已保存到 config.json，下次启动时生效。",
                                parent=root)

    # ---------------- 底部按钮 ----------------
    scroller.bind_all("<MouseWheel>",
                      lambda e: scroller.yview_scroll(-1 * (e.delta // 120), "units"))
    footer = ttk.Frame(root, padding=(14, 4, 14, 12))
    footer.pack(side="bottom", fill="x")
    if on_apply is not None:
        ttk.Button(footer, text="保存并立即应用", width=18,
                   command=lambda: do_save("save")).pack(side="right", padx=5)
        ttk.Button(footer, text="恢复默认", width=12,
                   command=lambda: load_vars(DEFAULT_CONFIG)).pack(side="right", padx=5)
        ttk.Button(footer, text="取消", width=10,
                   command=root.destroy).pack(side="right", padx=5)
        ttk.Label(footer, text="修改期间监控画面会暂停，关闭窗口后自动继续",
                  font=FONT_SMALL, foreground="#666666").pack(side="left")
    else:
        ttk.Button(footer, text="保存并启动监控", width=18,
                   command=lambda: do_save("start")).pack(side="right", padx=5)
        ttk.Button(footer, text="保存并进入观察模式", width=20,
                   command=lambda: do_save("inspect")).pack(side="right", padx=5)
        ttk.Button(footer, text="仅保存配置", width=13,
                   command=lambda: do_save("save")).pack(side="right", padx=5)
        ttk.Button(footer, text="恢复默认", width=10,
                   command=lambda: load_vars(DEFAULT_CONFIG)).pack(side="right", padx=5)
        ttk.Button(footer, text="取消", width=8,
                   command=root.destroy).pack(side="right", padx=5)

    # 按 上→下→右→中 的顺序重新 pack，保证底栏占满整行、滚动区自适应剩余宽度
    for widget in (scroller, scrollbar, footer):
        widget.pack_forget()
    header.pack(side="top", fill="x")
    footer.pack(side="bottom", fill="x")
    scrollbar.pack(side="right", fill="y")
    scroller.pack(side="left", fill="both", expand=True)

    root.mainloop()


if __name__ == "__main__":
    open_config_window(standalone=True)
