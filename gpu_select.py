#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# 文件：gpu_select.py — 物理显卡枚举与 Windows 每应用 GPU 偏好读写（HKCU UserGpuPreferences）
"""多显卡检测与 Windows 每应用 GPU 偏好设置。

仅在检测到 2 块及以上物理显卡时由界面展示选择项。通过系统标准的
HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences 写入 GpuPreference：
  0 = 自动（删除该项，交回系统默认）
  1 = 省电（优先核显 / 集成显卡）
  2 = 高性能（优先独显）
需重启进程后由 Windows 在启动时应用。
"""

import ctypes
import os
import sys
from ctypes import wintypes

GPU_PREF_AUTO = 0
GPU_PREF_POWER_SAVING = 1
GPU_PREF_HIGH_PERFORMANCE = 2

REG_PATH = r"Software\Microsoft\DirectX\UserGpuPreferences"
GUID_DEVCLASS_DISPLAY = "{4d36e968-e325-11ce-bfc1-08002be10318}"
SPDRP_DEVICEDESC = 0x0
SPDRP_HARDWAREID = 0x1
DIGCF_PRESENT = 0x2
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000


# 把 GUID 字符串转为 Windows GUID 结构
def _guid(s):
    class GUID(ctypes.Structure):
        _fields_ = [("Data1", wintypes.DWORD), ("Data2", wintypes.WORD),
                    ("Data3", wintypes.WORD), ("Data4", ctypes.c_ubyte * 8)]
    g = GUID()
    if ctypes.windll.ole32.CLSIDFromString(s, ctypes.byref(g)) != 0:
        return None
    return g


def list_physical_gpus():
    """返回物理显卡列表（过滤虚拟显示适配器），每项含 name/vendor/discrete。"""
    if sys.platform != "win32":
        return []
    try:
        setup = ctypes.WinDLL("setupapi", use_last_error=True)
        guid = _guid(GUID_DEVCLASS_DISPLAY)
        if guid is None:
            return []

        class SP_DEVINFO_DATA(ctypes.Structure):
            _fields_ = [("cbSize", wintypes.DWORD), ("ClassGuid", type(guid)),
                        ("DevInst", wintypes.DWORD), ("Reserved", ctypes.c_void_p)]

        setup.SetupDiGetClassDevsW.argtypes = [
            ctypes.POINTER(type(guid)), wintypes.LPCWSTR, wintypes.HWND, wintypes.DWORD]
        setup.SetupDiGetClassDevsW.restype = wintypes.HANDLE
        setup.SetupDiEnumDeviceInfo.argtypes = [
            wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p]
        setup.SetupDiEnumDeviceInfo.restype = wintypes.BOOL
        setup.SetupDiGetDeviceRegistryPropertyW.argtypes = [
            wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
            ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p, wintypes.DWORD,
            ctypes.POINTER(wintypes.DWORD)]
        setup.SetupDiGetDeviceRegistryPropertyW.restype = wintypes.BOOL
        setup.SetupDiDestroyDeviceInfoList.argtypes = [wintypes.HANDLE]

        h = setup.SetupDiGetClassDevsW(ctypes.byref(guid), None, None, DIGCF_PRESENT)
        invalid = (1 << (8 * ctypes.sizeof(ctypes.c_void_p))) - 1
        if not h or h == invalid:
            return []
        out = []
        try:
            i = 0
            while True:
                data = SP_DEVINFO_DATA()
                data.cbSize = ctypes.sizeof(data)
                if not setup.SetupDiEnumDeviceInfo(h, i, ctypes.byref(data)):
                    break
                i += 1
                buf = ctypes.create_unicode_buffer(512)
                req = wintypes.DWORD()
                if not setup.SetupDiGetDeviceRegistryPropertyW(
                        h, ctypes.byref(data), SPDRP_HARDWAREID, None,
                        buf, ctypes.sizeof(buf), ctypes.byref(req)):
                    continue
                hwid = buf.value.upper()
                if not hwid.startswith("PCI\\VEN_"):
                    continue  # 排除 OrayIdd / MuMu / 虚拟显示适配器
                if not setup.SetupDiGetDeviceRegistryPropertyW(
                        h, ctypes.byref(data), SPDRP_DEVICEDESC, None,
                        buf, ctypes.sizeof(buf), ctypes.byref(req)):
                    continue
                name = buf.value.strip()
                if not name:
                    continue
                vendor_id = hwid[8:12]
                vendor = {"10DE": "NVIDIA", "1002": "AMD", "8086": "Intel"}.get(
                    vendor_id, vendor_id)
                low = name.lower()
                if vendor_id == "10DE":
                    discrete = True
                elif vendor_id == "8086":
                    discrete = "arc" in low or "discrete" in low
                elif vendor_id == "1002":
                    discrete = ("radeon" in low and "graphics" not in low) or \
                               ("rx " in low) or ("pro " in low)
                else:
                    discrete = False
                out.append({"name": name, "vendor": vendor,
                            "vendor_id": vendor_id, "discrete": discrete,
                            "hwid": hwid.split("\x00")[0]})
        finally:
            setup.SetupDiDestroyDeviceInfoList(h)
        return out
    except Exception:
        return []


def parent_executable():
    """获取 Electron 主进程的可执行文件路径。"""
    if sys.platform != "win32":
        return ""
    try:
        k = ctypes.WinDLL("kernel32", use_last_error=True)
        k.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        k.OpenProcess.restype = wintypes.HANDLE
        k.CloseHandle.argtypes = [wintypes.HANDLE]
        k.QueryFullProcessImageNameW.argtypes = [
            wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
            ctypes.POINTER(wintypes.DWORD)]
        k.QueryFullProcessImageNameW.restype = wintypes.BOOL
        ppid = os.getppid()
        if not ppid or ppid == os.getpid():
            return ""
        h = k.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, ppid)
        if not h:
            return ""
        try:
            buf = ctypes.create_unicode_buffer(1024)
            size = wintypes.DWORD(len(buf))
            if k.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size)):
                return buf.value
        finally:
            k.CloseHandle(h)
    except Exception:
        pass
    return ""


# 打开 HKCU 下 GPU 偏好设置注册表键
def _open_user_key():
    import winreg
    return winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER, REG_PATH, 0,
                              winreg.KEY_READ | winreg.KEY_WRITE)


def read_gpu_preference(exe_path):
    """读取指定 exe 的 GPU 偏好（0/1/2）。"""
    if sys.platform != "win32" or not exe_path:
        return GPU_PREF_AUTO
    try:
        import winreg
        with _open_user_key() as key:
            val, _ = winreg.QueryValueEx(key, exe_path)
            if "GpuPreference=2" in str(val):
                return GPU_PREF_HIGH_PERFORMANCE
            if "GpuPreference=1" in str(val):
                return GPU_PREF_POWER_SAVING
    except OSError:
        pass
    return GPU_PREF_AUTO


def write_gpu_preference(exe_path, pref):
    """写入/清除指定 exe 的 GPU 偏好。"""
    if sys.platform != "win32" or not exe_path:
        return False
    pref = int(pref)
    if pref not in (GPU_PREF_AUTO, GPU_PREF_POWER_SAVING, GPU_PREF_HIGH_PERFORMANCE):
        return False
    try:
        import winreg
        with _open_user_key() as key:
            if pref == GPU_PREF_AUTO:
                try:
                    winreg.DeleteValue(key, exe_path)
                except FileNotFoundError:
                    pass
            else:
                winreg.SetValueEx(key, exe_path, 0, winreg.REG_SZ,
                                  f"GpuPreference={pref};")
        return True
    except OSError:
        return False


def apply_gpu_preference(pref):
    """把偏好同时应用到当前后端 exe 与其 Electron 主进程 exe。"""
    targets = []
    for p in (sys.executable, parent_executable()):
        if p and os.path.isfile(p) and p.lower() not in [t.lower() for t in targets]:
            targets.append(p)
    ok = bool(targets)
    for p in targets:
        ok = write_gpu_preference(p, pref) and ok
    return ok


def pick_gpu_name(gpus, pref):
    """根据偏好返回对应的显卡名称，用于界面展示与日志。"""
    if not gpus:
        return ""
    if pref == GPU_PREF_HIGH_PERFORMANCE:
        for g in gpus:
            if g.get("discrete"):
                return g["name"]
        return gpus[0]["name"]
    if pref == GPU_PREF_POWER_SAVING:
        for g in gpus:
            if not g.get("discrete"):
                return g["name"]
        return gpus[-1]["name"]
    return "系统默认"
