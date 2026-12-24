#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
摄像头 presence 检测锁屏（Windows）+ 实时调试界面

逻辑:
  - 双重判定：YOLOv8n 深度学习人体检测 + 任一启用的 Haar/HOG 传统检测器
    两边都各自检出人（不要求框重叠）才算有人；默认启用三个 Haar（正脸/侧脸/上半身）
    作辅助组，HOG 可按 4 或 --hog 加入；YOLO 是必要门槛，辅助组多开只会提高召回
  - 若两组中有一组被全部关闭，则降级为单组判定并在面板提示，避免误锁屏
  - 确认有人 -> 刷新"最后有人"时间，不锁屏
  - 持续无人超过 --timeout 秒 -> 调用 Windows LockWorkStation 锁屏
  - 采样间隔：调试模式 --inspect 默认全速；实际使用默认每 1 秒检测一次，
    可用 --interval 自定义（0 为全速），降低 CPU 占用与耗电
  - 漏检留样：键鼠有动作时必然有人，若此时程序判无人，自动把该帧及检出明细
    保存到 E:/presence_lock_samples（原图 + 标注图 + samples.jsonl），供复核与后续学习
  - 系统电源/锁屏策略由 Windows 自己管理，本程序不干预
  - 锁屏后自动释放摄像头，解锁后自动恢复监控

调试界面:
  - 实时显示 5 个检测器（YOLO 人体 / 正脸 / 侧脸 / 上半身 / HOG）的检出框、置信度与数量
  - 状态卡显示双模型判定明细（如 YOLO=1 + UPPER=1）
  - 倒计时进度条、持续时间、FPS、检测耗时、事件日志
  - 鼠标点击或按键可开关检测器、调节阈值、暂停锁屏、保存截图、重连摄像头
  - 按 O 或点击面板底栏「[O] 配置」打开可视化配置窗口，保存后立即生效
  - 摄像头默认锁定 #3 Integrated Camera，可在配置窗口选择其他设备

可视化配置:
  - 双击 config.bat 或运行 python config_ui.py 打开图形化配置界面
  - 配置保存在同目录 config.json；命令行参数优先级高于配置文件

依赖:
  pip install opencv-python==4.11.0.86 pillow
  模型文件: models/yolov8n.onnx（OpenCV 自带 dnn 推理，无需额外安装库）
  配置界面: tkinter（Python 标准库，无需额外安装）

用法:
  python config_ui.py                        # 打开可视化配置界面
  python presence_lock.py --list-cameras     # 列出本机所有摄像头及编号
  python presence_lock.py                    # 使用 #3，30 秒无人锁屏，显示调试界面
  python presence_lock.py --camera 3         # 显式指定编号（默认即 3）
  python presence_lock.py --inspect          # 纯观察模式：全速 + 暂停锁屏，方便调试
  python presence_lock.py --interval 2       # 实际使用：每 2 秒检测一次
  python presence_lock.py --interval 0       # 强制全速检测
  python presence_lock.py --yolo-conf 0.6    # 调高人体置信度阈值
  python presence_lock.py --no-samples       # 关闭漏检留样
  python presence_lock.py --sample-dir D:/missed  # 改留样目录
  python presence_lock.py --no-preview       # 后台运行（无界面）
  python presence_lock.py --dry-run          # 到时间只打印日志，不真正锁屏
"""

import argparse
import copy
import ctypes
import ctypes
import functools
import json
import os
import sys
import tempfile
import time
import uuid
from collections import deque
from ctypes import wintypes

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass


# ------------------------------------------------------------------ 日志落盘
# 所有 print 输出都写入样本目录的 presence_lock.log，不再依赖命令行窗口。
# backend 模式 tee=False（stdout 专用于 JSON 行协议），其他模式 tee=True。
# 容量上限：单文件 2MB，最多保留 1 个 .1 备份（合计 <= 4MB），不会无限增长。
# 每次关机再开机后的首次启动会清空旧日志；同一开机周期内重启程序则保留日志。
def _boot_stamp():
    """返回本次开机的秒级时间戳，用于区分是否经历过关机重启。"""
    try:
        import ctypes
        up_ms = int(ctypes.windll.kernel32.GetTickCount64())
        return int(time.time() - up_ms / 1000.0)
    except Exception:
        return None


def _clear_log_on_new_boot(path):
    """新开机周期清空旧日志及轮转备份，返回是否执行了清空。"""
    try:
        stamp = _boot_stamp()
        if stamp is None:
            return False
        marker = os.path.join(os.path.dirname(path), "presence_lock.boot")
        old = None
        if os.path.exists(marker):
            with open(marker, "r", encoding="utf-8") as f:
                raw = f.read().strip()
            if raw.lstrip("-").isdigit():
                old = int(raw)
        # 系统时钟与单调时钟会有极小漂移，2 秒内视为同一开机周期
        if old is not None and abs(stamp - old) <= 2:
            return False
        for p in (path, path + ".1"):
            if os.path.exists(p):
                os.remove(p)
        with open(marker, "w", encoding="utf-8") as f:
            f.write(str(stamp))
        return True
    except Exception:
        return False


class FileLogWriter:
    def __init__(self, path, tee=None, max_bytes=2 * 1024 * 1024):
        self.path = path
        self.tee = tee
        self.max_bytes = max_bytes
        self._buf = ""
        self._lock = __import__("threading").Lock()
        self._ensure_dir()
        self.cleared_on_boot = _clear_log_on_new_boot(self.path)

    def _ensure_dir(self):
        try:
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
        except Exception:
            fallback = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                    "presence_lock.log")
            if self.path != fallback:
                self.path = fallback
                try:
                    os.makedirs(os.path.dirname(self.path), exist_ok=True)
                except Exception:
                    pass

    def _rotate_if_needed(self):
        try:
            if os.path.exists(self.path) and os.path.getsize(self.path) > self.max_bytes:
                old = self.path + ".1"
                if os.path.exists(old):
                    os.remove(old)
                os.replace(self.path, old)
        except Exception:
            pass

    def _emit(self, line):
        self._rotate_if_needed()
        try:
            with open(self.path, "a", encoding="utf-8", errors="replace") as f:
                f.write(line + "\n")
        except Exception:
            pass
        if self.tee is not None:
            try:
                self.tee.write(line + "\n")
                self.tee.flush()
            except Exception:
                pass

    def write(self, text):
        if not text:
            return 0
        with self._lock:
            self._buf += str(text)
            while "\n" in self._buf:
                line, self._buf = self._buf.split("\n", 1)
                if line.strip():
                    ts = time.strftime("%Y-%m-%d %H:%M:%S")
                    self._emit(f"[{ts}] {line}")
        return len(text)

    def flush(self):
        with self._lock:
            if self._buf.strip():
                ts = time.strftime("%Y-%m-%d %H:%M:%S")
                self._emit(f"[{ts}] {self._buf.rstrip()}")
            self._buf = ""
        if self.tee is not None:
            try:
                self.tee.flush()
            except Exception:
                pass

    def isatty(self):
        return False


def _dir_writable(d: str) -> bool:
    try:
        os.makedirs(d, exist_ok=True)
        probe = os.path.join(d, ".pl_write_probe")
        with open(probe, "w", encoding="utf-8") as f:
            f.write("ok")
        os.remove(probe)
        return True
    except OSError:
        return False


class _StoragePropertyQuery(ctypes.Structure):
    _fields_ = [
        ("PropertyId", ctypes.c_ulong),
        ("PropertyType", ctypes.c_ulong),
        ("AdditionalParameters", ctypes.c_ubyte * 1),
    ]


class _StorageDeviceDescriptor(ctypes.Structure):
    _fields_ = [
        ("Version", ctypes.c_ulong),
        ("Size", ctypes.c_ulong),
        ("StorageDeviceType", ctypes.c_ubyte),
        ("DeviceTypeModifier", ctypes.c_ubyte),
        ("RemovableMedia", ctypes.c_ubyte),
        ("CommandQueueing", ctypes.c_ubyte),
        ("VendorIdOffset", ctypes.c_ulong),
        ("ProductIdOffset", ctypes.c_ulong),
        ("ProductRevisionOffset", ctypes.c_ulong),
        ("SerialNumberOffset", ctypes.c_ulong),
        ("BusType", ctypes.c_ulong),
        ("RawPropertiesLength", ctypes.c_ulong),
        ("RawDeviceProperties", ctypes.c_ubyte * 1),
    ]


# 1394 / USB / SD / MMC 等外置总线：即便 GetDriveTypeW 报 FIXED（部分 USB 移动硬盘），
# 也属于可拔出介质，不适合作为长期留样与日志目录。
_EXTERNAL_BUS_TYPES = {0x04, 0x07, 0x0C, 0x0D}


def _is_external_bus(root: str) -> bool:
    """查询卷所在磁盘的总线类型，识别 USB 移动硬盘等可拔出设备。"""
    try:
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        handle = k32.CreateFileW(
            "\\\\.\\" + root.rstrip("\\"), 0, 0x1 | 0x2, None, 3, 0, None)
        if handle == ctypes.c_void_p(-1).value or not handle:
            return False
        try:
            query = _StoragePropertyQuery()
            query.PropertyId = 0          # StorageDeviceProperty
            query.PropertyType = 0        # PropertyTypeStandardQuery
            buf = ctypes.create_string_buffer(1024)
            ret = wintypes.DWORD()
            ok = k32.DeviceIoControl(
                handle, 0x002D1400, ctypes.byref(query), ctypes.sizeof(query),
                buf, len(buf), ctypes.byref(ret), None)
            if ok and ret.value >= ctypes.sizeof(_StorageDeviceDescriptor):
                desc = ctypes.cast(buf, ctypes.POINTER(_StorageDeviceDescriptor)).contents
                return int(desc.BusType) in _EXTERNAL_BUS_TYPES
        finally:
            k32.CloseHandle(handle)
    except Exception:
        pass
    return False


def _is_removable_drive(path: str) -> bool:
    """判断路径所在卷是否为 U 盘 / 移动磁盘 / 存储卡等非固定磁盘。"""
    try:
        p = os.path.abspath(path)
        if p.startswith("\\\\"):  # UNC 网络路径不做可移动判定
            return False
        root = os.path.splitdrive(p)[0].upper() + "\\"
        if root == "\\":
            return False
        dtype = ctypes.windll.kernel32.GetDriveTypeW(root)
        # 1=NO_ROOT 2=REMOVABLE 5=CDROM 6=RAMDISK
        if dtype in (1, 2, 5, 6):
            return True
        if dtype == 3:  # FIXED：进一步排除 USB 外置硬盘
            return _is_external_bus(root)
    except Exception:
        pass
    return False


def _sample_dir_usable(d: str) -> bool:
    """留样/日志目录必须可写，且不能位于 U 盘或移动磁盘上。"""
    if not d or _is_removable_drive(d):
        return False
    return _dir_writable(d)


@functools.lru_cache(maxsize=1)
def default_sample_dir() -> str:
    """自动选择可用的留样/日志目录：优先固定 E 盘，跳过 U 盘/移动磁盘后退回用户主目录。"""
    candidates = [
        "E:/presence_lock_samples",
        os.path.join(os.path.expanduser("~"), "PresenceLock"),
        os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")), "PresenceLock"),
        os.path.join(tempfile.gettempdir(), "PresenceLock"),
    ]
    for d in candidates:
        if _sample_dir_usable(d):
            return d
    return candidates[1]


def log_file_path():
    """日志文件放在样本目录（优先 E 盘，无 E 盘自动退回用户目录）。"""
    try:
        d = str(load_config().get("sample_dir") or default_sample_dir())
    except Exception:
        d = default_sample_dir()
    if not _sample_dir_usable(d):
        d = default_sample_dir()
    return os.path.join(d, "presence_lock.log")


def setup_logging(tee=True):
    """把 stdout/stderr 重定向到样本目录日志文件。"""
    path = log_file_path()
    writer = FileLogWriter(path, tee=(sys.__stdout__ if tee else None))
    sys.stdout = writer
    sys.stderr = writer
    if writer.cleared_on_boot:
        print("[INFO] 检测到新的开机周期，已清空旧日志")
    return path


def is_frozen() -> bool:
    """是否运行在 PyInstaller 打包后的 exe 中。"""
    return bool(getattr(sys, "frozen", False))


def app_dir() -> str:
    """可写的应用目录：源码模式为脚本目录，打包模式为 exe 所在目录。"""
    if is_frozen():
        return os.path.dirname(os.path.abspath(sys.executable))
    return os.path.dirname(os.path.abspath(__file__))


def resource_dir() -> str:
    """内置资源目录：打包模式为 _MEIPASS，源码模式为脚本目录。"""
    if is_frozen():
        return getattr(sys, "_MEIPASS", app_dir())
    return os.path.dirname(os.path.abspath(__file__))


class TimestampedStream:
    """给控制台输出的每一行自动加上 [HH:MM:SS] 时间戳。"""

    def __init__(self, stream):
        self.stream = stream
        self.at_line_start = True

    def write(self, s):
        if not s:
            return 0
        if self.at_line_start:
            self.stream.write(f"[{time.strftime('%H:%M:%S')}] ")
            self.at_line_start = False
        self.stream.write(s)
        if s.endswith("\n"):
            self.at_line_start = True
        return len(s)

    def flush(self):
        self.stream.flush()

    def isatty(self):
        return getattr(self.stream, "isatty", lambda: False)()


if not isinstance(sys.stdout, TimestampedStream):
    sys.stdout = TimestampedStream(sys.stdout)
    sys.stderr = TimestampedStream(sys.stderr)

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

from screen_dim import ScreenDimmer

# ---------------------------------------------------------------- Windows API

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

user32.OpenInputDesktop.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
user32.OpenInputDesktop.restype = wintypes.HANDLE
user32.GetThreadDesktop.argtypes = [wintypes.DWORD]
user32.GetThreadDesktop.restype = wintypes.HANDLE
user32.CloseDesktop.argtypes = [wintypes.HANDLE]
user32.CloseDesktop.restype = wintypes.BOOL
user32.GetUserObjectInformationW.argtypes = [
    wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID,
    wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
]
user32.GetUserObjectInformationW.restype = wintypes.BOOL
user32.LockWorkStation.argtypes = []
user32.LockWorkStation.restype = wintypes.BOOL
kernel32.GetTickCount.argtypes = []
kernel32.GetTickCount.restype = wintypes.DWORD
kernel32.GetCurrentThreadId.argtypes = []
kernel32.GetCurrentThreadId.restype = wintypes.DWORD


class LASTINPUTINFO(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.UINT), ("dwTime", wintypes.DWORD)]


user32.GetLastInputInfo.argtypes = [ctypes.POINTER(LASTINPUTINFO)]
user32.GetLastInputInfo.restype = wintypes.BOOL

DESKTOP_READOBJECTS = 0x0001
UOI_NAME = 2


def _desktop_name(handle) -> str:
    buf = ctypes.create_unicode_buffer(256)
    needed = wintypes.DWORD()
    if user32.GetUserObjectInformationW(handle, UOI_NAME, buf,
                                        ctypes.sizeof(buf), ctypes.byref(needed)):
        return buf.value
    return ""


def is_workstation_locked() -> bool:
    """判断会话是否锁屏：正常用户桌面名为 Default，锁屏时为 Winlogon/不可打开。

    注意不能只比对「输入桌面 vs 线程桌面」：锁屏时线程桌面名也会变成 Winlogon，
    两者相同反而会误判为未锁屏。
    """
    h_input = user32.OpenInputDesktop(0, False, DESKTOP_READOBJECTS)
    if not h_input:
        return True
    in_name = _desktop_name(h_input)
    user32.CloseDesktop(h_input)
    return (not in_name) or (in_name.lower() != "default")


def seconds_since_input() -> float:
    """距最近一次键盘/鼠标输入的秒数；调用失败时返回 9999。"""
    info = LASTINPUTINFO()
    info.cbSize = ctypes.sizeof(LASTINPUTINFO)
    if not user32.GetLastInputInfo(ctypes.byref(info)):
        return 9999.0
    # GetTickCount 是 32 位毫秒计数，约 49.7 天回绕，用无符号差值处理
    elapsed = (kernel32.GetTickCount() - info.dwTime) & 0xFFFFFFFF
    return elapsed / 1000.0


def lock_workstation(dry_run: bool = False) -> None:
    if dry_run:
        print("[DRY-RUN] 这里会执行锁屏 (LockWorkStation)", flush=True)
        return
    print("[ACTION] 连续无人超时，正在锁屏 ...", flush=True)
    user32.LockWorkStation()


# ------------------------------------------------------------ 摄像头设备枚举


class GUID(ctypes.Structure):
    _fields_ = [("Data1", wintypes.DWORD), ("Data2", wintypes.WORD),
                ("Data3", wintypes.WORD), ("Data4", ctypes.c_ubyte * 8)]


class VARIANT(ctypes.Structure):
    _fields_ = [("vt", wintypes.WORD), ("wReserved1", wintypes.WORD),
                ("wReserved2", wintypes.WORD), ("wReserved3", wintypes.WORD),
                ("union", ctypes.c_void_p * 2)]


def _guid(s: str) -> GUID:
    u = uuid.UUID(s)
    return GUID(u.time_low, u.time_mid, u.time_hi_version,
                (ctypes.c_ubyte * 8)(*u.bytes[8:]))


def _vcall(obj, index: int, restype, *argtypes):
    vtbl = ctypes.cast(obj, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    return ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)(vtbl[index])


def _com_release(obj) -> None:
    if obj and obj.value:
        _vcall(obj, 2, wintypes.ULONG)(obj)


def list_camera_devices():
    """通过 DirectShow 枚举摄像头，返回 [(索引, 设备名称), ...]，与 CAP_DSHOW 索引一致。"""
    ole32 = ctypes.WinDLL("ole32")
    oleaut32 = ctypes.WinDLL("oleaut32")
    ole32.CoCreateInstance.argtypes = [
        ctypes.POINTER(GUID), ctypes.c_void_p, wintypes.DWORD,
        ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p),
    ]
    ole32.CoCreateInstance.restype = ctypes.c_long
    oleaut32.SysFreeString.argtypes = [ctypes.c_wchar_p]
    oleaut32.SysFreeString.restype = ctypes.c_wchar_p

    clsid_enum = _guid("62BE5D10-60EB-11D0-BD3B-00A0C911CE86")  # SystemDeviceEnum
    iid_unknown = _guid("00000000-0000-0000-C000-000000000046")
    cat_video = _guid("860BB310-5D01-11D0-BD3B-00A0C911CE86")   # VideoInputDeviceCategory
    iid_bag = _guid("55272A00-42CB-11CE-8135-00AA004BB851")     # IPropertyBag

    ole32.CoInitialize(None)
    dev_enum = ctypes.c_void_p()
    enum = ctypes.c_void_p()
    devices = []
    try:
        hr = ole32.CoCreateInstance(ctypes.byref(clsid_enum), None, 1,
                                    ctypes.byref(iid_unknown), ctypes.byref(dev_enum))
        if hr != 0:
            return devices
        create_enum = _vcall(dev_enum, 3, ctypes.c_long,
                             ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p), wintypes.DWORD)
        hr = create_enum(dev_enum, ctypes.byref(cat_video), ctypes.byref(enum), 0)
        if hr != 0 or not enum.value:
            return devices

        next_fn = _vcall(enum, 3, ctypes.c_long, wintypes.ULONG,
                         ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(wintypes.ULONG))
        index = 0
        while True:
            moniker = ctypes.c_void_p()
            fetched = wintypes.ULONG()
            hr = next_fn(enum, 1, ctypes.byref(moniker), ctypes.byref(fetched))
            if hr != 0 or not fetched.value:
                break
            pbag = ctypes.c_void_p()
            try:
                bind_fn = _vcall(moniker, 9, ctypes.c_long, ctypes.c_void_p,
                                 ctypes.c_void_p, ctypes.POINTER(GUID),
                                 ctypes.POINTER(ctypes.c_void_p))
                if bind_fn(moniker, None, None, ctypes.byref(iid_bag), ctypes.byref(pbag)) == 0:
                    read_fn = _vcall(pbag, 3, ctypes.c_long, wintypes.LPCWSTR,
                                     ctypes.POINTER(VARIANT), ctypes.c_void_p)
                    var = VARIANT()
                    if read_fn(pbag, "FriendlyName", ctypes.byref(var), None) == 0 and var.union[0]:
                        name = ctypes.wstring_at(var.union[0])
                        oleaut32.SysFreeString(ctypes.cast(var.union[0], ctypes.c_wchar_p))
                        devices.append((index, name))
                        index += 1
            finally:
                _com_release(pbag)
                _com_release(moniker)
        return devices
    finally:
        _com_release(enum)
        _com_release(dev_enum)
        ole32.CoUninitialize()


def resolve_camera(spec: str, devices):
    """把 '0' 或设备名（支持部分匹配）解析为摄像头索引。"""
    spec = spec.strip()
    if spec.isdigit():
        return int(spec)
    if devices:
        low = spec.lower()
        for idx, name in devices:
            if low == name.lower():
                return idx
        for idx, name in devices:
            if low in name.lower():
                return idx
    return None


# ------------------------------------------------------------------ 配置文件

CONFIG_PATH = os.path.join(app_dir(), "config.json")

DEFAULT_CONFIG = {
    "camera": "3",
    "timeout": 30.0,
    "interval": None,          # None = 自动（观察模式全速，实际使用每 1 秒）
    "yolo_conf": 0.5,
    "min_neighbors": 3,
    "detectors": {
        "YOLO": True, "FACE": True, "PROFILE": True, "UPPER": True, "BODY": False,
    },
    "inspect": False,
    "no_preview": False,
    "dry_run": False,
    "debug": False,
    "input_window": 2.0,          # 键鼠活动宽限时长：最近 N 秒内有输入视为有人并重置倒计时
    "sample_truth_window": 2.0,   # 留样真值窗口：最近 N 秒内有输入却判无人时保存为学习样本
    "samples": True,
    "sample_dir": "",   # 空值由 load_config() 解析为 default_sample_dir()
    "enabled": True,
    "autostart": False,
    "autostart_delay": False,
    "startup_delay": 0,
    "use_ir": False,
    "auto_learn": False,
    "auto_learn_every": 10,
    "efficiency_mode": True,  # Windows 效率模式（省电、低调度优先级）
    "gpu_pref": 0,            # 旧版 Windows GPU 偏好（兼容保留）
    "compute_device": "auto", # YOLO 推理设备：auto/dgpu/igpu/cpu
    "installed_models": [],   # 安装时勾选并下载的推理模型档位；空表示开发环境全设备可用
    "model_paths": {},        # 设备档位 -> 模型相对路径，例如 {"dgpu": "models/yolov8s.onnx"}
    "dim_seconds": 3.0,       # 锁屏前倒计时末尾变暗时长（秒）
    "full_speed": False,      # 全速模式：忽略采样间隔，持续全速检测（高性能设备）
}


def load_config(path: str = CONFIG_PATH) -> dict:
    """读取 config.json，缺失或非法字段回退到默认值。"""
    cfg = copy.deepcopy(DEFAULT_CONFIG)
    raw = {}
    try:
        if os.path.isfile(path):
            with open(path, encoding="utf-8") as f:
                data = json.load(f)
            if isinstance(data, dict):
                raw = data
                for key, value in data.items():
                    if key == "detectors" and isinstance(value, dict):
                        cfg["detectors"].update(
                            {k: bool(v) for k, v in value.items()
                             if k in DEFAULT_CONFIG["detectors"]}
                        )
                    elif key in cfg:
                        cfg[key] = value
    except Exception as exc:
        print(f"[WARN] 读取配置文件失败（改用默认配置）: {exc}", flush=True)
    # 兼容旧版 gpu_pref 配置（仅在未显式设置 compute_device 时迁移）
    cd = str(cfg.get("compute_device") or "").strip().lower()
    if cd not in ("auto", "dgpu", "igpu", "cpu") or (
            "compute_device" not in raw and "gpu_pref" in raw):
        cfg["compute_device"] = {1: "igpu", 2: "dgpu"}.get(raw.get("gpu_pref"), "auto")
    # 配置的目录不可写、或落在 U 盘/移动磁盘上时自动回退并写回配置
    sd = str(cfg.get("sample_dir") or "").strip()
    if not _sample_dir_usable(sd):
        fallback = default_sample_dir()
        cfg["sample_dir"] = fallback
        try:
            tmp = path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(cfg, f, ensure_ascii=False, indent=2)
            os.replace(tmp, path)
        except OSError:
            pass
    return cfg


def save_config(cfg: dict, path: str = CONFIG_PATH) -> dict:
    """合并并原子写入 config.json，返回最终生效的配置。"""
    merged = load_config(path)
    for key in DEFAULT_CONFIG:
        if key in cfg:
            if key == "detectors" and isinstance(cfg[key], dict):
                merged["detectors"].update(
                    {k: bool(v) for k, v in cfg[key].items()
                     if k in DEFAULT_CONFIG["detectors"]}
                )
            else:
                merged[key] = cfg[key]
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(merged, f, ensure_ascii=False, indent=2)
    os.replace(tmp, path)
    return merged


# ------------------------------------------------------------------ 人员检测

DETECTOR_META = [
    ("YOLO", "YOLO 人体", (46, 204, 113)),    # 深度学习主检测器（BGR 绿）
    ("FACE", "正脸", (219, 152, 52)),         # BGR 蓝
    ("PROFILE", "侧脸", (15, 196, 241)),      # BGR 黄
    ("UPPER", "上半身", (241, 196, 15)),      # BGR 青
    ("BODY", "HOG 人体", (211, 71, 160)),     # BGR 洋红
]

YOLO_SIZE = 640
YOLO_PERSON_CLASS = 0


def model_path_for_device(cfg, device=None):
    """按安装时勾选的模型清单解析推理设备对应的 ONNX 路径。

    model_paths 由安装器写入；旧版/开发环境未配置时回退默认 yolov8n.onnx。
    若指定设备没有对应模型，则回退到第一个已安装档位。
    """
    paths = cfg.get("model_paths") or {}
    installed = cfg.get("installed_models") or []
    dev = str(device or cfg.get("compute_device") or "auto").lower()
    rel = paths.get(dev)
    if not rel and installed:
        rel = paths.get(installed[0])
    if rel:
        # 优先使用安装目录外置模型（安装器按需下载），再回退内嵌资源
        alt = rel if os.path.isabs(rel) else os.path.join(app_dir(), rel)
        if os.path.isfile(alt):
            return alt
        cand = rel if os.path.isabs(rel) else os.path.join(resource_dir(), rel)
        if os.path.isfile(cand):
            return cand
    return os.path.join(resource_dir(), "models", "yolov8n.onnx")


class PersonDetector:
    """YOLOv8n + Haar/HOG 双模型交叉验证，不识别身份。"""

    def __init__(self, min_neighbors: int = 3, scale_factor: float = 1.1,
                 use_hog: bool = False, yolo_conf: float = 0.5,
                 yolo_model: str = None, compute_device: str = "auto"):
        from yolo_runtime import YoloNet, COMPUTE_DEVICES
        base = cv2.data.haarcascades
        self.min_neighbors = min_neighbors
        self.scale_factor = scale_factor
        self.yolo_conf = yolo_conf
        self.detectors = []
        self.compute_device = (compute_device if compute_device in COMPUTE_DEVICES else "auto")
        self.yolo_backend = "OpenCV DNN · CPU"
        self.debug_mode = False   # 实时调试时完整跑 Haar，保证观察框实时准确
        self._legacy_cache = (0.0, {}, [], {})

        # 安装目录下的外置模型优先，其次内嵌资源（便于按需下载与替换模型）
        model_path = yolo_model or os.path.join(app_dir(), "models", "yolov8n.onnx")
        if not yolo_model and not os.path.isfile(model_path):
            model_path = os.path.join(resource_dir(), "models", "yolov8n.onnx")
        self.model_path = model_path
        yolo_net = None
        if os.path.isfile(model_path):
            try:
                yolo_net = YoloNet(model_path, self.compute_device)
                self.yolo_backend = getattr(yolo_net, "backend", "OpenCV DNN · CPU")
            except Exception as exc:
                print(f"[WARN] YOLO 模型加载失败: {exc}", flush=True)
        else:
            print(f"[WARN] 未找到 YOLO 模型: {model_path}", flush=True)

        yolo_ok = yolo_net is not None
        if not yolo_ok:
            print("[WARN] 已回退到 Haar 检测器（不能可靠识别侧身/背影）", flush=True)
        self.detectors.append({
            "key": "YOLO", "label": "YOLO 人体", "color": (46, 204, 113),
            "enabled": yolo_ok, "weight": 1.0,
            "clf": None, "hog": None, "yolo": yolo_net,
        })

        for key, label, color, filename, weight in (
            ("FACE", "正脸", (219, 152, 52), "haarcascade_frontalface_default.xml", 1.0),
            ("PROFILE", "侧脸", (15, 196, 241), "haarcascade_profileface.xml", 1.0),
            ("UPPER", "上半身", (241, 196, 15), "haarcascade_upperbody.xml", 0.85),
        ):
            path = os.path.join(base, filename)
            clf = cv2.CascadeClassifier(path) if os.path.isfile(path) else None
            if clf is not None and not clf.empty():
                self.detectors.append({
                    "key": key, "label": label, "color": color,
                    # YOLO 可用时默认启用三个 Haar 作交叉验证辅助组（HOG 仍按需开启）
                    "enabled": (not yolo_ok) or key != "BODY",
                    "weight": weight,
                    "clf": clf, "hog": None, "yolo": None,
                })

        hog = cv2.HOGDescriptor()
        hog.setSVMDetector(cv2.HOGDescriptor_getDefaultPeopleDetector())
        self.detectors.append({
            "key": "BODY", "label": "HOG 人体", "color": (211, 71, 160),
            "enabled": use_hog, "weight": 1.0,
            "clf": None, "hog": hog, "yolo": None,
        })

    def toggle(self, key: str) -> bool:
        for d in self.detectors:
            if d["key"] == key:
                d["enabled"] = not d["enabled"]
                self._legacy_cache = (0.0, {}, [], {})
                return d["enabled"]
        return False

    def set_compute_device(self, device: str, model_path: str = None) -> str:
        """热重建 YOLO 推理运行时（可同时切换模型文件）；返回实际生效的后端名称。"""
        from yolo_runtime import YoloNet, COMPUTE_DEVICES
        dev = device if device in COMPUTE_DEVICES else "auto"
        mp = model_path or getattr(self, "model_path", "")
        if not mp or not os.path.isfile(mp):
            return self.yolo_backend
        old = None
        for d in self.detectors:
            if d["key"] == "YOLO":
                old = d["yolo"]
        new = YoloNet(mp, dev)
        for d in self.detectors:
            if d["key"] == "YOLO":
                d["yolo"] = new
                d["enabled"] = True
        if old is not None and hasattr(old, "close"):
            try:
                old.close()
            except Exception:
                pass
        self.compute_device = dev
        self.model_path = mp
        self.yolo_backend = getattr(new, "backend", "OpenCV DNN · CPU")
        return self.yolo_backend

    def detect(self, frame_bgr):
        """返回 (boxes, counts, scores)。boxes: [(x, y, w, h, key), ...]。

        Haar 始终在原始分辨率扫描，不通过降分辨率换速度（会抬高误判率）。
        CPU 优化只做「无判定价值的跳过」：
        - YOLO 未命中时，双门槛下 Haar/HOG 结果不可能改变判定，跳过整组传统检测；
        - 已确认有人且 YOLO 持续命中时，1 秒内复用上次 Haar 结果，避免重复全尺寸扫描；
        - 实时调试（debug_mode=True）时始终完整执行，保证观察框实时准确。
        """
        h, w = frame_bgr.shape[:2]
        counts = {d["key"]: 0 for d in self.detectors}
        boxes = []
        scores = {}
        yolo_boxes = []
        legacy_keys = {"FACE", "PROFILE", "UPPER", "BODY"}
        has_yolo = any(d["enabled"] and d["yolo"] is not None for d in self.detectors)

        for d in self.detectors:
            if not d["enabled"] or d["yolo"] is None:
                continue
            blob = cv2.dnn.blobFromImage(
                frame_bgr, 1 / 255.0, (YOLO_SIZE, YOLO_SIZE),
                swapRB=True, crop=False,
            )
            d["yolo"].setInput(blob)
            out = d["yolo"].forward()[0]
            if out.shape[0] > out.shape[1]:  # (8400, 84) -> (84, 8400)
                out = out.T
            cx, cy, bw, bh = out[:4]
            conf = out[4 + YOLO_PERSON_CLASS]
            keep = np.where(conf >= self.yolo_conf)[0]
            sx, sy = w / YOLO_SIZE, h / YOLO_SIZE
            cand, confs = [], []
            for i in keep:
                x1 = (cx[i] - bw[i] / 2) * sx
                y1 = (cy[i] - bh[i] / 2) * sy
                cand.append([float(x1), float(y1), float(bw[i] * sx), float(bh[i] * sy)])
                confs.append(float(conf[i]))
            if cand:
                idxs = cv2.dnn.NMSBoxes(cand, confs, self.yolo_conf, 0.45)
                for j in np.array(idxs).flatten():
                    x1, y1, rw, rh = cand[j]
                    box = (int(round(x1)), int(round(y1)),
                           int(round(rw)), int(round(rh)), d["key"])
                    yolo_boxes.append(box)
                    scores[box] = confs[j]
            counts[d["key"]] = len(yolo_boxes)

        boxes.extend(yolo_boxes)
        now = time.monotonic()
        cache_t, cache_counts, cache_boxes, cache_scores = getattr(
            self, "_legacy_cache", (0.0, {}, [], {}))
        # 是否跳过传统检测器：YOLO=0 时跳过；已确认有人时 1 秒内复用缓存
        skip_legacy = False
        if not getattr(self, "debug_mode", False) and has_yolo:
            if counts.get("YOLO", 0) == 0:
                skip_legacy = True
            elif now - cache_t < 1.0 and any(cache_counts.get(k, 0) for k in legacy_keys):
                active_legacy = {d["key"] for d in self.detectors
                                 if d["enabled"] and d["key"] in legacy_keys}
                counts.update({k: cache_counts.get(k, 0) for k in active_legacy})
                boxes.extend(b for b in cache_boxes if b[4] in active_legacy)
                scores.update({b: v for b, v in cache_scores.items() if b[4] in active_legacy})
                skip_legacy = True

        if not skip_legacy:
            gray = None
            for d in self.detectors:
                if not d["enabled"] or d["yolo"] is not None:
                    continue
                if d["clf"] is not None:
                    if gray is None:
                        gray = cv2.equalizeHist(cv2.cvtColor(frame_bgr, cv2.COLOR_BGR2GRAY))
                    rects = d["clf"].detectMultiScale(
                        gray,
                        scaleFactor=self.scale_factor,
                        minNeighbors=max(1, int(round(self.min_neighbors * d["weight"]))),
                        minSize=(max(36, int(w * 0.08)), max(36, int(h * 0.08))),
                    )
                    for (x, y, rw, rh) in rects:
                        box = (int(x), int(y), int(rw), int(rh), d["key"])
                        boxes.append(box)
                        scores[box] = 1.0
                elif d["hog"] is not None:
                    # HOG 是传统梯度特征 + 线性 SVM，没有语义理解，竖直矩形高对比物体
                    # （抽纸盒、门框、柜子）容易误检：提高置信度阈值并限制人体长宽比/尺寸。
                    rects, hog_scores = d["hog"].detectMultiScale(
                        frame_bgr, hitThreshold=0.8, winStride=(8, 8),
                        padding=(8, 8), scale=1.05, groupThreshold=2,
                    )
                    for (x, y, rw, rh), score in zip(rects, hog_scores):
                        ratio = rh / max(1, rw)
                        if 1.3 <= ratio <= 3.5 and rh >= h * 0.25:
                            box = (int(x), int(y), int(rw), int(rh), d["key"])
                            boxes.append(box)
                            scores[box] = float(score)
                counts[d["key"]] = sum(1 for b in boxes if b[4] == d["key"])
            self._legacy_cache = (
                now,
                {k: counts.get(k, 0) for k in legacy_keys},
                [b for b in boxes if b[4] in legacy_keys],
                {b: v for b, v in scores.items() if b[4] in legacy_keys},
            )

        # 只合并同一检测器的重复框；YOLO 与各 Haar/HOG 的框全部保留，
        # 便于直观看到双模型交叉验证（判定逻辑仍按 counts 进行）
        priority = {"YOLO": 0, "FACE": 1, "PROFILE": 2, "UPPER": 3, "BODY": 4}
        boxes.sort(key=lambda b: priority.get(b[4], 9))
        merged = []
        for b in boxes:
            x, y, rw, rh, key = b
            dup = False
            for m in merged:
                if m[4] != key:
                    continue
                mx, my, mw, mh, _ = m
                ix = max(0, min(x + rw, mx + mw) - max(x, mx))
                iy = max(0, min(y + rh, my + mh) - max(y, my))
                if ix * iy > 0.5 * min(rw * rh, mw * mh):
                    dup = True
                    break
            if not dup:
                merged.append(b)
        # 大框先画、小框后画，避免小框标签被覆盖
        merged.sort(key=lambda b: b[2] * b[3], reverse=True)
        return merged, counts, scores

    def judge(self, counts: dict, ir_enabled: bool = False):
        """双模型交叉验证：YOLO 与任一启用的 Haar/HOG/IR 同时检出才算有人。
        不要求检出框重叠；若其中一组被全部关闭，降级为单组判定以免误锁屏。
        返回 (person, dual_ready, summary)。
        """
        enabled = {d["key"] for d in self.detectors if d["enabled"]}
        yolo_on = "YOLO" in enabled
        legacy_on = [k for k in ("FACE", "PROFILE", "UPPER", "BODY") if k in enabled]
        if ir_enabled:
            legacy_on.append("IR")
        yolo_hit = yolo_on and counts.get("YOLO", 0) > 0
        legacy_hits = [k for k in legacy_on if counts.get(k, 0) > 0]
        dual_ready = yolo_on and bool(legacy_on)

        if dual_ready:
            person = yolo_hit and bool(legacy_hits)
            legacy_str = ("+".join(f"{k}={counts.get(k, 0)}" for k in legacy_hits)
                          if legacy_hits else "/".join(legacy_on))
            summary = f"YOLO={counts.get('YOLO', 0)} + {legacy_str}"
        else:
            person = yolo_hit or bool(legacy_hits)
            summary = "单组模式（另一组已关闭）"
        return person, dual_ready, summary


# ------------------------------------------------------------------ 调试界面

VIDEO_W, VIDEO_H = 640, 480
PANEL_W = 440
CANVAS_W, CANVAS_H = VIDEO_W + PANEL_W, VIDEO_H
WINDOW_NAME = "Presence Lock - Debug"
DETECTOR_ROWS = [(214 + i * 24, key) for i, (key, _, _) in enumerate(DETECTOR_META)]
SLIDER_Y1, SLIDER_Y2 = 360, 378

C_BG = (24, 26, 32)
C_CARD = (36, 40, 48)
C_BORDER = (62, 68, 80)
C_TEXT = (232, 236, 242)
C_MUTED = (150, 160, 175)
C_GREEN = (46, 204, 113)
C_RED = (231, 76, 60)
C_YELLOW = (241, 196, 15)
C_BLUE = (52, 152, 219)


def load_font(size: int, bold: bool = False):
    candidates = (
        ["C:/Windows/Fonts/msyhbd.ttc", "C:/Windows/Fonts/simhei.ttf"]
        if bold else
        ["C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/simhei.ttf"]
    )
    for path in candidates:
        if os.path.isfile(path):
            try:
                return ImageFont.truetype(path, size)
            except Exception:
                pass
    return ImageFont.load_default()


class DebugPanel:
    """用 PIL 绘制右侧调试面板，并响应鼠标点击。"""

    def __init__(self, detector: PersonDetector, timeout: float):
        self.detector = detector
        self.timeout = timeout
        self.paused = False
        self.interval = 0.0
        self.sample_count = 0
        self.camera_label = ""
        self.events = deque(maxlen=3)
        self.f16 = load_font(16, True)
        self.f14 = load_font(14)
        self.f13 = load_font(13)
        self.f12 = load_font(12)
        self.f18 = load_font(18, True)
        self.px = VIDEO_W + 16
        self.pw = PANEL_W - 32
        self.click_handlers = []
        self.on_camera_reconnect = None
        self.on_open_config = None

    def log(self, text: str) -> None:
        self.events.appendleft(f"{time.strftime('%H:%M:%S')}  {text}")

    def _fit(self, text: str, font, max_w: int) -> str:
        if font.getlength(text) <= max_w:
            return text
        while text and font.getlength(text + "…") > max_w:
            text = text[:-1]
        return text + "…"

    def on_click(self, x: int, y: int) -> None:
        px = x - VIDEO_W
        if px < 0:
            return
        if self.px <= x <= self.px + 96 and 458 <= y <= 480 and self.on_open_config is not None:
            self.on_open_config()
            return
        if 94 <= y <= 114 and self.on_camera_reconnect is not None:
            self.on_camera_reconnect()
            return
        if 340 <= y <= 356:
            delta = 0.05 if px > self.pw / 2 else -0.05
            self.detector.yolo_conf = round(max(0.1, min(0.95, self.detector.yolo_conf + delta)), 2)
            self.log(f"YOLO 置信度阈值 {self.detector.yolo_conf:.2f}")
            return
        for row_y, key in DETECTOR_ROWS:
            if row_y <= y <= row_y + 22:
                state = self.detector.toggle(key)
                self.log(f"检测器 {key}: {'开启' if state else '关闭'}")
                return
        if self.px <= x <= self.px + self.pw and SLIDER_Y1 <= y <= SLIDER_Y2:
            self.detector.min_neighbors = 1 + int(round((x - self.px) / self.pw * 7))
            self.log(f"严格度调整为 {self.detector.min_neighbors}")
            return
        for handler in self.click_handlers:
            handler(px, y)

    def render(self, frame_bgr, boxes, counts, scores, person, remaining,
               fps, detect_ms, frame_count, person_sec, absent_sec,
               gate_summary: str = ""):
        # 视频区：画检测框
        vis = frame_bgr.copy()
        colors = {d["key"]: d["color"] for d in self.detector.detectors}
        for (x, y, w, h, key) in boxes:
            color = colors.get(key, (0, 255, 0))
            cv2.rectangle(vis, (x, y), (x + w, y + h), color, 2)
            conf = scores.get((x, y, w, h, key))
            tag = f"{key} {conf:.2f}" if conf is not None and key == "YOLO" else key
            tag_w = 12 * len(tag) + 8
            cv2.rectangle(vis, (x, max(0, y - 18)), (x + tag_w, max(0, y)), color, -1)
            cv2.putText(vis, tag, (x + 4, max(13, y - 4)),
                        cv2.FONT_HERSHEY_SIMPLEX, 0.45, (20, 20, 20), 1, cv2.LINE_AA)

        canvas = Image.new("RGB", (CANVAS_W, CANVAS_H), C_BG)
        canvas.paste(Image.fromarray(cv2.cvtColor(vis, cv2.COLOR_BGR2RGB)), (0, 0))
        draw = ImageDraw.Draw(canvas)
        px, pw = self.px, self.pw

        # 标题 + 状态条
        draw.text((px, 10), "摄像头 Presence 调试面板", font=self.f18, fill=C_TEXT)
        card_color = (28, 74, 52) if person else (82, 38, 34)
        accent = C_GREEN if person else C_RED
        draw.rounded_rectangle((px, 42, px + pw, 90), radius=8,
                               fill=card_color, outline=accent, width=2)
        title = "检测到有人 -> 保持不锁屏" if person else "未检测到人 -> 倒计时中"
        draw.text((px + 12, 48), title, font=self.f18, fill=accent)
        if not gate_summary:
            gate_summary = self.detector.judge(counts)[2]
        sub = ("双模型确认 " if person else f"距离锁屏 {remaining:.1f} 秒  ") + gate_summary
        if self.paused:
            sub += "  [暂停]"
        draw.text((px + 12, 72), self._fit(sub, self.f12, pw - 24),
                  font=self.f12, fill=C_TEXT)

        # 当前摄像头（已锁定，点击或按 R 重连）
        cam_text = self._fit(self.camera_label, self.f12, pw - 86)
        draw.text((px, 95), cam_text, font=self.f12, fill=C_BLUE)
        draw.text((px + pw - 78, 95), "[已锁定]", font=self.f12, fill=C_MUTED)

        # 倒计时进度条
        ratio = min(1.0, max(0.0, remaining / self.timeout)) if not person else 1.0
        draw.rounded_rectangle((px, 116, px + pw, 134), radius=6, fill=C_CARD, outline=C_BORDER)
        if ratio > 0:
            bar_color = C_GREEN if person else (C_YELLOW if ratio > 0.25 else C_RED)
            draw.rounded_rectangle((px + 2, 118, px + 2 + int((pw - 4) * ratio), 132),
                                   radius=4, fill=bar_color)

        # 运行指标
        mode_txt = "全速" if self.interval <= 0 else f"每 {self.interval:g}s"
        draw.text((px, 142), f"FPS {fps:.1f}   检测 {detect_ms:.0f} ms   采样 {mode_txt}",
                  font=self.f13, fill=C_MUTED)
        draw.text((px, 162), f"持续有人 {person_sec:.1f}s   持续无人 {absent_sec:.1f}s"
                  f"   留样 {self.sample_count}",
                  font=self.f13, fill=C_MUTED)
        draw.text((px, 184), "检测器（1-5 开关，YOLO + 任一 = 有人）", font=self.f13, fill=C_TEXT)

        # 检测器状态行
        for row_y, key in DETECTOR_ROWS:
            d = next((item for item in self.detector.detectors if item["key"] == key), None)
            if d is None:
                continue
            label = d["label"]
            on = d["enabled"]
            draw.rounded_rectangle((px, row_y, px + pw, row_y + 22), radius=4,
                                   fill=C_CARD, outline=C_BORDER)
            draw.text((px + 8, row_y + 2), "[ON ]" if on else "[OFF]",
                      font=self.f13, fill=C_GREEN if on else C_RED)
            draw.text((px + 66, row_y + 2), label, font=self.f13,
                      fill=C_TEXT if on else C_MUTED)
            draw.text((px + pw - 56, row_y + 2), f"{counts.get(key, 0)} 个",
                      font=self.f13, fill=C_TEXT if on else C_MUTED)

        # YOLO 置信度阈值 + Haar 严格度滑块
        nb = self.detector.min_neighbors
        draw.text((px, 340), f"YOLO 阈值 {self.detector.yolo_conf:.2f}（点击或 [ ] 调）"
                  f"  |  严格度 {nb}",
                  font=self.f13, fill=C_TEXT)
        draw.rounded_rectangle((px, SLIDER_Y1, px + pw, SLIDER_Y2), radius=6,
                               fill=C_CARD, outline=C_BORDER)
        knob_x = px + int((nb - 1) / 7 * (pw - 16)) + 8
        draw.rounded_rectangle((px + 4, SLIDER_Y1 + 4, knob_x, SLIDER_Y2 - 4),
                               radius=4, fill=C_BLUE)
        draw.ellipse((knob_x - 7, SLIDER_Y1 + 2, knob_x + 7, SLIDER_Y2 - 2),
                     fill=C_TEXT)

        # 事件日志
        draw.text((px, 386), "最近事件", font=self.f14, fill=C_TEXT)
        for i, text in enumerate(self.events):
            draw.text((px + 4, 406 + i * 18), text, font=self.f12, fill=C_MUTED)

        # 底栏按键说明
        draw.line((px + 4, 458, px + pw - 4, 458), fill=C_BORDER)
        draw.text((px + 4, 462), "[O] 配置  [S] 截图  [P] 暂停  [R] 重连  [Q] 退出",
                  font=self.f12, fill=C_MUTED)

        return cv2.cvtColor(np.array(canvas), cv2.COLOR_RGB2BGR)


# ---------------------------------------------------------------------- 主循环


def open_camera(index: int, width: int, height: int):
    cap = cv2.VideoCapture(index, cv2.CAP_DSHOW)
    if not cap.isOpened():
        cap = cv2.VideoCapture(index)
    if not cap.isOpened():
        return None
    cap.set(cv2.CAP_PROP_FRAME_WIDTH, width)
    cap.set(cv2.CAP_PROP_FRAME_HEIGHT, height)
    cap.set(cv2.CAP_PROP_FPS, 15)
    return cap


def save_snapshot(canvas_bgr, script_dir: str) -> str:
    folder = os.path.join(script_dir, "debug_frames")
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, time.strftime("%Y%m%d_%H%M%S") + ".png")
    cv2.imwrite(path, canvas_bgr)
    return path


class MissedSampleCollector:
    """把「有键鼠输入但程序判无人」的漏检帧留样，供复核与后续学习。"""

    def __init__(self, folder: str, min_gap: float = 3.0, diff_thresh: float = 6.0):
        self.folder = folder
        self.min_gap = min_gap
        self.diff_thresh = diff_thresh
        self.last_time = 0.0
        self.last_thumb = None
        self.count = 0
        os.makedirs(folder, exist_ok=True)
        self.jsonl = os.path.join(folder, "samples.jsonl")

    def maybe_save(self, frame_bgr, boxes, counts, scores, gate_summary,
                   yolo_conf, min_neighbors, idle_sec, now) -> str | None:
        if now - self.last_time < self.min_gap:
            return None
        thumb = cv2.resize(frame_bgr, (160, 120))
        if self.last_thumb is not None:
            diff = float(np.mean(cv2.absdiff(thumb, self.last_thumb)))
            if diff < self.diff_thresh:
                return None
        self.last_time = now
        self.last_thumb = thumb
        self.count += 1

        stamp = time.strftime("%Y%m%d_%H%M%S") + f"_{int(time.time() * 1000) % 1000:03d}"
        raw_path = os.path.join(self.folder, f"{stamp}.jpg")
        try:
            if not cv2.imwrite(raw_path, frame_bgr, [cv2.IMWRITE_JPEG_QUALITY, 90]):
                raise OSError("写入原图失败")

            # 另存一张带框标注图，方便直接核对当时各检测器的输出
            vis = frame_bgr.copy()
            colors = {"YOLO": (46, 204, 113), "FACE": (219, 152, 52),
                      "PROFILE": (15, 196, 241), "UPPER": (241, 196, 15),
                      "BODY": (211, 71, 160)}
            for (x, y, w, h, key) in boxes:
                c = colors.get(key, (0, 255, 0))
                cv2.rectangle(vis, (x, y), (x + w, y + h), c, 2)
                cv2.putText(vis, key, (x + 2, max(14, y - 3)),
                            cv2.FONT_HERSHEY_SIMPLEX, 0.45, c, 1, cv2.LINE_AA)
            ann_path = os.path.join(self.folder, f"{stamp}_annot.jpg")
            if not cv2.imwrite(ann_path, vis, [cv2.IMWRITE_JPEG_QUALITY, 88]):
                raise OSError("写入标注图失败")

            meta = {
                "time": time.strftime("%Y-%m-%d %H:%M:%S"),
                "raw": os.path.basename(raw_path),
                "annotated": os.path.basename(ann_path),
                "gate": gate_summary,
                "counts": counts,
                "yolo_conf": yolo_conf,
                "min_neighbors": min_neighbors,
                "last_input_sec": round(idle_sec, 2),
            }
            with open(self.jsonl, "a", encoding="utf-8") as f:
                f.write(json.dumps(meta, ensure_ascii=False) + "\n")
        except OSError as exc:
            print(f"[WARN] 留样写入失败（E 盘可能不可用）: {exc}", flush=True)
            return None
        return raw_path


def main() -> int:
    parser = argparse.ArgumentParser(description="摄像头有人不锁屏，无人超时自动锁屏（带调试界面）")
    # 可配置参数默认 None：命令行未显式传入时以 config.json 为准
    parser.add_argument("--timeout", type=float, default=None,
                        help="无人多少秒后锁屏（默认 30）")
    parser.add_argument("--interval", type=float, default=None,
                        help="检测间隔秒数；默认 --inspect 全速 0，实际使用 1.0；0 表示全速")
    parser.add_argument("--camera", type=str, default=None,
                        help="摄像头编号或名称（可部分匹配），默认锁定 #3 Integrated Camera")
    parser.add_argument("--list-cameras", action="store_true",
                        help="列出本机所有摄像头编号与名称后退出")
    parser.add_argument("--min-neighbors", type=int, default=None,
                        help="检测严格度 1-8，越大越严格（默认 3）")
    parser.add_argument("--hog", action="store_true", default=None,
                        help="额外启用 HOG 人体检测（加入交叉验证辅助组）")
    parser.add_argument("--yolo-conf", type=float, default=None,
                        help="YOLO 人体置信度阈值 0.1-0.95（默认 0.5）")
    parser.add_argument("--no-preview", action="store_true", default=None,
                        help="不显示调试界面，纯后台运行")
    parser.add_argument("--inspect", action="store_true", default=None,
                        help="纯观察模式：默认暂停锁屏，方便调试摄像头")
    parser.add_argument("--dry-run", action="store_true", default=None,
                        help="测试模式：到时间只打印日志，不真正锁屏")
    parser.add_argument("--input-window", type=float, default=None,
                        help="键鼠输入视为「肯定有人」的时间窗口秒数（默认 2）")
    parser.add_argument("--no-samples", action="store_true", default=None,
                        help="关闭漏检留样（默认开启，保存至 E:\\presence_lock_samples）")
    parser.add_argument("--sample-dir", type=str, default=None,
                        help="漏检样本保存目录（默认 E:\\presence_lock_samples）")
    parser.add_argument("--debug", action="store_true", default=None,
                        help="输出详细控制台日志")
    args = parser.parse_args()

    cfg = load_config()
    def pick(name, fallback):
        value = getattr(args, name)
        return fallback if value is None else value

    timeout = float(pick("timeout", cfg["timeout"]))
    inspect = bool(pick("inspect", cfg["inspect"]))
    no_preview = bool(pick("no_preview", cfg["no_preview"]))
    dry_run = bool(pick("dry_run", cfg["dry_run"]))
    debug = bool(pick("debug", cfg["debug"]))
    camera_spec = str(pick("camera", cfg["camera"]))
    min_neighbors = int(pick("min_neighbors", cfg["min_neighbors"]))
    yolo_conf = float(pick("yolo_conf", cfg["yolo_conf"]))
    input_window = float(pick("input_window", cfg["input_window"]))
    sample_truth_window = float(pick("sample_truth_window",
                                     cfg.get("sample_truth_window", input_window)))
    sample_dir = args.sample_dir or cfg["sample_dir"] or default_sample_dir()
    samples_on = cfg["samples"] if args.no_samples is None else (not args.no_samples)
    detector_flags = dict(DEFAULT_CONFIG["detectors"])
    detector_flags.update(cfg.get("detectors") or {})
    if args.hog is not None:
        detector_flags["BODY"] = bool(args.hog)

    if timeout <= 0:
        parser.error("--timeout 必须大于 0")
    interval_cfg = pick("interval", cfg["interval"])
    if interval_cfg is not None and float(interval_cfg) < 0:
        parser.error("--interval 不能小于 0")
    # 全速模式 / 调试模式不限速；否则默认每 1 秒检测一次
    full_speed = bool(cfg.get("full_speed", False))
    cv2.setNumThreads(0)  # 保持 OpenCV 默认并行度，全分辨率 Haar 不靠压线程省 CPU
    interval = 0.0 if (full_speed or inspect) else (
        (1.0 if interval_cfg is None else float(interval_cfg)))

    script_dir = app_dir()
    devices = list_camera_devices()
    device_names = dict(devices)

    if args.list_cameras:
        print("本机摄像头列表（编号可用于 --camera N，也可用名称关键字）：")
        if not devices:
            print("  (未能枚举设备名称，可直接尝试 --camera 0 / 1 / 2 ...)")
        for idx, name in devices:
            probe = open_camera(idx, VIDEO_W, VIDEO_H)
            status = "可打开" if probe is not None else "占用或不可用"
            if probe is not None:
                probe.release()
            print(f"  #{idx}  {name}  [{status}]")
        return 0

    cam_index = resolve_camera(camera_spec, devices)
    if cam_index is None:
        print(f"[ERROR] 找不到摄像头 '{camera_spec}'。可用设备：", file=sys.stderr)
        for idx, name in devices:
            print(f"  #{idx}  {name}", file=sys.stderr)
        return 1

    detector = PersonDetector(min_neighbors=max(1, min(8, min_neighbors)),
                              use_hog=bool(detector_flags.get("BODY")),
                              yolo_conf=max(0.1, min(0.95, yolo_conf)),
                              yolo_model=model_path_for_device(cfg, cfg.get("compute_device")))
    for d in detector.detectors:
        if d["key"] in detector_flags:
            d["enabled"] = bool(detector_flags[d["key"]]) and (
                d["key"] != "YOLO" or d["yolo"] is not None)
    detector.debug_mode = bool(inspect)

    cap = open_camera(cam_index, VIDEO_W, VIDEO_H)
    if cap is None:
        print(f"[ERROR] 无法打开摄像头 #{cam_index} "
              f"({device_names.get(cam_index, '未知设备')})。请检查是否被其他程序占用，"
              f"或运行 --list-cameras 查看可用设备。", file=sys.stderr)
        return 1

    panel = DebugPanel(detector, timeout)
    panel.paused = inspect
    panel.interval = interval
    panel.camera_label = f"设备 #{cam_index} · {device_names.get(cam_index, '未知设备')}"
    panel.log("监控已启动" + ("（观察模式）" if inspect else ""))

    print(f"[INFO] 监控已启动: 摄像头 #{cam_index} "
          f"({device_names.get(cam_index, '未知设备')}), 无人 {timeout:g} 秒后锁屏"
          + (" [观察模式]" if inspect else "")
          + (" [DRY-RUN]" if dry_run else ""), flush=True)
    legacy_on = [d["key"] for d in detector.detectors
                 if d["enabled"] and d["key"] != "YOLO"]
    print(f"[INFO] 判定规则: YOLO + 传统检测器({'/'.join(legacy_on) or '无'}) "
          f"同时检出才算有人", flush=True)
    print(f"[INFO] 采样间隔: {interval:g} 秒"
          + ("（全速）" if interval <= 0 else "（实际使用省电模式）"), flush=True)
    try:
        collector = None if not samples_on else MissedSampleCollector(sample_dir)
    except OSError as exc:
        collector = None
        print(f"[WARN] 无法创建留样目录 {sample_dir}，已关闭留样: {exc}", flush=True)
    print(f"[INFO] 漏检留样: {'开启 -> ' + sample_dir if collector else '关闭'}"
          f"（{sample_truth_window:g}s 内有键鼠输入且判无人时保存）", flush=True)
    if not no_preview:
        cv2.namedWindow(WINDOW_NAME, cv2.WINDOW_NORMAL)
        cv2.resizeWindow(WINDOW_NAME, CANVAS_W, CANVAS_H)
        cv2.setMouseCallback(WINDOW_NAME,
                             lambda event, x, y, flags, param:
                             panel.on_click(x, y) if event == cv2.EVENT_LBUTTONDOWN else None)

    preview = not no_preview
    last_seen = time.monotonic()
    last_person_change = last_seen
    last_log = 0.0
    frame_count = 0
    locked_state = False
    dry_locked = False
    read_failures = 0
    fps = 0.0
    detect_ms = 0.0
    pause_start = None
    prev_frame_time = last_seen
    hit_times = deque()
    stable_window = 1.5
    prev_stable = None
    last_state_log = 0.0
    state_deferred = False
    last_slow_warn = 0.0
    next_detect = 0.0
    cached_frame = None
    boxes, counts, scores = [], {}, {}
    gate_summary = "等待首帧"
    dual_ready = False
    dimmer = ScreenDimmer(max(1.0, min(15.0, float(cfg.get("dim_seconds") or 3.0))))
    dim_warned = False
    last_grace_log = 0.0
    grace_used = False

    def reconnect_camera():
        """只重新连接锁定的摄像头，不切换到其他设备。"""
        nonlocal cap, last_seen, last_person_change, next_detect
        nonlocal dry_locked, read_failures, hit_times, prev_stable, state_deferred
        new_cap = open_camera(cam_index, VIDEO_W, VIDEO_H)
        if new_cap is None:
            panel.log(f"重连摄像头 #{cam_index} 失败")
            print(f"[WARN] 重连摄像头 #{cam_index} 失败", flush=True)
            return
        cap.release()
        cap = new_cap
        now = time.monotonic()
        last_seen = now
        last_person_change = now
        prev_stable = None
        state_deferred = False
        hit_times.clear()
        dry_locked = False
        read_failures = 0
        next_detect = 0.0
        msg = f"已重连摄像头 #{cam_index}"
        panel.log(msg)
        print(f"[INFO] {msg}", flush=True)

    panel.on_camera_reconnect = reconnect_camera

    def apply_runtime_config(new_cfg):
        """把配置窗口保存的参数立即应用到运行中的监控。"""
        nonlocal cap, cam_index, timeout, interval, interval_cfg, input_window, sample_truth_window
        nonlocal dry_run, debug, sample_dir, samples_on, collector
        nonlocal next_detect, cached_frame, last_seen, last_person_change
        nonlocal prev_stable, state_deferred, hit_times, dry_locked, read_failures

        timeout = float(new_cfg["timeout"])
        interval_cfg = new_cfg["interval"]
        inspect_now = bool(new_cfg["inspect"])
        detector.debug_mode = inspect_now
        full_speed = bool(new_cfg.get("full_speed", False))
        cv2.setNumThreads(0)
        interval = 0.0 if (full_speed or inspect_now) else (
            (1.0 if interval_cfg is None else float(interval_cfg)))
        input_window = float(new_cfg["input_window"])
        sample_truth_window = float(new_cfg.get("sample_truth_window", input_window))
        dry_run = bool(new_cfg["dry_run"])
        debug = bool(new_cfg["debug"])

        panel.timeout = timeout
        panel.interval = interval
        panel.paused = inspect_now
        detector.yolo_conf = max(0.1, min(0.95, float(new_cfg["yolo_conf"])))
        detector.min_neighbors = max(1, min(8, int(new_cfg["min_neighbors"])))
        flags = new_cfg.get("detectors") or {}
        for d in detector.detectors:
            if d["key"] in flags:
                d["enabled"] = bool(flags[d["key"]]) and (
                    d["key"] != "YOLO" or d["yolo"] is not None)

        new_cam = resolve_camera(str(new_cfg["camera"]), devices)
        if new_cam is not None and new_cam != cam_index:
            new_cap = open_camera(new_cam, VIDEO_W, VIDEO_H)
            if new_cap is not None:
                cap.release()
                cap = new_cap
                cam_index = new_cam
                panel.camera_label = (
                    f"设备 #{cam_index} · {device_names.get(cam_index, '未知设备')}"
                )
                now = time.monotonic()
                last_seen = now
                last_person_change = now
                prev_stable = None
                state_deferred = False
                hit_times.clear()
                dry_locked = False
                read_failures = 0
            else:
                panel.log(f"切换摄像头 #{new_cam} 失败，继续使用 #{cam_index}")

        new_dir = str(new_cfg["sample_dir"])
        new_on = bool(new_cfg["samples"])
        if new_dir != sample_dir or new_on != samples_on:
            sample_dir = new_dir
            samples_on = new_on
            collector = None
            if samples_on:
                try:
                    collector = MissedSampleCollector(sample_dir)
                except OSError as exc:
                    print(f"[WARN] 无法创建留样目录 {sample_dir}，已关闭留样: {exc}", flush=True)

        next_detect = 0.0
        cached_frame = None
        msg = (f"配置已生效: 无人 {timeout:g}s 锁屏, 采样 "
               f"{'全速' if interval <= 0 else f'{interval:g}s'}, "
               f"YOLO {detector.yolo_conf:.2f}, 摄像头 #{cam_index}")
        panel.log(msg)
        print(f"[INFO] {msg}", flush=True)

    def open_config_dialog():
        """打开可视化配置窗口（模态），关闭后补偿暂停期间的时间。"""
        nonlocal last_seen, last_person_change
        try:
            import config_ui
            opened = time.monotonic()
            config_ui.open_config_window(
                initial={
                    "camera": str(cam_index),
                    "timeout": timeout,
                    "interval": interval_cfg if interval_cfg is None else interval,
                    "yolo_conf": detector.yolo_conf,
                    "min_neighbors": detector.min_neighbors,
                    "detectors": {d["key"]: d["enabled"] for d in detector.detectors},
                    "inspect": panel.paused,
                    "no_preview": not preview,
                    "dry_run": dry_run,
                    "debug": debug,
                    "input_window": input_window,
                    "sample_truth_window": sample_truth_window,
                    "samples": samples_on,
                    "sample_dir": sample_dir,
                },
                devices=devices,
                on_apply=apply_runtime_config,
            )
            shift = time.monotonic() - opened
            last_seen += shift
            last_person_change += shift
        except Exception as exc:
            panel.log(f"打开配置界面失败: {exc}")
            print(f"[WARN] 打开配置界面失败: {exc}", flush=True)

    panel.on_open_config = open_config_dialog

    try:
        while True:
            if is_workstation_locked():
                if not locked_state:
                    print("[INFO] 检测到会话已锁定，暂停摄像头；解锁后自动恢复。", flush=True)
                    cap.release()
                    dimmer.restore()
                    dim_warned = False
                    locked_state = True
                    dry_locked = False
                time.sleep(2.0)
                continue

            if locked_state:
                cap = open_camera(cam_index, VIDEO_W, VIDEO_H)
                if cap is None:
                    print("[WARN] 解锁后重新打开摄像头失败，2 秒后重试 ...", flush=True)
                    time.sleep(2.0)
                    continue
                last_seen = time.monotonic()
                last_person_change = last_seen
                locked_state = False
                hit_times.clear()
                prev_stable = None
                state_deferred = False
                next_detect = 0.0
                print("[INFO] 会话已解锁，恢复监控。", flush=True)
                panel.log("会话已解锁，恢复监控")

            if cap is None:
                cap = open_camera(cam_index, VIDEO_W, VIDEO_H)
                if cap is None:
                    time.sleep(1.0)
                    continue

            now = time.monotonic()
            t_frame = now
            do_detect = interval <= 0.0 or now >= next_detect
            if do_detect:
                ok, frame = cap.read()
                if not ok:
                    read_failures += 1
                    if read_failures == 1:
                        print("[WARN] 读取摄像头帧失败，正在重试 ...", flush=True)
                    if read_failures >= 10:
                        cap.release()
                        cap = open_camera(cam_index, VIDEO_W, VIDEO_H)
                        read_failures = 0
                        if cap is not None:
                            print("[INFO] 摄像头已重新连接。", flush=True)
                            panel.log("摄像头已重新连接")
                    time.sleep(0.5)
                    continue

                read_ms = (time.monotonic() - t_frame) * 1000
                if read_ms > 300 and time.monotonic() - last_slow_warn > 5:
                    last_slow_warn = time.monotonic()
                    msg = f"读帧耗时 {read_ms:.0f}ms，可能被其他程序占用"
                    print(f"[WARN] {msg}", flush=True)
                    panel.log(msg)

                if read_failures:
                    print("[INFO] 摄像头恢复正常。", flush=True)
                    panel.log("摄像头恢复正常")
                    read_failures = 0

                if frame.shape[1] != VIDEO_W or frame.shape[0] != VIDEO_H:
                    frame = cv2.resize(frame, (VIDEO_W, VIDEO_H))

                t0 = time.monotonic()
                boxes, counts, scores = detector.detect(frame)
                detect_ms = (time.monotonic() - t0) * 1000
                cached_frame = frame
                next_detect = now + interval
                inst_fps = 1.0 / max(0.001, now - prev_frame_time)
                fps = inst_fps if fps == 0.0 else fps * 0.85 + inst_fps * 0.15
                prev_frame_time = now
                frame_count += 1
            else:
                frame = cached_frame

            person, dual_ready, gate_summary = detector.judge(counts)

            # 状态做 1.5 秒平滑：只有持续有人才刷新倒计时，
            # 偶发单帧误检不会把倒计时清零；持续无人满 --timeout 秒才锁屏。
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
                state_deferred = True

            # 检测器偶发抖动时节流状态日志：每 1 秒最多一条，并附上触发的检测器
            if state_deferred and now - last_state_log >= 1.0:
                msg = "检测到有人 -> 保持不锁屏" if stable else "无人 -> 开始倒计时"
                detail = gate_summary + ("" if dual_ready else " [单组模式]")
                print(f"[STATE] {msg}  ({detail})", flush=True)
                panel.log(msg)
                last_state_log = now
                state_deferred = False

            # 键鼠输入是「肯定有人」的免费真值：若此时判无人，留样供复核/学习
            idle_sec = seconds_since_input()
            input_active = idle_sec <= input_window
            sample_active = idle_sec <= sample_truth_window
            if collector is not None and do_detect and not stable and sample_active:
                path = collector.maybe_save(
                    frame, boxes, counts, scores, gate_summary,
                    detector.yolo_conf, detector.min_neighbors, idle_sec, now,
                )
                if path:
                    panel.sample_count = collector.count
                    msg = f"有键鼠输入但判无人 -> 已留样 #{collector.count}"
                    print(f"[SAMPLE] {msg}: {path}", flush=True)
                    panel.log(msg)

            remaining = max(0.0, timeout - (now - last_seen))
            dim_window = min(dimmer.seconds, timeout)
            if remaining >= timeout - 0.5:
                grace_used = False
            # 键鼠活动视为肯定有人，立即清零倒计时
            if not stable and input_active and not panel.paused and not inspect:
                last_seen = now
                remaining = timeout
                if now - last_grace_log > 3.0:
                    last_grace_log = now
                    print("[INFO] 检测到键鼠活动 -> 视为有人，重置倒计时", flush=True)
                    panel.log("检测到键鼠活动 -> 重置倒计时")
            # 暗屏前只记录一次确认提示，不回拨/不续命倒计时，避免 YOLO 单组误报卡死
            elif (not stable and not panel.paused and not inspect and not grace_used
                  and dim_window < remaining <= min(dim_window + 1.0, timeout)
                  and (counts.get("YOLO", 0) > 0 or counts.get("IR", 0) > 0)):
                grace_used = True
                msg = f"暗屏前检测到疑似有人 ({gate_summary}) -> 等待双模型确认，倒计时继续"
                print(f"[INFO] {msg}", flush=True)
                panel.log(msg)

            person_sec = now - last_person_change if stable else 0.0
            absent_sec = now - last_person_change if not stable else 0.0

            # 倒计时末尾调低屏幕亮度提醒；仅在倒计时真正在走时生效，
            # 检测到人或键鼠活动重置倒计时后立即恢复
            if (not panel.paused and not inspect and remaining < timeout
                    and 0 < remaining <= dim_window):
                if dimmer.dim() and not dim_warned:
                    dim_warned = True
                    print(f"[INFO] 倒计时最后 {dim_window:g} 秒，已调低屏幕亮度提醒即将锁屏 (方式: {dimmer.method})", flush=True)
                    panel.log("即将锁屏，已调低屏幕亮度")
            else:
                if dimmer.restore():
                    print("[INFO] 屏幕亮度已恢复", flush=True)
                dim_warned = False

            if debug and now - last_log > 1.0:
                last_log = now
                print(f"[DEBUG] frame={frame_count} boxes={len(boxes)} counts={counts} "
                      f"person={person} stable={stable} remaining={remaining:.1f}s "
                      f"paused={panel.paused} "
                      f"loop_ms={(time.monotonic()-t_frame)*1000:.0f}", flush=True)

            if preview:
                canvas = panel.render(frame, boxes, counts, scores, stable, remaining,
                                      fps, detect_ms, frame_count, person_sec, absent_sec,
                                      gate_summary=gate_summary)
                cv2.imshow(WINDOW_NAME, canvas)
                key = cv2.waitKey(20 if interval <= 0 else 40) & 0xFF
                if key in (ord("q"), 27):
                    print("[INFO] 用户退出。", flush=True)
                    break
                elif key in (ord("1"), ord("2"), ord("3"), ord("4"), ord("5")):
                    idx = key - ord("1")
                    if idx < len(DETECTOR_META):
                        k = DETECTOR_META[idx][0]
                        state = detector.toggle(k)
                        panel.log(f"检测器 {k}: {'开启' if state else '关闭'}")
                elif key in (ord("["), ord("]")):
                    delta = 0.05 if key == ord("]") else -0.05
                    detector.yolo_conf = round(max(0.1, min(0.95, detector.yolo_conf + delta)), 2)
                    panel.log(f"YOLO 置信度阈值 {detector.yolo_conf:.2f}")
                elif key in (ord("+"), ord("="), ord("-"), 82, 84):
                    delta = 1 if key in (ord("+"), ord("="), 82) else -1
                    detector.min_neighbors = max(1, min(8, detector.min_neighbors + delta))
                    panel.log(f"严格度调整为 {detector.min_neighbors}")
                elif key == ord("h"):
                    state = detector.toggle("BODY")
                    panel.log(f"检测器 BODY: {'开启' if state else '关闭'}")
                elif key in (ord("r"), ord("c")):
                    reconnect_camera()
                elif key == ord("s"):
                    path = save_snapshot(canvas, script_dir)
                    panel.log("已保存截图")
                    print(f"[INFO] 截图已保存: {path}", flush=True)
                elif key == ord("o"):
                    open_config_dialog()
                elif key == ord("p"):
                    panel.paused = not panel.paused
                    if panel.paused:
                        pause_start = now
                    elif pause_start is not None:
                        shift = now - pause_start
                        last_seen += shift
                        last_person_change += shift
                    panel.log("锁屏已暂停" if panel.paused else "锁屏已恢复")
                    print(f"[INFO] 锁屏{'暂停' if panel.paused else '恢复'}", flush=True)
                elif cv2.getWindowProperty(WINDOW_NAME, cv2.WND_PROP_VISIBLE) < 1:
                    preview = False
                    cv2.destroyAllWindows()
                    print("[INFO] 调试窗已关闭，转入后台运行（按 Ctrl+C 退出）。", flush=True)

            if not preview:
                time.sleep(0.05 if interval <= 0 else 0.1)

            if not panel.paused and remaining <= 0:
                if dry_run:
                    if not dry_locked:
                        lock_workstation(dry_run=True)
                        panel.log("[DRY-RUN] 触发锁屏")
                        dry_locked = True
                    time.sleep(2.0)
                else:
                    # 先释放摄像头，避免 Windows Hello 在锁屏时提示相机被占用
                    cap.release()
                    cap = None
                    dimmer.restore()
                    dim_warned = False
                    time.sleep(0.4)
                    lock_workstation(dry_run=False)
                    panel.log("已锁屏")
                    time.sleep(1.5)
                    if not is_workstation_locked():
                        cap = open_camera(cam_index, VIDEO_W, VIDEO_H)

    except KeyboardInterrupt:
        print("[INFO] 用户中断，退出。", flush=True)
    finally:
        cap.release()
        dimmer.restore()
        if preview:
            cv2.destroyAllWindows()
    return 0


if __name__ == "__main__":
    sys.exit(main())
