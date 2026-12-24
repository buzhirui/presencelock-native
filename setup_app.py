#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# 文件：setup_app.py — 免提权安装器主脚本：解压程序包、按需下载模型、保留配置、静默安装与自动更新重启
"""
PresenceLock 免提权 Windows 安装器（单文件 exe）

默认安装到 %LOCALAPPDATA%\\Programs\\PresenceLock，无需管理员权限。
支持命令行静默安装/卸载，便于自动化验证：
  PresenceLock_Setup.exe --install-dir D:\\test --no-gui --no-shortcuts
  PresenceLock_Setup.exe --uninstall --install-dir D:\\test --no-gui
"""

import argparse
import ctypes
import json
import os
import shutil
import subprocess
import sys
import time
import urllib.request
import zipfile
from ctypes import wintypes

import native_wizard
from winreg import (
    HKEY_CURRENT_USER, REG_DWORD, REG_SZ,
    CloseKey, CreateKey, DeleteKey, OpenKey, QueryValueEx, SetValueEx,
)

APP_NAME = "PresenceLock"
APP_VERSION = "2.1.7"
UNINSTALL_KEY = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\PresenceLock"
DEFAULT_DIR = os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")),
                           "Programs", "PresenceLock")

# 可选模型目录：YOLO 核心档按检测到的 GPU 选择，人脸/姿态增补组件按需勾选。
# 所有模型在安装阶段联网下载，从而把模型从安装包中剥离。
MODEL_CATALOG = {
    "dgpu": {
        "label": "独显 · 高精度人体模型（YOLOv8s）",
        "file": "yolov8s.onnx",
        "url": "https://modelscope.cn/models/CVHub520/yolov8s/resolve/master/yolov8s.onnx",
        "size": 44824458,
        "desc": "独显推理：更大更准，侧身 / 暗光 / 远距离更稳",
        "tier": "core",
    },
    "igpu": {
        "label": "集显 · 均衡模型（YOLOv8n）",
        "file": "yolov8n.onnx",
        "url": "https://modelscope.cn/models/CVHub520/yolov8n/resolve/master/yolov8n.onnx",
        "size": 12805802,
        "desc": "与 CPU 共用同一文件（内部档位，不单独显示）",
        "tier": "hidden",
    },
    "cpu": {
        "label": "集显 / CPU · 通用人体模型（YOLOv8n）",
        "file": "yolov8n.onnx",
        "url": "https://modelscope.cn/models/CVHub520/yolov8n/resolve/master/yolov8n.onnx",
        "size": 12805802,
        "desc": "集显与纯 CPU 共用，体积小、常驻省电",
        "tier": "core",
    },
    "scrfd": {
        "label": "人脸增强 · SCRFD 2.5G",
        "file": "scrfd_2.5g_640.onnx",
        "url": "https://bj.bcebos.com/paddlehub/fastdeploy/scrfd_2.5g_shape640x640.onnx",
        "size": 2702165,
        "desc": "替代内置 YuNet：侧脸 / 小脸 / 遮挡更准，同样走 DirectML",
        "tier": "addon",
    },
    "pose": {
        "label": "姿态兜底 · YOLOv8n-pose",
        "file": "yolov8n-pose.onnx",
        "url": "https://modelscope.cn/models/Xenova/yolov8n-pose/resolve/master/onnx/model.onnx",
        "size": 13484153,
        "desc": "用人体骨架关键点确认存在，减少背身 / 半遮挡时的误判",
        "tier": "addon",
    },
    "ir": {
        "label": "红外辅助（无需下载模型）",
        "file": "",
        "url": "",
        "size": 0,
        "desc": "开启红外摄像头辅助通道，暗光 / 关灯时多一路信号",
        "tier": "addon",
    },
}
MODEL_ORDER = ("dgpu", "igpu", "cpu", "scrfd", "pose", "ir")
CORE_KEYS = ("dgpu", "cpu")
ADDON_KEYS = ("scrfd", "pose", "ir")


def detect_gpu_options():
    """返回 {'discrete': {...}|None, 'integrated': {...}|None}。"""
    out = {"discrete": None, "integrated": None}
    try:
        import gpu_select
        gpus = gpu_select.list_physical_gpus()
    except Exception:
        return out
    for g in gpus:
        key = "discrete" if g.get("discrete") else "integrated"
        if out[key] is None:
            out[key] = {"name": g.get("name", ""), "vendor": g.get("vendor", "")}
    return out


def core_model_keys(gpus=None):
    """核心 YOLO 档位（集显与 CPU 共用同一模型文件，合并为一个勾选项）。"""
    gpus = gpus or detect_gpu_options()
    keys = []
    if gpus.get("discrete"):
        keys.append("dgpu")
    keys.append("cpu")
    return keys


def available_model_keys(gpus=None):
    """按本机硬件返回全部可勾选项：核心 YOLO 档 + 按需增补组件。"""
    return list(core_model_keys(gpus)) + list(ADDON_KEYS)


def download_model(key: str, dest_dir: str, progress=None) -> str:
    """下载指定档位模型到 dest_dir，支持断点续传与大小校验，返回目标路径。"""
    info = MODEL_CATALOG[key]
    os.makedirs(dest_dir, exist_ok=True)
    dest = os.path.join(dest_dir, info["file"])
    part = dest + ".part"
    expected = int(info["size"])
    url = info["url"]

    if os.path.isfile(dest) and os.path.getsize(dest) == expected:
        return dest

    last_err = None
    for attempt in range(3):
        have = os.path.getsize(part) if os.path.isfile(part) else 0
        if have > expected or have < 0:
            have = 0
        headers = {"User-Agent": "Mozilla/5.0 PresenceLock-Setup"}
        if have:
            headers["Range"] = f"bytes={have}-"
        try:
            req = urllib.request.Request(url, headers=headers)
            with urllib.request.urlopen(req, timeout=60) as resp:
                total = int(resp.headers.get("Content-Length") or 0)
                if have and resp.status == 206:
                    total += have
                elif have:
                    have = 0  # 服务器不支持续传，从头下载
                mode = "ab" if have else "wb"
                with open(part, mode) as f:
                    done = have
                    while True:
                        block = resp.read(262144)
                        if not block:
                            break
                        f.write(block)
                        done += len(block)
                        if progress and total:
                            progress(f"正在下载 {info['label']} ...",
                                     min(99, int(100 * done / total)))
            if os.path.getsize(part) != expected:
                raise IOError(f"模型大小不符: {os.path.getsize(part)} != {expected}")
            os.replace(part, dest)
            return dest
        except Exception as exc:
            last_err = exc
            if progress:
                progress(f"下载 {info['label']} 失败，正在重试 ({attempt + 1}/3) ...", None)
            time.sleep(1.0)
    raise RuntimeError(f"下载模型失败（{info['label']}）: {last_err}")


# ------------------------------------------------------------------ 工具

# 判断当前是否运行在 PyInstaller 打包环境中
def is_frozen() -> bool:
    return bool(getattr(sys, "frozen", False))


# 把相对资源路径解析为源码或打包内路径
def resource_path(rel: str) -> str:
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(base, rel)


# 定位包含主程序与资源 payload_zip 压缩包
def payload_zip() -> str:
    p = resource_path(os.path.join("payload", "PresenceLock.zip"))
    if os.path.isfile(p):
        return p
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), "dist", "PresenceLock.zip")


# 定位应用图标文件
def icon_file() -> str:
    p = resource_path("app_icon.ico")
    if os.path.isfile(p):
        return p
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), "app_icon.ico")


# 返回当前用户开始菜单程序目录
def start_menu_dir() -> str:
    return os.path.join(os.environ.get("APPDATA", os.path.expanduser("~")),
                        "Microsoft", "Windows", "Start Menu", "Programs", APP_NAME)


# 返回当前用户桌面目录
def desktop_dir() -> str:
    return os.path.join(os.environ.get("USERPROFILE", os.path.expanduser("~")), "Desktop")


# ------------------------------------------------------------------ COM 快捷方式（纯 ctypes，无外部依赖）

class GUID(ctypes.Structure):
    _fields_ = [("Data1", wintypes.DWORD), ("Data2", wintypes.WORD),
                ("Data3", wintypes.WORD), ("Data4", ctypes.c_ubyte * 8)]


# 把 GUID 字符串转为 Windows GUID 结构
def _guid(text: str) -> GUID:
    text = text.strip("{}")
    p1, p2, p3, p4, p5 = text.split("-")
    g = GUID()
    g.Data1 = int(p1, 16)
    g.Data2 = int(p2, 16)
    g.Data3 = int(p3, 16)
    rest = bytes.fromhex(p4 + p5)
    for i, b in enumerate(rest):
        g.Data4[i] = b
    return g


# 通过虚函数表索引调用 COM 接口方法
def _vcall(ptr, index: int, restype, *argtypes):
    vtbl = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    fn = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)(vtbl[index])
    return fn


CLSID_SHELL_LINK = _guid("00021401-0000-0000-C000-000000000046")
IID_ISHELLLINKW = _guid("000214F9-0000-0000-C000-000000000046")
IID_IPERSISTFILE = _guid("0000010B-0000-0000-C000-000000000046")


# 创建 Windows .lnk 快捷方式
def create_shortcut(lnk_path: str, target: str, workdir: str,
                    icon: str = None, desc: str = "") -> bool:
    """用 IShellLinkW + IPersistFile 创建 .lnk 快捷方式。"""
    ole32 = ctypes.WinDLL("ole32")
    ole32.CoInitialize(None)
    p = ctypes.c_void_p()
    hr = ole32.CoCreateInstance(ctypes.byref(CLSID_SHELL_LINK), None, 1,
                                ctypes.byref(IID_ISHELLLINKW), ctypes.byref(p))
    if hr != 0 or not p.value:
        return False
    try:
        # IShellLinkW 虚表顺序：Get 在前、Set 在后
        d = _vcall(p, 7, ctypes.c_long, wintypes.LPCWSTR)                       # SetDescription
        wd = _vcall(p, 9, ctypes.c_long, wintypes.LPCWSTR)                      # SetWorkingDirectory
        sp = _vcall(p, 20, ctypes.c_long, wintypes.LPCWSTR)                     # SetPath
        si = _vcall(p, 17, ctypes.c_long, wintypes.LPCWSTR, ctypes.c_int)       # SetIconLocation
        if desc:
            d(p, desc)
        wd(p, workdir)
        sp(p, target)
        if icon and os.path.isfile(icon):
            si(p, icon, 0)
        qi = _vcall(p, 0, ctypes.c_long, ctypes.POINTER(GUID),
                    ctypes.POINTER(ctypes.c_void_p))
        pf = ctypes.c_void_p()
        if qi(p, ctypes.byref(IID_IPERSISTFILE), ctypes.byref(pf)) != 0:
            return False
        try:
            save = _vcall(pf, 6, ctypes.c_long, wintypes.LPCWSTR, wintypes.BOOL)
            return save(pf, lnk_path, True) == 0
        finally:
            rel = _vcall(pf, 2, wintypes.ULONG)
            rel(pf)
    finally:
        rel = _vcall(p, 2, wintypes.ULONG)
        rel(p)
        ole32.CoUninitialize()


# ------------------------------------------------------------------ 注册表

# 写入「添加/删除程序」卸载注册信息
def write_uninstall_registry(install_dir: str) -> None:
    key = CreateKey(HKEY_CURRENT_USER, UNINSTALL_KEY)
    try:
        SetValueEx(key, "DisplayName", 0, REG_SZ, f"{APP_NAME} 摄像头存在检测锁屏")
        SetValueEx(key, "DisplayVersion", 0, REG_SZ, APP_VERSION)
        SetValueEx(key, "Publisher", 0, REG_SZ, "WorkBuddy")
        SetValueEx(key, "InstallLocation", 0, REG_SZ, install_dir)
        SetValueEx(key, "UninstallString", 0, REG_SZ,
                   f'"{os.path.join(install_dir, "PresenceLock_Uninstall.exe")}"')
        SetValueEx(key, "DisplayIcon", 0, REG_SZ,
                   os.path.join(install_dir, "app_icon.ico"))
        SetValueEx(key, "NoModify", 0, REG_DWORD, 1)
        SetValueEx(key, "NoRepair", 0, REG_DWORD, 1)
    finally:
        CloseKey(key)


# 删除卸载注册信息
def remove_uninstall_registry() -> None:
    try:
        DeleteKey(HKEY_CURRENT_USER, UNINSTALL_KEY)
    except OSError:
        pass


# 从注册表读取已安装目录
def read_install_dir() -> str:
    try:
        key = OpenKey(HKEY_CURRENT_USER, UNINSTALL_KEY)
        try:
            val, _ = QueryValueEx(key, "InstallLocation")
            return val
        finally:
            CloseKey(key)
    except OSError:
        return ""


# 从注册表读取已安装版本号
def read_installed_version() -> str:
    try:
        key = OpenKey(HKEY_CURRENT_USER, UNINSTALL_KEY)
        try:
            val, _ = QueryValueEx(key, "DisplayVersion")
            return val or ""
        finally:
            CloseKey(key)
    except OSError:
        return ""


def detect_existing_install() -> str:
    """识别原有安装目录：卸载注册表优先，其次扫描常见位置与安装器所在目录。"""
    candidates = [
        read_install_dir(),
        DEFAULT_DIR,
        os.path.join(os.environ.get("PROGRAMFILES", ""), APP_NAME),
        os.path.dirname(os.path.abspath(sys.executable)),
    ]
    for d in candidates:
        if d and os.path.isfile(os.path.join(d, "PresenceLock.exe")):
            return os.path.abspath(d)
    return ""


class _ProcessEntry32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wintypes.DWORD),
        ("cntUsage", wintypes.DWORD),
        ("th32ProcessID", wintypes.DWORD),
        ("th32DefaultHeapID", ctypes.c_void_p),
        ("th32ModuleID", wintypes.DWORD),
        ("cntThreads", wintypes.DWORD),
        ("th32ParentProcessID", wintypes.DWORD),
        ("pcPriClassBase", ctypes.c_long),
        ("dwFlags", wintypes.DWORD),
        ("szExeFile", wintypes.WCHAR * 260),
    ]


def stop_running_app(install_dir: str) -> None:
    """覆盖安装前结束安装目录内正在运行的 PresenceLock 进程，释放 exe/DLL 占用。"""
    try:
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
        snap = k32.CreateToolhelp32Snapshot(0x2, 0)  # TH32CS_SNAPPROCESS
        if snap == wintypes.HANDLE(-1).value or not snap:
            return
        k32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(_ProcessEntry32W)]
        k32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(_ProcessEntry32W)]
        k32.OpenProcess.restype = wintypes.HANDLE
        k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        k32.QueryFullProcessImageNameW.argtypes = [
            wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
        k32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
        prefix = os.path.normcase(os.path.abspath(install_dir)) + os.sep
        try:
            entry = _ProcessEntry32W()
            entry.dwSize = ctypes.sizeof(_ProcessEntry32W)
            ok = k32.Process32FirstW(snap, ctypes.byref(entry))
            while ok:
                if entry.szExeFile.lower() in ("presencelock.exe", "presencelock_uninstall.exe"):
                    h = k32.OpenProcess(0x1000 | 0x0001, False, entry.th32ProcessID)
                    if h:
                        try:
                            buf = ctypes.create_unicode_buffer(32768)
                            size = wintypes.DWORD(len(buf))
                            if k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size)):
                                if os.path.normcase(os.path.abspath(buf.value)).startswith(prefix):
                                    k32.TerminateProcess(h, 0)
                        finally:
                            k32.CloseHandle(h)
                ok = k32.Process32NextW(snap, ctypes.byref(entry))
        finally:
            k32.CloseHandle(snap)
        time.sleep(0.6)
    except Exception:
        pass


# ------------------------------------------------------------------ 安装 / 卸载

# 执行解压、模型下载、快捷方式与注册表写入
def do_install(install_dir: str, desktop: bool = True, shortcuts: bool = True,
               models=None, progress=None) -> None:
    # 向安装向导回调进度文本与百分比
    def report(text, pct=None):
        if progress:
            progress(text, pct)

    zpath = payload_zip()
    if not os.path.isfile(zpath):
        raise FileNotFoundError(f"找不到内置程序包: {zpath}")

    # 清理上一次卸载可能残留的临时清理程序
    old_helper = os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")),
                              "Programs", "PresenceLock_Cleanup.exe")
    if os.path.isfile(old_helper):
        try:
            os.remove(old_helper)
        except OSError:
            pass

    # 覆盖安装：保留用户配置，结束正在运行的旧实例以释放文件占用
    cfg_path = os.path.join(install_dir, "resources", "backend", "config.json")
    saved_cfg = None
    if os.path.isfile(cfg_path):
        try:
            with open(cfg_path, "rb") as f:
                saved_cfg = f.read()
        except OSError:
            pass
    if os.path.isdir(install_dir):
        stop_running_app(install_dir)

    report("正在解压程序文件 ...", 10)
    os.makedirs(install_dir, exist_ok=True)
    with zipfile.ZipFile(zpath) as z:
        names = [n for n in z.namelist() if not n.endswith("/")]
        # zip 内顶层为 PresenceLock/，剥掉这一层
        for i, name in enumerate(names):
            rel = name.split("/", 1)[1] if "/" in name else name
            if not rel:
                continue
            # 模型按需下载，安装包内不携带 .onnx，以减小安装包体积
            if rel.startswith("resources/backend/models/") and rel.lower().endswith(".onnx"):
                continue
            dest = os.path.join(install_dir, rel)
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            for attempt in range(20):
                try:
                    with z.open(name) as src, open(dest, "wb") as dst:
                        shutil.copyfileobj(src, dst)
                    break
                except PermissionError:
                    if attempt == 19:
                        raise
                    time.sleep(0.5)
            if progress and i % 150 == 0:
                progress(f"正在解压程序文件 ... ({i}/{len(names)})",
                         10 + int(65 * i / max(1, len(names))))

    if saved_cfg is not None:
        try:
            with open(cfg_path, "wb") as f:
                f.write(saved_cfg)
            report("已保留原有配置 ...", 76)
        except OSError:
            pass

    # 清理旧版 Electron + Python 后端遗留文件，避免覆盖安装后白占空间
    legacy_files = [
        "LICENSE", "LICENSES.chromium.html", "chrome_100_percent.pak",
        "chrome_200_percent.pak", "d3dcompiler_47.dll", "ffmpeg.dll",
        "icudtl.dat", "libEGL.dll", "libGLESv2.dll", "resources.pak",
        "snapshot_blob.bin", "v8_context_snapshot.bin", "vk_swiftshader.dll",
        "vk_swiftshader_icd.json", "vulkan-1.dll", "config.json",
        "PresenceLockConfig.exe", "PresenceLockInspect.exe",
        "resources/backend/PresenceLock.exe",
    ]
    legacy_dirs = ["_internal", "locales", "resources/app", "resources/backend/_internal"]
    for rel in legacy_files:
        p = os.path.join(install_dir, *rel.split("/"))
        if os.path.isfile(p):
            try:
                os.remove(p)
            except OSError:
                pass
    for rel in legacy_dirs:
        p = os.path.join(install_dir, *rel.split("/"))
        if os.path.isdir(p):
            shutil.rmtree(p, ignore_errors=True)

    # 按勾选的设备下载对应模型，并把已安装模型清单写入配置；
    # 未勾选的设备不会出现在主界面的推理设备选项中。
    gpus = detect_gpu_options()
    if models is None:
        model_keys = available_model_keys(gpus)
    else:
        model_keys = [k for k in MODEL_ORDER if k in models]
    if not any(k in CORE_KEYS for k in model_keys):
        raise RuntimeError("请至少选择一个核心人体模型")

    model_dir = os.path.join(install_dir, "resources", "backend", "models")
    unique_keys, seen_files = [], set()
    for key in model_keys:
        fname = MODEL_CATALOG[key]["file"]
        if fname and fname not in seen_files:
            seen_files.add(fname)
            unique_keys.append(key)
    for idx, key in enumerate(unique_keys):
        download_model(
            key, model_dir,
            progress=lambda text, pct, i=idx, n=len(unique_keys): report(
                text, 76 + int(14 * (i + (pct or 0) / 100.0) / max(1, n))))
    # 清理未勾选的旧模型文件，避免覆盖安装后残留
    if os.path.isdir(model_dir):
        for fname in os.listdir(model_dir):
            if fname.lower().endswith(".onnx") and fname not in seen_files:
                try:
                    os.remove(os.path.join(model_dir, fname))
                except OSError:
                    pass
    # 清理旧版内嵌在 _internal/models 中的模型，确保始终使用按需下载的外置模型
    emb_dir = os.path.join(install_dir, "resources", "backend", "_internal", "models")
    if os.path.isdir(emb_dir):
        for fname in os.listdir(emb_dir):
            if fname.lower().endswith(".onnx"):
                try:
                    os.remove(os.path.join(emb_dir, fname))
                except OSError:
                    pass
    try:
        with open(cfg_path, "r", encoding="utf-8") as f:
            cfg = json.load(f)
        if not isinstance(cfg, dict):
            cfg = {}
        cfg.setdefault("sample_truth_window", cfg.get("input_window", 2.0))
        installed = [k for k in model_keys if k in ("dgpu", "igpu", "cpu", "scrfd", "pose")]
        # 通用档与集显共用 yolov8n.onnx：勾选一次即在程序内同时开放集显与 CPU 选项
        if "cpu" in installed and gpus.get("integrated") and "igpu" not in installed:
            installed.append("igpu")
        installed = [k for k in MODEL_ORDER if k in installed]
        cfg["installed_models"] = installed
        cfg["model_paths"] = {k: "models/" + MODEL_CATALOG[k]["file"]
                              for k in installed if MODEL_CATALOG[k]["file"]}
        if cfg.get("compute_device") not in installed or cfg.get("compute_device") not in CORE_KEYS:
            cfg["compute_device"] = next((k for k in installed if k in CORE_KEYS), "cpu")
        cfg["gpu_pref"] = {"dgpu": 2, "igpu": 1, "cpu": 0}.get(cfg["compute_device"], 0)
        cfg["face_model"] = "scrfd" if "scrfd" in installed else "yunet"
        cfg.setdefault("detectors", {})
        cfg["detectors"]["POSE"] = "pose" in installed
        cfg["use_ir"] = "ir" in model_keys
        cfg["model_preset"] = ("high_recall" if ("scrfd" in installed and "pose" in installed)
                               else "balanced")
        with open(cfg_path, "w", encoding="utf-8") as f:
            json.dump(cfg, f, ensure_ascii=False, indent=1)
    except Exception as exc:
        report(f"写入模型配置失败: {exc}", 90)

    ico = icon_file()
    if ico and os.path.isfile(ico):
        shutil.copy2(ico, os.path.join(install_dir, "app_icon.ico"))

    # 安装器自身复制一份作为卸载程序；同版本覆盖时内容一致则跳过，避免旧文件被占用导致失败
    if is_frozen():
        uninstall_exe = os.path.join(install_dir, "PresenceLock_Uninstall.exe")
        same = False
        if os.path.isfile(uninstall_exe):
            try:
                if os.path.getsize(uninstall_exe) == os.path.getsize(sys.executable):
                    import hashlib
                    # 计算本地文件的 SHA-256 校验和
                    def _sha256_file(p):
                        h = hashlib.sha256()
                        with open(p, "rb") as f:
                            while True:
                                block = f.read(4 * 1024 * 1024)
                                if not block:
                                    break
                                h.update(block)
                        return h.digest()
                    same = _sha256_file(uninstall_exe) == _sha256_file(sys.executable)
            except OSError:
                pass
        if not same:
            for attempt in range(20):
                try:
                    shutil.copy2(sys.executable, uninstall_exe)
                    break
                except PermissionError:
                    if attempt == 19:
                        raise
                    time.sleep(0.5)

    report("正在创建快捷方式 ...", 92)
    if shortcuts:
        sm = start_menu_dir()
        os.makedirs(sm, exist_ok=True)
        entries = [
            ("PresenceLock.lnk", "PresenceLock.exe"),
            ("卸载 PresenceLock.lnk", "PresenceLock_Uninstall.exe"),
        ]
        for label, exe in entries:
            target = os.path.join(install_dir, exe)
            if os.path.isfile(target):
                create_shortcut(os.path.join(sm, label), target, install_dir,
                                os.path.join(install_dir, "app_icon.ico"),
                                f"{APP_NAME} - {label[:-4]}")
        if desktop:
            os.makedirs(desktop_dir(), exist_ok=True)
            create_shortcut(os.path.join(desktop_dir(), "PresenceLock.lnk"),
                            os.path.join(install_dir, "PresenceLock.exe"),
                            install_dir, os.path.join(install_dir, "app_icon.ico"),
                            "PresenceLock 摄像头存在检测锁屏")

    write_uninstall_registry(install_dir)
    report("安装完成", 100)


# 卸载程序、快捷方式与注册表项
def do_uninstall(install_dir: str, shortcuts: bool = True) -> None:
    if shortcuts:
        sm = start_menu_dir()
        if os.path.isdir(sm):
            shutil.rmtree(sm, ignore_errors=True)
        desk_lnk = os.path.join(desktop_dir(), "PresenceLock.lnk")
        if os.path.isfile(desk_lnk):
            try:
                os.remove(desk_lnk)
            except OSError:
                pass
    remove_uninstall_registry()

    # Windows 不允许删除正在运行的 exe：把卸载器复制到用户程序目录，
    # 由独立进程随后删除安装目录并自删，保证卸载后安装目录干净。
    if is_frozen() and install_dir and os.path.isdir(install_dir):
        import subprocess
        helper_dir = os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")),
                                  "Programs")
        os.makedirs(helper_dir, exist_ok=True)
        tmp = os.path.join(helper_dir, "PresenceLock_Cleanup.exe")
        try:
            if os.path.isfile(tmp):
                os.remove(tmp)
            shutil.copy2(sys.executable, tmp)
            subprocess.Popen([tmp, "--cleanup-dir", install_dir],
                             close_fds=True)
            return
        except OSError:
            pass

    if install_dir and os.path.isdir(install_dir):
        shutil.rmtree(install_dir, ignore_errors=True)


# ------------------------------------------------------------------ GUI

def _run_native_wizard(uninstall: bool, install_dir: str) -> int:
    """Windows 原生 Win32 多步安装向导，免提权、无 Electron 解压等待。"""
    existing = detect_existing_install()
    gpus = detect_gpu_options()
    keys = available_model_keys(gpus)
    core_keys = core_model_keys(gpus)
    addon_keys = list(ADDON_KEYS)
    model_mb = sum(MODEL_CATALOG[k]["size"] for k in core_keys) / 1048576

    # disk 输出 Info 级日志
    def disk_info(d):
        try:
            free_gb = shutil.disk_usage(d or os.path.expanduser("~")).free / (1024 ** 3)
        except OSError:
            free_gb = 0.0
        return {"required_mb": 60.0 + model_mb, "free_gb": round(free_gb, 1)}

    ctx = {}

    # 生成安装前确认页的摘要文本
    def ready_summary(chosen, size_mb, desktop, launch):
        # 用户在「选择安装位置」页可能修改了目录，必须读取向导当前值而非初始默认值
        current_dir = ctx.get("install_dir") or install_dir
        overwriting = (bool(existing) and
                       os.path.normcase(os.path.abspath(current_dir)) ==
                       os.path.normcase(os.path.abspath(existing)))
        return (
            f"安装目录：{current_dir}\n"
            f"安装方式：{'覆盖安装（保留原有配置与留样）' if overwriting else '全新安装'}\n"
            f"推理模型：{chosen}（安装时下载约 {size_mb:.1f} MB）\n"
            f"附加任务：{'创建桌面快捷方式' if desktop else '不创建桌面快捷方式'}；"
            f"{'安装完成后运行 PresenceLock' if launch else '安装完成后不自动运行'}"
        )

    dir_desc = ("安装程序将把 PresenceLock 安装到以下目录。要安装到另一个目录，"
                "请点击「浏览(B)...」并选择其他的文件夹。点击「下一步(N)」继续。")
    if existing and not uninstall:
        dir_desc = (f"检测到已安装 PresenceLock，默认覆盖安装到原目录 {existing}；"
                    "原有配置与漏检留样会保留。要安装到其他目录，请点击「浏览(B)...」并重新选择。")

    if uninstall:
        steps = {
            "uninstall": {"title": "卸载 PresenceLock", "sub": "确认要卸载 PresenceLock 吗？",
                          "next": "卸载(U)", "prev": False},
            "uninstall_progress": {"title": "正在卸载", "sub": "正在移除 PresenceLock，请稍候…",
                                   "next": "", "prev": False},
            "uninstall_done": {"title": "卸载完成", "sub": "PresenceLock 已从计算机中移除。",
                               "next": "完成(F)", "prev": False},
        }
    else:
        steps = {
            "dir": {"title": "选择安装位置", "sub": "选择 PresenceLock 的安装文件夹。",
                    "next": "下一步(N) >", "prev": False},
            "models": {"title": "选择检测方案", "sub": "选择一键推荐方案，或按需增补检测组件。",
                       "next": "下一步(N) >", "prev": True},
            "options": {"title": "附加选项", "sub": "选择要执行的附加任务。",
                        "next": "下一步(N) >", "prev": True},
            "ready": {"title": "准备安装", "sub": "安装程序已准备好开始安装。",
                      "next": "安装(I)", "prev": True},
            "progress": {"title": "正在安装", "sub": "正在安装 PresenceLock，请稍候…",
                         "next": "", "prev": False},
            "finish": {"title": "安装完成", "sub": "PresenceLock 已成功安装。",
                       "next": "完成(F)", "prev": False},
        }

    ctx.update({
        "title": "卸载 PresenceLock" if uninstall else "PresenceLock 安装",
        "subtitle": "",
        "version": read_installed_version() or APP_VERSION,
        "icon": icon_file(),
        "install_dir": install_dir,
        "dir_desc": dir_desc,
        "finish_desc": (lambda: f"安装完成，PresenceLock 已安装到\n{ctx['install_dir']}。"
                                "点击「完成(F)」关闭向导。"),
        "uninstall_dir": install_dir,
        "can_launch": not uninstall,
        "gpus": gpus,
        "model_catalog": MODEL_CATALOG,
        "available_models": keys,
        "core_models": core_keys,
        "addon_models": addon_keys,
        "steps": steps,
        "disk_info": disk_info,
        "ready_summary": ready_summary,
        "do_install": do_install,
        "do_uninstall": do_uninstall,
    })
    return native_wizard.run_native_wizard(ctx)


# 解析命令行参数并分发安装/卸载流程
def main() -> int:
    parser = argparse.ArgumentParser(description="PresenceLock 安装程序")
    parser.add_argument("--install-dir", default=None, help="安装目录")
    parser.add_argument("--uninstall", action="store_true", help="卸载模式")
    parser.add_argument("--no-gui", action="store_true", help="静默模式")
    parser.add_argument("--no-shortcuts", action="store_true", help="不创建/删除快捷方式")
    parser.add_argument("--models", default=None,
                        help="静默安装时指定模型档位，逗号分隔：dgpu,igpu,cpu")
    parser.add_argument("--restart-app", action="store_true",
                        help="静默安装完成后重新启动 PresenceLock（供自动更新使用）")
    parser.add_argument("--cleanup-self", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--cleanup-dir", default=None, help=argparse.SUPPRESS)
    args = parser.parse_args()

    if args.cleanup_dir:
        # 等待卸载主进程完全退出并释放文件句柄，再重试删除
        for _ in range(14):
            time.sleep(0.5)
            shutil.rmtree(args.cleanup_dir, ignore_errors=True)
            if not os.path.exists(args.cleanup_dir):
                break
        for _ in range(4):
            try:
                os.remove(sys.executable)
                break
            except OSError:
                time.sleep(0.4)
        else:
            # 仍被占用时标记为重启后自动删除
            ctypes.windll.kernel32.MoveFileExW(sys.executable, None, 4)
        return 0

    if args.cleanup_self:
        time.sleep(0.4)
        for _ in range(4):
            try:
                os.remove(sys.executable)
                break
            except OSError:
                time.sleep(0.4)
        else:
            # 仍被占用时标记为重启后自动删除
            ctypes.windll.kernel32.MoveFileExW(sys.executable, None, 4)
        return 0

    if "uninstall" in os.path.basename(sys.executable).lower():
        args.uninstall = True

    if args.uninstall:
        target = args.install_dir or read_install_dir() or detect_existing_install()
        if args.no_gui:
            do_uninstall(target, shortcuts=not args.no_shortcuts)
        else:
            _run_native_wizard(True, target)
        return 0

    # 覆盖安装时默认沿用原有安装路径，而不是重置到 DEFAULT_DIR
    target = args.install_dir or detect_existing_install() or DEFAULT_DIR
    if args.no_gui:
        chosen = [k.strip() for k in args.models.split(",") if k.strip()] if args.models else None
        do_install(target, desktop=False, shortcuts=not args.no_shortcuts, models=chosen)
        if args.restart_app:
            import subprocess
            exe = os.path.join(target, "PresenceLock.exe")
            if os.path.isfile(exe):
                subprocess.Popen([exe], cwd=target, close_fds=True)
        return 0
    _run_native_wizard(False, target)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
