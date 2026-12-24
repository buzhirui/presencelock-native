#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""倒计时末尾调低屏幕亮度提醒（Windows）。

按优先级尝试三种方式，适配台式外接屏与笔记本内屏：
  1. DDC/CI 硬件亮度（dxva2，外接显示器常见）
  2. WMI 背光亮度（WmiMonitorBrightnessMethods，部分笔记本支持）
  3. Gamma 曲线压暗（gdi32.SetDeviceGammaRamp，绝大多数笔记本可用）

若三者均失败，返回 False 并让 Electron 端绘制全屏黑色遮罩兜底。
恢复时精确还原原始亮度 / Gamma 曲线。
"""

import ctypes
import subprocess
import threading
from ctypes import wintypes

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
dxva2 = ctypes.WinDLL("dxva2", use_last_error=True)

GAMMA_RAMP = ctypes.c_ushort * (256 * 3)


class PHYSICAL_MONITOR(ctypes.Structure):
    _fields_ = [
        ("hPhysicalMonitor", wintypes.HANDLE),
        ("szPhysicalMonitorDescription", wintypes.WCHAR * 128),
    ]


class DISPLAY_DEVICE(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("DeviceName", wintypes.WCHAR * 32),
        ("DeviceString", wintypes.WCHAR * 128),
        ("StateFlags", wintypes.DWORD),
        ("DeviceID", wintypes.WCHAR * 128),
        ("DeviceKey", wintypes.WCHAR * 128),
    ]


MONITORENUMPROC = ctypes.WINFUNCTYPE(
    ctypes.c_bool, wintypes.HMONITOR, wintypes.HDC,
    ctypes.POINTER(wintypes.RECT), wintypes.LPARAM,
)

user32.EnumDisplayMonitors.argtypes = [
    wintypes.HDC, ctypes.POINTER(wintypes.RECT), MONITORENUMPROC, wintypes.LPARAM]
user32.EnumDisplayMonitors.restype = wintypes.BOOL
user32.EnumDisplayDevicesW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, ctypes.POINTER(DISPLAY_DEVICE), wintypes.DWORD]
user32.EnumDisplayDevicesW.restype = wintypes.BOOL
gdi32.CreateDCW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.LPVOID]
gdi32.CreateDCW.restype = wintypes.HDC
gdi32.DeleteDC.argtypes = [wintypes.HDC]
gdi32.DeleteDC.restype = wintypes.BOOL
gdi32.GetDeviceGammaRamp.argtypes = [wintypes.HDC, ctypes.POINTER(GAMMA_RAMP)]
gdi32.GetDeviceGammaRamp.restype = wintypes.BOOL
gdi32.SetDeviceGammaRamp.argtypes = [wintypes.HDC, ctypes.POINTER(GAMMA_RAMP)]
gdi32.SetDeviceGammaRamp.restype = wintypes.BOOL

dxva2.GetNumberOfPhysicalMonitorsFromHMONITOR.argtypes = [
    wintypes.HMONITOR, ctypes.POINTER(wintypes.DWORD)]
dxva2.GetNumberOfPhysicalMonitorsFromHMONITOR.restype = wintypes.BOOL
dxva2.GetPhysicalMonitorsFromHMONITOR.argtypes = [
    wintypes.HMONITOR, wintypes.DWORD, ctypes.POINTER(PHYSICAL_MONITOR)]
dxva2.GetPhysicalMonitorsFromHMONITOR.restype = wintypes.BOOL
dxva2.DestroyPhysicalMonitor.argtypes = [wintypes.HANDLE]
dxva2.DestroyPhysicalMonitor.restype = wintypes.BOOL
dxva2.GetMonitorBrightness.argtypes = [
    wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD),
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD)]
dxva2.GetMonitorBrightness.restype = wintypes.BOOL
dxva2.SetMonitorBrightness.argtypes = [wintypes.HANDLE, wintypes.DWORD]
dxva2.SetMonitorBrightness.restype = wintypes.BOOL


def _enumerate_monitors():
    """返回 [(handle, min, current, max), ...]；调用方负责 DestroyPhysicalMonitor。"""
    found = []

    def cb(hmonitor, _hdc, _rect, _lparam):
        count = wintypes.DWORD()
        if not dxva2.GetNumberOfPhysicalMonitorsFromHMONITOR(hmonitor, ctypes.byref(count)):
            return True
        if not count.value:
            return True
        arr = (PHYSICAL_MONITOR * count.value)()
        if not dxva2.GetPhysicalMonitorsFromHMONITOR(hmonitor, count.value, arr):
            return True
        for pm in arr:
            mn, cur, mx = wintypes.DWORD(), wintypes.DWORD(), wintypes.DWORD()
            if dxva2.GetMonitorBrightness(
                    pm.hPhysicalMonitor, ctypes.byref(mn),
                    ctypes.byref(cur), ctypes.byref(mx)):
                found.append((pm.hPhysicalMonitor, mn.value, cur.value, mx.value))
            else:
                dxva2.DestroyPhysicalMonitor(pm.hPhysicalMonitor)
        return True

    try:
        user32.EnumDisplayMonitors(None, None, MONITORENUMPROC(cb), 0)
    except Exception:
        pass
    return found


def _ps(command, timeout=4):
    try:
        return subprocess.run(
            ["powershell", "-NoProfile", "-NonInteractive", "-Command", command],
            capture_output=True, text=True, encoding="utf-8", errors="replace",
            timeout=timeout, creationflags=0x08000000,
        )
    except Exception:
        return None


def _wmi_brightness():
    """读取 WMI 背光亮度 [(instance_name, current), ...]。"""
    r = _ps(
        "Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightness | "
        "ForEach-Object { '{0}|{1}' -f $_.InstanceName, $_.CurrentBrightness }"
    )
    if not r or r.returncode != 0:
        return []
    out = []
    for line in (r.stdout or "").splitlines():
        if "|" in line:
            name, val = line.rsplit("|", 1)
            try:
                out.append((name.strip(), int(val.strip())))
            except ValueError:
                pass
    return out


def _wmi_set_brightness(target):
    r = _ps(
        "Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightnessMethods | "
        f"ForEach-Object {{ $_.WmiSetBrightness(1, {int(target)}) }}"
    )
    if not r or r.returncode != 0:
        return False
    return any(line.strip() == "0" for line in (r.stdout or "").splitlines())


def _display_device_names():
    names = []
    for i in range(16):
        dev = DISPLAY_DEVICE()
        dev.cb = ctypes.sizeof(DISPLAY_DEVICE)
        if not user32.EnumDisplayDevicesW(None, i, ctypes.byref(dev), 0):
            break
        if dev.DeviceName:
            names.append(dev.DeviceName)
    return names


class ScreenDimmer:
    """倒计时末尾降低各显示器亮度，恢复时精确回到原始状态。"""

    def __init__(self, seconds=3.0, ratio=0.05):
        self.seconds = float(seconds)
        self.ratio = float(ratio)
        self._lock = threading.Lock()
        self._entries = []   # DDC/CI: [(handle, original, min, max)]
        self._gamma = []     # Gamma:  [(hdc, original_ramp)]
        self._wmi = []       # WMI:    [(instance_name, original)]
        self.method = ""     # 'ddc' | 'wmi' | 'gamma' | ''
        self.dimmed = False

    def dim(self):
        """降低亮度；已降过直接返回 True。成功调暗至少一块屏返回 True。"""
        with self._lock:
            if self.dimmed:
                return True
            if self._dim_ddc():
                self.method = "ddc"
                self.dimmed = True
                return True
            if self._dim_wmi():
                self.method = "wmi"
                self.dimmed = True
                return True
            if self._dim_gamma():
                self.method = "gamma"
                self.dimmed = True
                return True
            self.method = ""
            return False

    def _dim_ddc(self):
        monitors = _enumerate_monitors()
        changed = False
        for handle, mn, cur, mx in monitors:
            if mx <= mn or cur <= mn:
                dxva2.DestroyPhysicalMonitor(handle)
                continue
            target = mn + max(1, int(round((cur - mn) * self.ratio)))
            target = min(target, mx)
            if target >= cur:
                dxva2.DestroyPhysicalMonitor(handle)
                continue
            if dxva2.SetMonitorBrightness(handle, target):
                self._entries.append((handle, cur, mn, mx))
                changed = True
            else:
                dxva2.DestroyPhysicalMonitor(handle)
        return changed

    def _dim_wmi(self):
        cur_list = _wmi_brightness()
        if not cur_list:
            return False
        target = max(0, int(round(cur_list[0][1] * self.ratio)))
        if all(cur <= target for _n, cur in cur_list):
            return False
        if not _wmi_set_brightness(target):
            return False
        self._wmi = cur_list
        return True

    def _dim_gamma(self):
        # Windows 驱动通常要求 Gamma 曲线幅度不低于 50%（0.5 为最暗），
        # 从最暗开始逐级尝试，取每块屏驱动允许的最暗值，保证提醒足够明显。
        factors = (0.5, 0.55, 0.6, 0.7, 0.8)
        changed = False
        for name in _display_device_names():
            dc = gdi32.CreateDCW(None, name, None, None)
            if not dc:
                continue
            original = GAMMA_RAMP()
            has_orig = bool(gdi32.GetDeviceGammaRamp(dc, ctypes.byref(original)))
            if not has_orig:
                for ch in range(3):
                    for i in range(256):
                        original[ch * 256 + i] = i * 257
            applied = False
            for factor in factors:
                target = GAMMA_RAMP()
                for idx in range(3 * 256):
                    target[idx] = min(65535, int(original[idx] * factor))
                if gdi32.SetDeviceGammaRamp(dc, ctypes.byref(target)):
                    self._gamma.append((dc, original))
                    changed = True
                    applied = True
                    break
            if not applied:
                gdi32.DeleteDC(dc)
        return changed

    def restore(self):
        """恢复亮度 / Gamma 并释放资源；未降过返回 False。"""
        with self._lock:
            if not self.dimmed:
                return False
            for handle, original, _mn, _mx in self._entries:
                try:
                    dxva2.SetMonitorBrightness(handle, original)
                except Exception:
                    pass
                try:
                    dxva2.DestroyPhysicalMonitor(handle)
                except Exception:
                    pass
            self._entries.clear()

            if self._wmi:
                vals = [cur for _n, cur in self._wmi]
                # WMI 只支持统一设置，按原值中最高亮度恢复
                _wmi_set_brightness(max(vals))
                self._wmi.clear()

            for dc, original in self._gamma:
                try:
                    gdi32.SetDeviceGammaRamp(dc, ctypes.byref(original))
                except Exception:
                    pass
                try:
                    gdi32.DeleteDC(dc)
                except Exception:
                    pass
            self._gamma.clear()

            self.method = ""
            self.dimmed = False
            return True
