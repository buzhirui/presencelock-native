#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""PresenceLock 单窗口主界面 + 托盘常驻 + 漏检留样学习。

生命周期:
  - 主界面右上角 Windows 默认 ×（WM_DELETE_WINDOW）：隐藏窗口到托盘，
    强制关闭实时调试，监控继续按采样间隔运行。
  - 托盘常驻，右键菜单三项：打开主界面 / 开关存在检测 / 退出。
    只有「退出」才停止监控、释放摄像头、移除托盘图标。
  - 开机自启（--tray）静默进托盘常驻监控，默认不开调试、不弹主界面。
  - 实时调试状态永不写入 config.json；每次打开主界面都是 Off。

取帧模型:
  - 全局只有一个监控线程/一个摄像头句柄；调试 Off 按采样间隔刷新画面（无框），
    调试 On 临时切全速并叠加 YOLO/Haar 检测框与命中统计，绝不开第二个摄像头。
"""

import ctypes
import json
import os
import queue
import sys
import threading
import time
import tkinter as tk
import winreg
from collections import deque
from ctypes import wintypes
from tkinter import filedialog, messagebox, ttk

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageTk

from presence_lock import (
    CONFIG_PATH, DEFAULT_CONFIG, DETECTOR_META, VIDEO_H, VIDEO_W,
    MissedSampleCollector, PersonDetector, app_dir, is_frozen,
    is_workstation_locked, list_camera_devices, load_config,
    lock_workstation, open_camera, resolve_camera, resource_dir,
    save_config, seconds_since_input,
)
from sample_learning import learn_from_samples, review_samples, sample_stats
from tray_icon import TrayIcon

# ------------------------------------------------------------------ 外观
BG = "#f4f6f9"
SIDEBAR = "#eceff4"
CARD = "#ffffff"
BORDER = "#e3e7ee"
TEXT = "#1f2937"
MUTED = "#6b7280"
BLUE = "#2563eb"
BLUE_SOFT = "#eff6ff"
GREEN = "#16a34a"
GREEN_SOFT = "#ecfdf5"
AMBER = "#d97706"
AMBER_SOFT = "#fffbeb"
RED = "#dc2626"
RED_SOFT = "#fef2f2"
FONT = ("Microsoft YaHei UI", 10)
FONT_SMALL = ("Microsoft YaHei UI", 9)
FONT_TITLE = ("Microsoft YaHei UI", 14, "bold")
FONT_BIG = ("Microsoft YaHei UI", 16, "bold")

# 监视框与摄像头 640x480 保持 4:3，避免深色框被拉成扁宽条
MON_W, MON_H = 400, 300
SLIDER_W = 260
SWITCH_W, SWITCH_H = 40, 22

RUN_REG_KEY = r"Software\Microsoft\Windows\CurrentVersion\Run"
RUN_VALUE = "PresenceLock"

# ------------------------------------------------------------------ 系统辅助

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.CreateMutexW.argtypes = [wintypes.LPVOID, wintypes.BOOL, wintypes.LPCWSTR]
kernel32.CreateMutexW.restype = wintypes.HANDLE
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowW.restype = wintypes.HWND
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.ShowWindow.restype = wintypes.BOOL
user32.SetForegroundWindow.argtypes = [wintypes.HWND]
user32.SetForegroundWindow.restype = wintypes.BOOL


def acquire_single_instance() -> bool:
    """已运行则唤起已有主界面并返回 False。"""
    kernel32.CreateMutexW(None, False, "Local\\PresenceLock_SingleInstance")
    if ctypes.get_last_error() != 183:  # ERROR_ALREADY_EXISTS
        return True
    hwnd = user32.FindWindowW(None, "PresenceLock")
    if hwnd:
        user32.ShowWindow(hwnd, 9)  # SW_RESTORE
        user32.SetForegroundWindow(hwnd)
    return False


def autostart_command() -> str:
    if is_frozen():
        return f'"{os.path.abspath(sys.executable)}" --tray'
    pyw = sys.executable.lower().replace("python.exe", "pythonw.exe")
    if not os.path.isfile(pyw):
        pyw = sys.executable
    return f'"{pyw}" "{os.path.abspath(__file__)}" --tray'


def is_autostart_enabled() -> bool:
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, RUN_REG_KEY) as key:
            val, _ = winreg.QueryValueEx(key, RUN_VALUE)
            return bool(val)
    except OSError:
        return False


def set_autostart(enabled: bool) -> None:
    try:
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, RUN_REG_KEY) as key:
            if enabled:
                winreg.SetValueEx(key, RUN_VALUE, 0, winreg.REG_SZ, autostart_command())
            else:
                try:
                    winreg.DeleteValue(key, RUN_VALUE)
                except FileNotFoundError:
                    pass
    except OSError as exc:
        print(f"[WARN] 写入开机自启失败: {exc}", flush=True)


def tray_icon_path() -> str:
    for base in (resource_dir(), app_dir()):
        p = os.path.join(base, "app_icon.ico")
        if os.path.isfile(p):
            return p
    return ""


# ------------------------------------------------------------------ UI 小组件


class ToggleSwitch(tk.Canvas):
    """自绘胶囊滑动开关，替代粗糙的原生按钮。"""

    def __init__(self, parent, get_state, on_change, width=SWITCH_W, height=SWITCH_H,
                 on_color=BLUE):
        super().__init__(parent, width=width, height=height, bg=parent["bg"],
                         highlightthickness=0, bd=0, cursor="hand2")
        self.get_state = get_state
        self.on_change = on_change
        self.on_color = on_color
        self.w = width
        self.h = height
        self.bind("<Button-1>", self._click)
        self.refresh()

    def _pill(self, x1, y1, x2, y2, color):
        r = (y2 - y1) / 2.0
        self.create_rectangle(x1 + r, y1, x2 - r, y2, fill=color, outline="")
        self.create_oval(x1, y1, x1 + 2 * r, y2, fill=color, outline="")
        self.create_oval(x2 - 2 * r, y1, x2, y2, fill=color, outline="")

    def _click(self, _):
        self.on_change(not bool(self.get_state()))
        self.refresh()

    def refresh(self):
        self.delete("all")
        on = bool(self.get_state())
        color = self.on_color if on else "#cbd5e1"
        self._pill(1, 1, self.w - 1, self.h - 1, color)
        pad = 3
        d = self.h - 2 * pad
        cx = (self.w - pad - d) if on else pad
        self.create_oval(cx, pad, cx + d, pad + d, fill="#ffffff", outline="")


def toggle_button(parent, get_state, on_change, on_color=BLUE):
    return ToggleSwitch(parent, get_state, on_change, on_color=on_color)


class FineSlider(tk.Canvas):
    """细轨道 + 圆形滑块的紧凑滑条，可拖动或点击跳转。"""

    def __init__(self, parent, from_, to, resolution, variable,
                 width=SLIDER_W, height=22):
        super().__init__(parent, width=width, height=height, bg=parent["bg"],
                         highlightthickness=0, bd=0, cursor="hand2")
        self.from_ = float(from_)
        self.to = float(to)
        self.res = float(resolution)
        self.var = variable
        self.w = width
        self.h = height
        self.pad = 8
        self.var.trace_add("write", lambda *_: self._draw())
        self.bind("<ButtonPress-1>", self._press)
        self.bind("<B1-Motion>", self._drag)
        self._draw()

    def _value_from_x(self, x):
        span = max(1.0, self.w - 2 * self.pad)
        ratio = min(1.0, max(0.0, (x - self.pad) / span))
        raw = self.from_ + ratio * (self.to - self.from_)
        v = round(raw / self.res) * self.res
        return round(min(self.to, max(self.from_, v)), 6)

    def _press(self, event):
        self.var.set(self._value_from_x(event.x))
        self.bind("<B1-Motion>", self._drag)

    def _drag(self, event):
        self.var.set(self._value_from_x(event.x))

    def _draw(self):
        self.delete("all")
        try:
            val = float(self.var.get())
        except (ValueError, tk.TclError):
            val = self.from_
        ratio = min(1.0, max(0.0, (val - self.from_) / max(1e-6, self.to - self.from_)))
        y = self.h / 2.0
        track_h = 4
        x0, x1 = self.pad, self.w - self.pad
        px = x0 + ratio * (x1 - x0)
        # 细轨道
        self.create_rectangle(x0, y - track_h / 2, x1, y + track_h / 2,
                              fill="#e5e7eb", outline="")
        self.create_oval(x0 - track_h / 2, y - track_h / 2,
                         x0 + track_h / 2, y + track_h / 2,
                         fill="#e5e7eb", outline="")
        self.create_oval(x1 - track_h / 2, y - track_h / 2,
                         x1 + track_h / 2, y + track_h / 2,
                         fill="#e5e7eb", outline="")
        if px > x0 + 1:
            self.create_rectangle(x0, y - track_h / 2, px, y + track_h / 2,
                                  fill=BLUE, outline="")
            self.create_oval(x0 - track_h / 2, y - track_h / 2,
                             x0 + track_h / 2, y + track_h / 2,
                             fill=BLUE, outline="")
        # 圆形滑块
        r = 7
        self.create_oval(px - r, y - r, px + r, y + r,
                         fill="#ffffff", outline=BLUE, width=2)


def card(parent, **kw):
    return tk.Frame(parent, bg=CARD, highlightbackground=BORDER,
                    highlightthickness=1, **kw)


def row(parent, left, right=None, **kw):
    f = tk.Frame(parent, bg=kw.pop("bg", CARD))
    f.pack(fill="x", **kw)
    tk.Label(f, text=left, font=FONT, bg=f["bg"], fg=TEXT).pack(side="left")
    if right is not None:
        tk.Label(f, text=right, font=FONT, bg=f["bg"], fg=MUTED).pack(side="right")
    return f


def separator(parent, bg=CARD):
    f = tk.Frame(parent, bg=BORDER, height=1)
    f.pack(fill="x", pady=10)
    return f


def slider_row(parent, label, from_, to, resolution, get_value, fmt, on_change=None):
    top = tk.Frame(parent, bg=CARD)
    top.pack(fill="x")
    tk.Label(top, text=label, font=FONT, bg=CARD, fg=TEXT).pack(side="left")
    val_lbl = tk.Label(top, text=fmt(get_value()), font=FONT, bg=CARD, fg=BLUE)
    val_lbl.pack(side="right")
    var = tk.DoubleVar(value=float(get_value()))

    def changed():
        v = float(var.get())
        val_lbl.config(text=fmt(v))
        if on_change:
            on_change(v)

    var.trace_add("write", lambda *_: changed())
    sc = FineSlider(parent, from_, to, resolution, var, width=SLIDER_W)
    sc.pack(anchor="w", pady=(4, 2))
    return var, val_lbl


# ------------------------------------------------------------------ 主应用


class PresenceLockApp:
    def __init__(self, start_hidden: bool = False, startup_delay: bool = False):
        self.cfg = load_config()
        self.devices = list_camera_devices()
        self.device_names = dict(self.devices)
        self.start_hidden = start_hidden
        self.startup_delay = startup_delay and start_hidden

        self.cam_index = resolve_camera(str(self.cfg["camera"]), self.devices)
        self.detector = PersonDetector(
            min_neighbors=max(1, min(8, int(self.cfg["min_neighbors"]))),
            use_hog=bool(self.cfg["detectors"].get("BODY")),
            yolo_conf=max(0.1, min(0.95, float(self.cfg["yolo_conf"]))),
        )
        for d in self.detector.detectors:
            if d["key"] in self.cfg["detectors"]:
                d["enabled"] = bool(self.cfg["detectors"][d["key"]]) and (
                    d["key"] != "YOLO" or d["yolo"] is not None)

        self.enabled = bool(self.cfg.get("enabled", True))
        self.inspect = bool(self.cfg.get("inspect", False))
        self.debug_on = False  # 永不持久化
        self.window_visible = not start_hidden
        self.stop_event = threading.Event()
        self.cam_lock = threading.Lock()
        self.cap = None
        self.collector = None
        self.state_lock = threading.Lock()
        self.snap = {
            "frame": None, "frame_no": 0, "boxes": [], "counts": {}, "scores": {},
            "stable": False, "person": False, "dual_ready": False, "gate": "等待首帧",
            "remaining": float(self.cfg["timeout"]), "absent_sec": 0.0,
            "fps": 0.0, "detect_ms": 0.0, "camera_error": "", "locked": False,
            "sample_count": 0, "sample_label": "",
        }
        self.learn_result = None
        self.learn_progress = ""
        self.ui_queue = queue.Queue()
        self.learning = False
        self.cancel_learn = threading.Event()
        self.samples_since_learn = 0
        self.tray = None
        self._img_cache = (None, None)  # (frame_no, ImageTk.PhotoImage)
        self._last_stats = 0.0
        self._nav = "main"

        self._init_collector()
        self._build_ui()
        self._init_tray()
        self.root.after(80, self._tick)
        threading.Thread(target=self._monitor_loop, name="PresenceLockMonitor",
                         daemon=True).start()

    # ------------------------------------------------------------ 采集与配置

    def _init_collector(self):
        sample_dir = str(self.cfg.get("sample_dir") or "E:/presence_lock_samples")
        if self.cfg.get("samples", True):
            try:
                self.collector = MissedSampleCollector(sample_dir)
                with self.state_lock:
                    self.snap["sample_count"] = self.collector.count
            except OSError as exc:
                self.collector = None
                print(f"[WARN] 无法创建留样目录 {sample_dir}: {exc}", flush=True)
        else:
            self.collector = None

    def _set_camera_error(self, text: str):
        with self.state_lock:
            self.snap["camera_error"] = text

    def _reopen_camera(self):
        with self.cam_lock:
            if self.cap is not None:
                self.cap.release()
                self.cap = None
            if self.cam_index is None:
                self._set_camera_error("未找到 #3 Integrated Camera，请在设置中选择摄像头")
                return
            self.cap = open_camera(self.cam_index, VIDEO_W, VIDEO_H)
            if self.cap is None:
                self._set_camera_error(f"摄像头 #{self.cam_index} 无法读取，请确认未被其他窗口占用")
            else:
                self._set_camera_error("")

    def apply_config(self, changes: dict, save: bool = True):
        """热应用配置；调试开关不在这条路径上。"""
        merged = dict(self.cfg)
        merged.update(changes)
        if save:
            self.cfg = save_config(changes, CONFIG_PATH)
        else:
            self.cfg = merged
        c = self.cfg

        old_index = self.cam_index
        self.cam_index = resolve_camera(str(c["camera"]), self.devices)
        cam_changed = self.cam_index != old_index

        self.detector.yolo_conf = max(0.1, min(0.95, float(c["yolo_conf"])))
        self.detector.min_neighbors = max(1, min(8, int(c["min_neighbors"])))
        for d in self.detector.detectors:
            if d["key"] in (c.get("detectors") or {}):
                d["enabled"] = bool(c["detectors"][d["key"]]) and (
                    d["key"] != "YOLO" or d["yolo"] is not None)
        self.inspect = bool(c["inspect"])
        if ("samples" in changes or "sample_dir" in changes):
            self._init_collector()
        if cam_changed:
            self._reopen_camera()
            with self.state_lock:
                self.snap["frame"] = None
                self.snap["frame_no"] += 1
        if "enabled" in changes:
            self.enabled = bool(changes["enabled"])
            if self.enabled:
                self._reopen_camera()
            else:
                with self.cam_lock:
                    if self.cap is not None:
                        self.cap.release()
                        self.cap = None
        self.refresh_controls()
        self._refresh_banner()

    def toggle_enabled(self, value: bool = None):
        new = (not self.enabled) if value is None else bool(value)
        self.enabled = new
        self.apply_config({"enabled": new})
        self._update_tray_label()
        print(f"[INFO] 存在检测已{'开启' if new else '关闭'}", flush=True)

    def set_debug(self, on: bool):
        """实时调试开关：只影响取帧速度与标注，不写配置。"""
        on = bool(on) and self.window_visible and self.enabled
        self.debug_on = on
        self._refresh_mon_sub()

    def _refresh_mon_sub(self):
        if not self.enabled:
            self.mon_sub.config(text="存在检测已关闭")
        elif self.debug_on:
            self.mon_sub.config(text="全速刷新 · 显示检测框与命中统计")
        else:
            iv = float(self.cfg.get("interval") or 1.0)
            self.mon_sub.config(text=f"按采样间隔刷新（{iv:g}s）· 无检测框")
        self.dbg_btn.refresh()

    # ------------------------------------------------------------ 界面构建

    def _build_ui(self):
        root = tk.Tk()
        root.title("PresenceLock")
        root.configure(bg=BG)
        root.geometry("980x720")
        root.minsize(860, 620)
        root.protocol("WM_DELETE_WINDOW", self.hide_to_tray)
        self.root = root

        self.banner = tk.Label(root, text="", font=FONT_SMALL, bg=AMBER_SOFT,
                               fg=AMBER, anchor="w", padx=16, pady=6)
        # 默认隐藏，_refresh_banner 控制 pack

        body = tk.Frame(root, bg=BG)
        body.pack(fill="both", expand=True)
        self.body = body

        # 左侧栏
        side = tk.Frame(body, bg=SIDEBAR, width=172)
        side.pack(side="left", fill="y")
        side.pack_propagate(False)
        top = tk.Frame(side, bg=SIDEBAR)
        top.pack(fill="x", padx=14, pady=16)
        tk.Label(top, text="PresenceLock", font=FONT_TITLE, bg=SIDEBAR, fg=TEXT).pack(anchor="w")
        master_row = tk.Frame(top, bg=SIDEBAR)
        master_row.pack(fill="x", pady=(14, 0))
        tk.Label(master_row, text="存在检测", font=FONT_SMALL, bg=SIDEBAR, fg=MUTED).pack(side="left")
        self.master_btn = toggle_button(master_row, lambda: self.enabled, self.toggle_enabled)
        self.master_btn.pack(side="right")

        nav = tk.Frame(side, bg=SIDEBAR)
        nav.pack(fill="x", padx=8, pady=(10, 0))
        self.nav_btns = {}
        for key, label in (("main", "控制台"), ("about", "关于")):
            b = tk.Button(nav, text=f"  {label}", font=FONT, bg=SIDEBAR, fg=TEXT,
                          relief="flat", bd=0, anchor="w", cursor="hand2",
                          activebackground="#dfe4ec", activeforeground=TEXT,
                          command=lambda k=key: self.switch_page(k))
            b.pack(fill="x", pady=2)
            self.nav_btns[key] = b

        # 右侧内容
        right = tk.Frame(body, bg=BG)
        right.pack(side="left", fill="both", expand=True)
        self.right = right

        self.main_page = tk.Frame(right, bg=BG)
        self.about_page = tk.Frame(right, bg=BG)
        self._build_main_page()
        self._build_about_page()
        self.switch_page("main")

    def _build_main_page(self):
        page = self.main_page
        # 固定上部：标题 + 监视框
        fixed = tk.Frame(page, bg=BG)
        fixed.pack(fill="x", padx=16, pady=(12, 0))
        self.fixed = fixed
        head = tk.Frame(fixed, bg=BG)
        head.pack(fill="x", pady=(0, 8))
        tk.Label(head, text="控制台", font=FONT_TITLE, bg=BG, fg=TEXT).pack(side="left")
        tk.Label(head, text="监视框固定在上部，下方设置项独立滚动", font=FONT_SMALL,
                 bg=BG, fg=MUTED).pack(side="left", padx=10)
        cam_text = f"#{self.cam_index} {self.device_names.get(self.cam_index, '')}".strip()
        self.header_cam = tk.Label(head, text=cam_text, font=FONT_SMALL, bg=BG, fg=MUTED)
        self.header_cam.pack(side="right")

        mon_card = card(fixed)
        mon_card.pack(fill="x")
        mon_top = tk.Frame(mon_card, bg=CARD)
        mon_top.pack(fill="x", padx=14, pady=(10, 6))
        tk.Label(mon_top, text="监视", font=FONT_TITLE, bg=CARD, fg=TEXT).pack(side="left")
        self.mon_sub = tk.Label(mon_top, text="按采样间隔刷新 · 无检测框",
                                font=FONT_SMALL, bg=CARD, fg=MUTED)
        self.mon_sub.pack(side="left", padx=10)
        tk.Label(mon_top, text="实时调试", font=FONT_SMALL,
                 bg=CARD, fg=MUTED).pack(side="right", padx=8)
        self.dbg_btn = toggle_button(mon_top, lambda: self.debug_on,
                                     lambda v: self.set_debug(v))
        self.dbg_btn.pack(side="right")

        sep = tk.Frame(mon_card, bg=BORDER, height=1)
        sep.pack(fill="x", padx=14)

        # 监视内容固定 4:3 宽度，居中放在卡片内，不再横向拉伸
        inner = tk.Frame(mon_card, bg=CARD)
        inner.pack(fill="x", padx=14, pady=8)
        mon = tk.Frame(inner, bg="#f8fafc")
        mon.pack(pady=2)
        status_row = tk.Frame(mon, bg="#f8fafc")
        status_row.pack(fill="x", pady=(0, 6))
        self.mode_lbl = tk.Label(status_row, text="监控中", font=FONT_SMALL,
                                 bg="#f8fafc", fg=MUTED)
        self.mode_lbl.pack(side="left")
        self.main_status = tk.Label(status_row, text="有人 · 不锁屏", font=FONT_BIG,
                                    bg="#f8fafc", fg=TEXT)
        self.main_status.pack(side="left", padx=8)
        self.timing_lbl = tk.Label(status_row, text="1.0s 采样 · 无标注",
                                   font=FONT_SMALL, bg="#f8fafc", fg=MUTED)
        self.timing_lbl.pack(side="right")

        self.bar_bg = tk.Frame(mon, bg="#e5e7eb", height=5)
        self.bar_bg.pack(fill="x", pady=(0, 8))
        self.bar_bg.pack_propagate(False)
        self.bar_fill = tk.Frame(self.bar_bg, bg=BLUE, width=0)
        self.bar_fill.pack(side="left", fill="y")

        canvas_wrap = tk.Frame(mon, bg="#20242c")
        canvas_wrap.pack()
        self.canvas = tk.Canvas(canvas_wrap, width=MON_W, height=MON_H, bg="#20242c",
                                highlightthickness=0)
        self.canvas.pack()

        self.foot_summary = tk.Frame(mon, bg="#f8fafc")
        self.foot_summary.pack(fill="x", pady=(6, 0))
        self.foot_cam = tk.Label(self.foot_summary, text="摄像头 #3 · 1.0s 采样",
                                 font=FONT_SMALL, bg="#f8fafc", fg=MUTED)
        self.foot_cam.pack(side="left")
        self.foot_count = tk.Label(self.foot_summary, text="0s / 30s",
                                   font=FONT_SMALL, bg="#f8fafc", fg=MUTED)
        self.foot_count.pack(side="right")

        self.foot_debug = tk.Frame(mon, bg="#f8fafc")
        self.metric_labels = {}
        for key, label in (("YOLO", "YOLO"), ("Haar", "Haar"), ("HOG", "HOG"), ("COUNT", "倒计时")):
            box = tk.Frame(self.foot_debug, bg=CARD, highlightbackground=BORDER,
                           highlightthickness=1)
            box.pack(side="left", fill="x", expand=True, padx=3)
            tk.Label(box, text=label, font=FONT_SMALL, bg=CARD, fg=MUTED).pack(anchor="w", padx=6, pady=(3, 0))
            val = tk.Label(box, text="-", font=FONT_SMALL, bg=CARD, fg=TEXT)
            val.pack(anchor="w", padx=6, pady=(0, 3))
            self.metric_labels[key] = val

        rule = tk.Label(mon_card,
                        text="规则：点右上角 × 隐藏到托盘并关闭实时调试，监控继续；仅在托盘点「退出」才停止监控并释放摄像头。",
                        font=FONT_SMALL, bg=BLUE_SOFT, fg=BLUE, anchor="w", padx=10, pady=6)
        rule.pack(fill="x", padx=14, pady=(0, 10))

        # 下部独立滚动区
        scroller = tk.Canvas(page, highlightthickness=0, bg=BG, height=1)
        scrollbar = ttk.Scrollbar(page, orient="vertical", command=scroller.yview)
        scroller.configure(yscrollcommand=scrollbar.set)
        scrollbar.pack(side="right", fill="y", padx=(0, 6), pady=8)
        scroller.pack(side="left", fill="both", expand=True, padx=(16, 0), pady=(0, 8))
        self.scroller = scroller
        content = tk.Frame(scroller, bg=BG)
        win_id = scroller.create_window((0, 0), window=content, anchor="nw")
        content.bind("<Configure>", lambda _: scroller.configure(scrollregion=scroller.bbox("all")))
        scroller.bind("<Configure>", lambda e: scroller.itemconfigure(win_id, width=e.width))
        scroller.bind_all("<MouseWheel>", self._on_wheel)
        self.content = content

        self._build_detection_card(content)
        self._build_device_card(content)
        self._build_startup_card(content)
        self._build_sample_card(content)

    def _on_wheel(self, event):
        if self._nav == "main":
            self.scroller.yview_scroll(-1 * (event.delta // 120), "units")

    def _build_detection_card(self, parent):
        c = card(parent)
        c.pack(fill="x", pady=(0, 12))
        top = tk.Frame(c, bg=CARD)
        top.pack(fill="x", padx=16, pady=(12, 4))
        tk.Label(top, text="存在检测", font=FONT_TITLE, bg=CARD, fg=TEXT).pack(side="left")
        self.det_toggle = toggle_button(top, lambda: self.enabled, self.toggle_enabled)
        self.det_toggle.pack(side="right")
        tk.Label(c, text="YOLO 为必要门槛，任一启用的辅助检测器同时命中才算有人",
                 font=FONT_SMALL, bg=CARD, fg=MUTED).pack(anchor="w", padx=16)

        separator(c)
        obs_row = tk.Frame(c, bg=CARD)
        obs_row.pack(fill="x", padx=16)
        tk.Label(obs_row, text="观察模式（暂停锁屏计时）", font=FONT, bg=CARD, fg=TEXT).pack(side="left")
        self.obs_btn = toggle_button(obs_row, lambda: self.inspect,
                                     lambda v: self.apply_config({"inspect": v}))
        self.obs_btn.pack(side="right")

        separator(c)
        self.timeout_var, _ = slider_row(
            c, "无人锁屏阈值", 5, 120, 5,
            lambda: float(self.cfg["timeout"]), lambda v: f"{int(round(v))}s",
        )
        self.timeout_var.trace_add("write", lambda *_: self._commit_slider("timeout", self.timeout_var))

        separator(c)
        self.conf_var, _ = slider_row(
            c, "YOLO 置信度", 0.20, 0.90, 0.05,
            lambda: float(self.cfg["yolo_conf"]), lambda v: f"{v:.2f}",
        )
        self.conf_var.trace_add("write", lambda *_: self._commit_slider("yolo_conf", self.conf_var))

        separator(c)
        self.nb_var, _ = slider_row(
            c, "Haar 严格度（1 最灵敏，8 最严格）", 1, 8, 1,
            lambda: float(self.cfg["min_neighbors"]), lambda v: str(int(round(v))),
        )
        self.nb_var.trace_add("write", lambda *_: self._commit_slider("min_neighbors", self.nb_var))

        separator(c)
        tk.Label(c, text="辅助检测器（双模型交叉验证）", font=FONT_SMALL,
                 bg=CARD, fg=MUTED).pack(anchor="w", padx=16)
        det_row = tk.Frame(c, bg=CARD)
        det_row.pack(fill="x", padx=16, pady=(6, 12))
        self.haar_btn = tk.Button(det_row, text="Haar 人脸/上半身", font=FONT_SMALL,
                                  relief="flat", padx=10, pady=5, cursor="hand2",
                                  command=self.toggle_haar)
        self.haar_btn.pack(side="left", padx=(0, 8))
        self.hog_btn = tk.Button(det_row, text="HOG 全身", font=FONT_SMALL,
                                 relief="flat", padx=10, pady=5, cursor="hand2",
                                 command=self.toggle_hog)
        self.hog_btn.pack(side="left")

    def _commit_slider(self, key, var):
        """滑块拖动时热生效，松手时写回 config.json 避免频繁落盘。"""
        try:
            v = float(var.get())
        except (ValueError, tk.TclError):
            return
        if key == "timeout":
            v = float(v)
        elif key == "yolo_conf":
            v = round(v, 2)
        else:
            v = int(round(v))
        if float(self.cfg.get(key, 0)) == v:
            return
        self.apply_config({key: v}, save=False)
        self._slider_save_after(key, v)

    def _slider_save_after(self, key, value):
        if hasattr(self, "_save_timer") and self._save_timer:
            try:
                self.root.after_cancel(self._save_timer)
            except Exception:
                pass

        def do_save():
            self._save_timer = None
            save_config({key: value}, CONFIG_PATH)

        self._save_timer = self.root.after(350, do_save)

    def _legacy_on(self) -> bool:
        flags = self.cfg.get("detectors") or {}
        return any(bool(flags.get(k)) for k in ("FACE", "PROFILE", "UPPER"))

    def toggle_haar(self):
        new = not self._legacy_on()
        flags = dict(self.cfg.get("detectors") or {})
        for k in ("FACE", "PROFILE", "UPPER"):
            flags[k] = new
        self.apply_config({"detectors": flags})
        self.refresh_controls()

    def toggle_hog(self):
        flags = dict(self.cfg.get("detectors") or {})
        flags["BODY"] = not bool(flags.get("BODY"))
        self.apply_config({"detectors": flags})
        self.refresh_controls()

    def _build_device_card(self, parent):
        c = card(parent)
        c.pack(fill="x", pady=(0, 12))
        top = tk.Frame(c, bg=CARD)
        top.pack(fill="x", padx=16, pady=(12, 4))
        tk.Label(top, text="设备与采样", font=FONT_TITLE, bg=CARD, fg=TEXT).pack(side="left")
        tk.Label(top, text="实际监控", font=FONT_SMALL, bg=CARD, fg=MUTED).pack(side="right")

        cam_row = tk.Frame(c, bg=CARD)
        cam_row.pack(fill="x", padx=16, pady=(8, 0))
        tk.Label(cam_row, text="摄像头", font=FONT, bg=CARD, fg=TEXT).pack(side="left")
        opts = [f"#{idx}  {name}" for idx, name in self.devices] or ["#3  Integrated Camera"]
        cur = str(self.cfg["camera"])
        chosen = next((f"#{idx}  {name}" for idx, name in self.devices
                       if str(idx) == cur or cur.lower() in name.lower()), opts[0])
        self.cam_var = tk.StringVar(value=chosen)
        combo = ttk.Combobox(cam_row, textvariable=self.cam_var, values=opts,
                             state="readonly", width=42)
        combo.pack(side="right")
        combo.bind("<<ComboboxSelected>>", lambda _: self._on_camera_change())

        separator(c)
        self.int_var, _ = slider_row(
            c, "采样间隔（实时调试开启时临时切全速）", 0.1, 5.0, 0.1,
            lambda: float(self.cfg.get("interval") or 1.0),
            lambda v: f"{v:.1f}s",
        )
        self.int_var.trace_add("write", lambda *_: self._commit_slider("interval", self.int_var))
        tk.Label(c, text="监视框平时按此间隔刷新；打开实时调试时临时全速",
                 font=FONT_SMALL, bg=CARD, fg=MUTED).pack(anchor="w", padx=16, pady=(8, 12))

    def _on_camera_change(self):
        text = self.cam_var.get().strip()
        spec = text[1:].split(" ", 1)[0] if text.startswith("#") else text
        self.apply_config({"camera": spec})
        cam_text = f"#{self.cam_index} {self.device_names.get(self.cam_index, '')}".strip()
        self.header_cam.config(text=cam_text)

    def _build_startup_card(self, parent):
        c = card(parent)
        c.pack(fill="x", pady=(0, 12))
        top = tk.Frame(c, bg=CARD)
        top.pack(fill="x", padx=16, pady=(12, 4))
        tk.Label(top, text="启动", font=FONT_TITLE, bg=CARD, fg=TEXT).pack(side="left")
        tk.Label(top, text="无需管理员权限", font=FONT_SMALL, bg=CARD, fg=MUTED).pack(side="right")
        tk.Label(c, text="写入当前用户启动项，开机后静默进托盘常驻监控（默认不开调试、不弹主界面）",
                 font=FONT_SMALL, bg=CARD, fg=MUTED).pack(anchor="w", padx=16)
        separator(c)
        self.autostart_var = tk.BooleanVar(value=is_autostart_enabled())
        tk.Checkbutton(c, text="开机自动启动 PresenceLock", variable=self.autostart_var,
                       bg=CARD, fg=TEXT, activebackground=CARD, font=FONT,
                       command=self._on_autostart_change).pack(anchor="w", padx=16)
        self.delay_var = tk.BooleanVar(value=bool(self.cfg.get("autostart_delay")))
        tk.Checkbutton(c, text="延迟 10 秒启动，等待桌面与摄像头就绪", variable=self.delay_var,
                       bg=CARD, fg=TEXT, activebackground=CARD, font=FONT,
                       command=lambda: self.apply_config(
                           {"autostart_delay": bool(self.delay_var.get())})).pack(
                               anchor="w", padx=16, pady=(6, 12))

    def _on_autostart_change(self):
        enabled = bool(self.autostart_var.get())
        set_autostart(enabled)
        self.cfg["autostart"] = enabled
        save_config({"autostart": enabled}, CONFIG_PATH)

    def _build_sample_card(self, parent):
        c = card(parent)
        c.pack(fill="x", pady=(0, 18))
        top = tk.Frame(c, bg=CARD)
        top.pack(fill="x", padx=16, pady=(12, 4))
        tk.Label(top, text="漏检留样与学习", font=FONT_TITLE, bg=CARD, fg=TEXT).pack(side="left")
        self.samples_toggle = toggle_button(top, lambda: bool(self.cfg.get("samples", True)),
                                            lambda v: self.apply_config({"samples": v}))
        self.samples_toggle.pack(side="right")
        tk.Label(c, text="键鼠有动作却判无人时留样，再用留样回放自动校准检测阈值",
                 font=FONT_SMALL, bg=CARD, fg=MUTED).pack(anchor="w", padx=16)

        separator(c)
        dir_row = tk.Frame(c, bg=CARD)
        dir_row.pack(fill="x", padx=16)
        tk.Label(dir_row, text="样本目录", font=FONT, bg=CARD, fg=TEXT).pack(side="left")
        self.sample_dir_var = tk.StringVar(value=str(self.cfg.get("sample_dir") or "E:/presence_lock_samples"))
        tk.Entry(dir_row, textvariable=self.sample_dir_var, font=FONT_SMALL,
                 relief="solid", bd=1).pack(side="right", fill="x", expand=True, padx=(10, 6), ipady=3)
        tk.Button(dir_row, text="浏览", font=FONT_SMALL, relief="flat", bg="#f1f3f6",
                  cursor="hand2", padx=8, pady=3, command=self._browse_sample_dir).pack(side="right")

        separator(c)
        self.input_var, _ = slider_row(
            c, "键鼠真值窗口", 1, 10, 1,
            lambda: float(self.cfg.get("input_window", 2.0)),
            lambda v: f"{int(round(v))}s",
        )
        self.input_var.trace_add("write", lambda *_: self._commit_slider("input_window", self.input_var))

        stat_row = tk.Frame(c, bg=CARD)
        stat_row.pack(fill="x", padx=16, pady=(10, 0))
        self.sample_stat_lbl = tk.Label(stat_row, text="已留样 0 组", font=FONT_SMALL,
                                        bg=CARD, fg=MUTED)
        self.sample_stat_lbl.pack(side="left")
        tk.Button(stat_row, text="打开目录", font=FONT_SMALL, relief="flat", bg="#f1f3f6",
                  cursor="hand2", padx=8, pady=3, command=self._open_sample_dir).pack(side="right")

        separator(c)
        learn_top = tk.Frame(c, bg=CARD)
        learn_top.pack(fill="x", padx=16)
        tk.Label(learn_top, text="样本学习（回放原图重新推理，校准阈值）", font=FONT_SMALL,
                 bg=CARD, fg=MUTED).pack(side="left")
        self.learn_btn = tk.Button(learn_top, text="开始学习", font=FONT_SMALL, relief="flat",
                                   bg=BLUE_SOFT, fg=BLUE, cursor="hand2", padx=10, pady=4,
                                   command=self.start_learning)
        self.learn_btn.pack(side="right")

        self.learn_box = tk.Frame(c, bg="#f8fafc", padx=12, pady=10)
        self.learn_box.pack(fill="x", padx=16, pady=(8, 0))
        self.learn_text = tk.Label(self.learn_box, text="点击「开始学习」回放留样，输出推荐参数（不会自动修改配置）",
                                   font=FONT_SMALL, bg="#f8fafc", fg=MUTED,
                                   justify="left", anchor="w", wraplength=660)
        self.learn_text.pack(fill="x")
        self.learn_actions = tk.Frame(self.learn_box, bg="#f8fafc")
        self.learn_actions.pack(fill="x", pady=(8, 0))
        self.apply_btn = tk.Button(self.learn_actions, text="应用推荐", font=FONT_SMALL,
                                   relief="flat", bg=BLUE_SOFT, fg=BLUE, cursor="hand2",
                                   padx=10, pady=4, command=self.apply_learning)
        self.review_btn = tk.Button(self.learn_actions, text="复核样本", font=FONT_SMALL,
                                    relief="flat", bg="#e9edf3", fg=TEXT, cursor="hand2",
                                    padx=10, pady=4, command=self.open_review)
        self.learn_note = tk.Label(self.learn_actions, text="", font=FONT_SMALL,
                                   bg="#f8fafc", fg=MUTED)
        self.learn_note.pack(side="right")

        auto_row = tk.Frame(c, bg=CARD)
        auto_row.pack(fill="x", padx=16, pady=(10, 12))
        self.auto_learn_var = tk.BooleanVar(value=bool(self.cfg.get("auto_learn", False)))
        tk.Checkbutton(auto_row, text="每新增 10 组留样自动后台学习（只给建议，不自动改配置）",
                       variable=self.auto_learn_var, bg=CARD, fg=TEXT,
                       activebackground=CARD, font=FONT_SMALL,
                       command=lambda: self.apply_config(
                           {"auto_learn": bool(self.auto_learn_var.get())})).pack(anchor="w")

    def _browse_sample_dir(self):
        d = filedialog.askdirectory(title="选择留样目录",
                                    initialdir=self.sample_dir_var.get(), parent=self.root)
        if d:
            self.sample_dir_var.set(d)
            self.apply_config({"sample_dir": d})

    def _open_sample_dir(self):
        d = str(self.sample_dir_var.get() or "E:/presence_lock_samples")
        try:
            os.makedirs(d, exist_ok=True)
            os.startfile(d)
        except OSError as exc:
            messagebox.showerror("打开目录失败", str(exc), parent=self.root)

    # ------------------------------------------------------------ 关于页

    def _build_about_page(self):
        p = self.about_page
        tk.Label(p, text="关于", font=FONT_TITLE, bg=BG, fg=TEXT).pack(anchor="w", padx=16, pady=(12, 8))
        items = [
            ("判定原理",
             "YOLOv8n 检测人形与侧身/背对，Haar 或 HOG 交叉验证；两者同时命中才维持不锁屏，"
             "连续无人超过阈值后调用 LockWorkStation 锁屏。"),
            ("运行规则",
             "点右上角 × 隐藏到托盘，监控继续、实时调试强制关闭；托盘右键菜单：打开主界面 / "
             "开关存在检测 / 退出。只有「退出」才停止监控并释放摄像头；调试状态不持久化。"),
            ("安装与配置",
             f"模型：yolov8n.onnx（12.8 MB） · 配置：{CONFIG_PATH} · "
             f"样本：{self.cfg.get('sample_dir', 'E:/presence_lock_samples')}"),
        ]
        for title, text in items:
            c = card(p)
            c.pack(fill="x", padx=16, pady=(0, 12))
            tk.Label(c, text=title, font=FONT_TITLE, bg=CARD, fg=TEXT).pack(anchor="w", padx=16, pady=(12, 4))
            tk.Label(c, text=text, font=FONT_SMALL, bg=CARD, fg=MUTED, justify="left",
                     anchor="w", wraplength=700).pack(anchor="w", padx=16, pady=(0, 12))

    def switch_page(self, key):
        self._nav = key
        self.main_page.pack_forget()
        self.about_page.pack_forget()
        (self.main_page if key == "main" else self.about_page).pack(fill="both", expand=True)
        for k, b in self.nav_btns.items():
            b.config(bg=BLUE_SOFT if k == key else SIDEBAR,
                     fg=BLUE if k == key else TEXT)

    # ------------------------------------------------------------ 托盘与窗口

    def _init_tray(self):
        self.tray = TrayIcon(
            icon_path=tray_icon_path(),
            tooltip="PresenceLock 摄像头存在检测",
            toggle_label="关闭存在检测" if self.enabled else "开启存在检测",
        )
        self.tray.start()
        self._update_tray_label()

    def _update_tray_label(self):
        if self.tray:
            self.tray.set_toggle_label("关闭存在检测" if self.enabled else "开启存在检测")
            self.tray.set_tooltip("PresenceLock · " + ("监控中" if self.enabled else "已停用"))

    def hide_to_tray(self):
        """Windows 默认 ×：隐藏到托盘 + 强制关闭实时调试，监控继续。"""
        self.debug_on = False
        self.window_visible = False
        self.root.withdraw()
        self._refresh_mon_sub()
        self._update_tray_label()
        print("[INFO] 主界面已隐藏到托盘，实时调试已关闭，监控继续。", flush=True)

    def show_window(self):
        self.window_visible = True
        self.debug_on = False
        self.root.deiconify()
        self.root.lift()
        try:
            self.root.focus_force()
        except Exception:
            pass
        self._refresh_mon_sub()
        self._refresh_banner()

    def quit_app(self):
        self.debug_on = False
        self.stop_event.set()
        self.cancel_learn.set()
        with self.cam_lock:
            if self.cap is not None:
                self.cap.release()
                self.cap = None
        if self.tray:
            self.tray.stop()
        try:
            self.root.destroy()
        except Exception:
            pass
        print("[INFO] PresenceLock 已退出，摄像头已释放。", flush=True)

    # ------------------------------------------------------------ 学习

    def start_learning(self):
        if self.learning:
            return
        self.learning = True
        self.cancel_learn.clear()
        self.learn_btn.config(text="学习中...")
        self.learn_text.config(text="正在回放留样，扫描 YOLO 置信度与 Haar 严格度组合...", fg=BLUE)
        self.apply_btn.pack_forget()
        self.learn_note.config(text="")

        def worker():
            try:
                res = learn_from_samples(
                    str(self.cfg.get("sample_dir") or "E:/presence_lock_samples"),
                    float(self.cfg["yolo_conf"]),
                    int(self.cfg["min_neighbors"]),
                    dict(self.cfg.get("detectors") or {}),
                    input_window=float(self.cfg.get("input_window", 2.0)),
                    progress_cb=lambda d, t: self.ui_queue.put(
                        lambda: self.learn_text.config(text=f"正在回放 {d}/{t} 组留样...")),
                    cancel_check=self.cancel_learn.is_set,
                )
            except Exception as exc:
                res = {"ok": False, "reason": str(exc)}
            self.ui_queue.put(lambda: self._on_learn_done(res))

        threading.Thread(target=worker, name="PresenceLockLearn", daemon=True).start()

    def _on_learn_done(self, res):
        self.learning = False
        self.learn_btn.config(text="开始学习")
        if not res.get("ok"):
            self.learn_text.config(text=res.get("reason", "学习未完成"), fg=MUTED)
            return
        self.learn_result = res
        cur, rec = res["current"], res["recommend"]
        msg = (f"{res['total']} 组样本（{res['positive']} 正 / {res['negative']} 负）· "
               f"当前 YOLO {cur['yolo_conf']:.2f}、Haar {cur['min_neighbors']}，"
               f"召回率 {cur['recall']*100:.0f}%、误报 {cur['fp']} 组 → "
               f"推荐 YOLO {rec['yolo_conf']:.2f}、Haar {rec['min_neighbors']}，"
               f"召回率 {rec['recall']*100:.0f}%、误报 {rec['fp']} 组")
        self.learn_text.config(text=msg, fg=TEXT)
        self.apply_btn.pack(side="left", padx=(0, 8))
        self.review_btn.pack(side="left")
        self.learn_note.config(text="未应用")

    def apply_learning(self):
        if not self.learn_result or not self.learn_result.get("ok"):
            return
        rec = self.learn_result["recommend"]
        self.apply_config({"yolo_conf": rec["yolo_conf"], "min_neighbors": rec["min_neighbors"]})
        self.conf_var.set(rec["yolo_conf"])
        self.nb_var.set(rec["min_neighbors"])
        self.learn_note.config(text="已应用 · 热生效", fg=GREEN)

    def open_review(self):
        review_samples(str(self.cfg.get("sample_dir") or "E:/presence_lock_samples"),
                       parent=self.root,
                       input_window=float(self.cfg.get("input_window", 2.0)))
        self._refresh_sample_stats()

    def _refresh_sample_stats(self):
        stats = sample_stats(str(self.cfg.get("sample_dir") or "E:/presence_lock_samples"),
                             float(self.cfg.get("input_window", 2.0)))
        last = f" · 上次 {stats['last_time']}" if stats["last_time"] else ""
        self.sample_stat_lbl.config(
            text=f"已留样 {stats['total']} 组（{stats['positive']} 正 / {stats['negative']} 负）{last}")

    # ------------------------------------------------------------ 状态刷新

    def refresh_controls(self):
        self.master_btn.refresh()
        self.det_toggle.refresh()
        self.obs_btn.refresh()
        self.samples_toggle.refresh()
        haar = self._legacy_on()
        self.haar_btn.config(bg=GREEN_SOFT if haar else "#f1f3f6",
                             fg=GREEN if haar else MUTED)
        hog = bool((self.cfg.get("detectors") or {}).get("BODY"))
        self.hog_btn.config(bg=GREEN_SOFT if hog else "#f1f3f6",
                            fg=GREEN if hog else MUTED)
        iv = float(self.cfg.get("interval") or 1.0)
        self.foot_cam.config(text=f"摄像头 #{self.cam_index} · {iv:g}s 采样")
        self._refresh_mon_sub()
        self._refresh_banner()

    def _refresh_banner(self):
        text, bg, fg = "", AMBER_SOFT, AMBER
        if not self.enabled:
            text, bg, fg = "PresenceLock 已停用，不会执行无人锁屏（可在托盘右键重新开启）", BLUE_SOFT, BLUE
        elif self.inspect:
            text = "观察模式已开启，暂停锁屏计时；可在「存在检测」中关闭观察模式恢复保护"
        with self.state_lock:
            cam_err = self.snap["camera_error"]
            locked = self.snap["locked"]
        if cam_err:
            text, bg, fg = f"摄像头异常：{cam_err}", RED_SOFT, RED
        elif locked:
            text, bg, fg = "会话已锁定，暂停摄像头；解锁后自动恢复监控", BLUE_SOFT, BLUE
        if text:
            self.banner.config(text=text, bg=bg, fg=fg)
            if not self.banner.winfo_ismapped():
                self.banner.pack(fill="x", before=self.body)
        else:
            self.banner.pack_forget()

    def _render_frame(self, frame, boxes, debug):
        """把 BGR 帧画进 4:3 监视框；keep-aspect 缩放到 MON_W x MON_H，调试时叠框。"""
        vis = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
        im = Image.fromarray(vis)
        im.thumbnail((MON_W, MON_H))
        canvas = Image.new("RGB", (MON_W, MON_H), (32, 36, 44))
        canvas.paste(im, ((MON_W - im.width) // 2, (MON_H - im.height) // 2))
        sx, sy = im.width / frame.shape[1], im.height / frame.shape[0]
        ox, oy = (MON_W - im.width) // 2, (MON_H - im.height) // 2
        if debug and boxes:
            draw = ImageDraw.Draw(canvas)
            colors = {"YOLO": (46, 204, 113), "FACE": (219, 152, 52),
                      "PROFILE": (15, 196, 241), "UPPER": (241, 196, 15),
                      "BODY": (211, 71, 160)}
            for (x, y, w, h, key) in boxes:
                c = colors.get(key, (46, 204, 113))
                x1, y1 = ox + x * sx, oy + y * sy
                x2, y2 = ox + (x + w) * sx, oy + (y + h) * sy
                draw.rectangle([x1, y1, x2, y2], outline=c, width=2)
                draw.rectangle([x1, y1 - 14, x1 + 68, y1], fill=c)
                draw.text((x1 + 4, y1 - 12), key, fill=(16, 20, 26))
        photo = ImageTk.PhotoImage(canvas)
        self.canvas.create_image(0, 0, image=photo, anchor="nw")
        self.canvas.image = photo

    def _tick(self):
        if not self.root.winfo_exists():
            return
        # 托盘事件与后台线程回传的 UI 操作
        try:
            while True:
                fn = self.ui_queue.get_nowait()
                try:
                    fn()
                except Exception as exc:
                    print(f"[WARN] UI 回调失败: {exc}", flush=True)
        except Exception:
            pass
        try:
            while True:
                ev = self.tray.events.get_nowait()
                if ev == "open":
                    self.show_window()
                elif ev == "toggle":
                    self.toggle_enabled()
                    self._refresh_banner()
                elif ev == "exit":
                    self.quit_app()
                    return
        except Exception:
            pass

        with self.state_lock:
            snap = dict(self.snap)
            snap["boxes"] = list(self.snap["boxes"])
            snap["counts"] = dict(self.snap["counts"])

        # 状态与倒计时
        timeout = float(self.cfg["timeout"])
        remaining = snap["remaining"]
        if not self.enabled:
            self.mode_lbl.config(text="已停用")
            self.main_status.config(text="PresenceLock 未运行", fg=MUTED)
            self.bar_fill.config(width=0)
            self.foot_count.config(text="--")
            self.metric_labels["COUNT"].config(text="--")
        elif snap["camera_error"]:
            self.mode_lbl.config(text="摄像头异常")
            self.main_status.config(text=snap["camera_error"][:24], fg=RED)
            self.bar_fill.config(width=0)
            self.foot_count.config(text="--")
            self.metric_labels["COUNT"].config(text="--")
        elif self.inspect:
            self.mode_lbl.config(text="观察模式")
            self.main_status.config(text="暂停锁屏计时", fg=AMBER)
            self.bar_fill.config(width=0)
            self.foot_count.config(text="暂停")
            self.metric_labels["COUNT"].config(text="暂停")
        elif snap["stable"]:
            self.mode_lbl.config(text="监控中")
            self.main_status.config(text="有人 · 不锁屏", fg=GREEN)
            self.bar_fill.config(width=0)
            self.foot_count.config(text=f"0s / {int(round(timeout))}s")
            self.metric_labels["COUNT"].config(text=f"0s / {int(round(timeout))}s")
        else:
            elapsed = max(0.0, timeout - remaining)
            self.mode_lbl.config(text="监控中")
            self.main_status.config(text=f"无人 {int(round(elapsed))}s · 倒计时中", fg=BLUE)
            self.bar_fill.config(width=max(1, int(MON_W * elapsed / max(1, timeout))))
            txt = f"{int(round(elapsed))}s / {int(round(timeout))}s"
            self.foot_count.config(text=txt)
            self.metric_labels["COUNT"].config(text=txt)

        # 调试指标切换
        if self.debug_on and self.enabled and not snap["camera_error"]:
            self.foot_summary.pack_forget()
            if not self.foot_debug.winfo_ismapped():
                self.foot_debug.pack(fill="x", pady=(6, 0))
            c = snap["counts"]
            yolo_txt = f"{c.get('YOLO', 0)} 人"
            if snap["boxes"]:
                confs = [v for b, v in snap["scores"].items() if b[4] == "YOLO"]
                if confs:
                    yolo_txt += f" · {max(confs):.2f}"
            self.metric_labels["YOLO"].config(text=yolo_txt)
            self.metric_labels["Haar"].config(
                text=f"{sum(c.get(k, 0) for k in ('FACE', 'PROFILE', 'UPPER'))} 命中")
            self.metric_labels["HOG"].config(text=f"{c.get('BODY', 0)} 命中")
            self.timing_lbl.config(
                text=f"YOLO {snap['detect_ms']:.0f}ms · {'全速' if self.debug_on else ''}")
        else:
            self.foot_debug.pack_forget()
            if not self.foot_summary.winfo_ismapped():
                self.foot_summary.pack(fill="x", pady=(6, 0))
            iv = float(self.cfg.get("interval") or 1.0)
            self.timing_lbl.config(text=f"{iv:g}s 采样 · 无标注")

        # 画面
        if snap["frame"] is not None and snap["frame_no"] != self._img_cache[0]:
            self._render_frame(snap["frame"], snap["boxes"], self.debug_on)
            self._img_cache = (snap["frame_no"], self.canvas.image)
        elif snap["frame"] is None:
            self.canvas.delete("all")
            self.canvas.create_text(MON_W // 2, MON_H // 2,
                                    text=snap["camera_error"] or "正在连接摄像头...",
                                    fill="#9ca3af", font=FONT)

        now = time.monotonic()
        if now - self._last_stats > 3.0:
            self._last_stats = now
            self._refresh_sample_stats()

        self.root.after(50 if self.debug_on else 120, self._tick)

    # ------------------------------------------------------------ 监控线程

    def _monitor_loop(self):
        if self.startup_delay:
            time.sleep(10)
        timeout = float(self.cfg["timeout"])
        input_window = float(self.cfg.get("input_window", 2.0))
        stable_window = 1.5
        last_seen = time.monotonic()
        last_person_change = last_seen
        hit_times = deque()
        prev_stable = None
        next_detect = 0.0
        cached_frame = None
        boxes, counts, scores = [], {}, {}
        gate = "等待首帧"
        fps = 0.0
        detect_ms = 0.0
        frame_no = 0
        read_failures = 0
        locked_state = False
        dry_locked = False
        prev_frame_time = last_seen

        while not self.stop_event.is_set():
            if not self.enabled:
                with self.cam_lock:
                    if self.cap is not None:
                        self.cap.release()
                        self.cap = None
                with self.state_lock:
                    self.snap.update(stable=False, person=False, remaining=timeout,
                                     frame=None, locked=False, camera_error="")
                    self.snap["frame_no"] += 1
                time.sleep(0.2)
                continue

            if is_workstation_locked():
                if not locked_state:
                    with self.cam_lock:
                        if self.cap is not None:
                            self.cap.release()
                            self.cap = None
                    locked_state = True
                    dry_locked = False
                    print("[INFO] 会话已锁定，暂停摄像头；解锁后自动恢复。", flush=True)
                with self.state_lock:
                    self.snap["locked"] = True
                time.sleep(2.0)
                continue

            if locked_state:
                locked_state = False
                self._reopen_camera()
                last_seen = time.monotonic()
                last_person_change = last_seen
                hit_times.clear()
                prev_stable = None
                next_detect = 0.0
                print("[INFO] 会话已解锁，恢复监控。", flush=True)

            with self.cam_lock:
                cap = self.cap
            if cap is None:
                self._reopen_camera()
                with self.cam_lock:
                    cap = self.cap
                if cap is None:
                    with self.state_lock:
                        self.snap.update(stable=False, person=False, frame=None,
                                         remaining=timeout, locked=False)
                        self.snap["frame_no"] += 1
                    time.sleep(1.5)
                    continue
                last_seen = time.monotonic()
                last_person_change = last_seen
                hit_times.clear()
                prev_stable = None
                next_detect = 0.0

            now = time.monotonic()
            eff_interval = 0.0 if self.debug_on else max(0.0, float(self.cfg.get("interval") or 1.0))
            do_detect = eff_interval <= 0.0 or now >= next_detect
            if do_detect:
                try:
                    ok, frame = cap.read()
                except Exception:
                    ok, frame = False, None
                if not ok:
                    read_failures += 1
                    if read_failures >= 10:
                        self._reopen_camera()
                        read_failures = 0
                    time.sleep(0.4)
                    continue
                read_failures = 0
                if frame.shape[1] != VIDEO_W or frame.shape[0] != VIDEO_H:
                    frame = cv2.resize(frame, (VIDEO_W, VIDEO_H))
                t0 = time.monotonic()
                try:
                    boxes, counts, scores = self.detector.detect(frame)
                except Exception as exc:
                    self._set_camera_error(f"检测异常: {exc}")
                    time.sleep(1.0)
                    continue
                detect_ms = (time.monotonic() - t0) * 1000
                cached_frame = frame
                next_detect = now + eff_interval
                inst = 1.0 / max(0.001, now - prev_frame_time)
                fps = inst if fps == 0.0 else fps * 0.85 + inst * 0.15
                prev_frame_time = now
                frame_no += 1
            else:
                frame = cached_frame

            person, dual_ready, gate = self.detector.judge(counts)
            if do_detect and person:
                hit_times.append(now)
            while hit_times and now - hit_times[0] > stable_window:
                hit_times.popleft()
            stable = len(hit_times) > 0
            if stable:
                last_seen = now
                dry_locked = False
            if stable != prev_stable:
                last_person_change = now
                prev_stable = stable
                if stable:
                    print(f"[STATE] {time.strftime('%H:%M:%S')} 检测到有人 -> 保持不锁屏 ({gate})", flush=True)
                else:
                    print(f"[STATE] {time.strftime('%H:%M:%S')} 无人 -> 开始倒计时", flush=True)

            # 键鼠真值漏检留样
            if self.collector is not None and do_detect and not stable:
                idle = seconds_since_input()
                if idle <= input_window:
                    path = self.collector.maybe_save(
                        frame, boxes, counts, scores, gate,
                        self.detector.yolo_conf, self.detector.min_neighbors, idle, now,
                    )
                    if path:
                        self.samples_since_learn += 1
                        print(f"[SAMPLE] 有键鼠输入但判无人 -> 已留样 #{self.collector.count}: {path}",
                              flush=True)
                        self._maybe_auto_learn()

            remaining = max(0.0, float(self.cfg["timeout"]) - (now - last_seen))
            absent_sec = now - last_person_change if not stable else 0.0
            with self.state_lock:
                self.snap.update(
                    frame=frame if do_detect else self.snap["frame"],
                    frame_no=frame_no if do_detect else self.snap["frame_no"],
                    boxes=boxes, counts=counts, scores=scores,
                    stable=stable, person=person, dual_ready=dual_ready,
                    gate=gate, remaining=remaining, absent_sec=absent_sec,
                    fps=fps, detect_ms=detect_ms, locked=False, camera_error="",
                    sample_count=self.collector.count if self.collector else 0,
                )

            if not self.inspect and remaining <= 0:
                lock_workstation()
                time.sleep(1.5)
            else:
                time.sleep(0.015 if self.debug_on else 0.05)

    def _maybe_auto_learn(self):
        if not self.cfg.get("auto_learn", False) or self.learning:
            return
        if self.samples_since_learn < int(self.cfg.get("auto_learn_every", 10)):
            return
        self.samples_since_learn = 0
        print("[INFO] 新增留样达到阈值，开始后台样本学习...", flush=True)

        def worker():
            try:
                res = learn_from_samples(
                    str(self.cfg.get("sample_dir") or "E:/presence_lock_samples"),
                    float(self.cfg["yolo_conf"]), int(self.cfg["min_neighbors"]),
                    dict(self.cfg.get("detectors") or {}),
                    input_window=float(self.cfg.get("input_window", 2.0)),
                )
                if res.get("ok"):
                    rec, cur = res["recommend"], res["current"]
                    msg = (f"自动学习完成：当前召回 {cur['recall']*100:.0f}% → "
                           f"推荐 YOLO {rec['yolo_conf']:.2f}、Haar {rec['min_neighbors']}，"
                           f"召回 {rec['recall']*100:.0f}%（未自动改配置）")
                    self.ui_queue.put(lambda: self.learn_text.config(text=msg, fg=TEXT))
                    print(f"[LEARN] {msg}", flush=True)
            except Exception as exc:
                print(f"[WARN] 自动学习失败: {exc}", flush=True)

        threading.Thread(target=worker, name="PresenceLockAutoLearn", daemon=True).start()

    def run(self):
        self.root.mainloop()


def run_app(start_hidden: bool = False, startup_delay: bool = False):
    if not acquire_single_instance():
        print("[INFO] PresenceLock 已在运行，已唤起主窗口。", flush=True)
        return 0
    app = PresenceLockApp(start_hidden=start_hidden, startup_delay=startup_delay)
    app.run()
    return 0


if __name__ == "__main__":
    sys.exit(run_app(start_hidden="--tray" in sys.argv,
                     startup_delay=bool(__import__("presence_lock").load_config().get("autostart_delay"))))
