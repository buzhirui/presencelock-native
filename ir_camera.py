# -*- coding: utf-8 -*-
"""Windows Hello 红外辅助检测。

通过 WinRT MediaFrameSourceGroup 自动识别「RGB + 红外」同组摄像头，
并在用户启用 IR 时读取红外灰度帧，作为 YOLO 的辅助命中之一（只增加命中，不会削弱判定）。

注意：OpenCV 的 DirectShow 后端会把所在线程/进程切到 STA，WinRT 异步 .get() 在 STA 中会失败，
因此所有 WinRT 调用都放在独立 MTA 线程上执行。
"""
import ctypes
import os
import queue
import threading
import warnings

import cv2
import numpy as np

try:
    warnings.filterwarnings("ignore", category=DeprecationWarning)
    import winrt.windows.media.capture as _cap
    import winrt.windows.media.capture.frames as _frames
    from winrt.windows.storage.streams import Buffer, DataReader
    from winrt.system import Array
    HAS_WINRT = True
except Exception:
    _cap = _frames = None
    HAS_WINRT = False


class _MtaExecutor:
    """在独立 MTA 线程上运行 WinRT 调用，避免与 DirectShow 的 STA 冲突。"""

    def __init__(self):
        self.q = queue.Queue()
        self.ready = threading.Event()
        threading.Thread(target=self._loop, name="PresenceLock-WinRT-MTA", daemon=True).start()
        self.ready.wait(5)

    def _loop(self):
        try:
            ctypes.WinDLL("ole32").CoInitializeEx(None, 0)  # COINIT_MULTITHREADED
        except Exception:
            pass
        self.ready.set()
        while True:
            fn, box = self.q.get()
            try:
                box["value"] = fn()
            except Exception as exc:
                box["error"] = exc
            finally:
                box["event"].set()

    def call(self, fn, timeout=15.0):
        box = {"event": threading.Event()}
        self.q.put((fn, box))
        if not box["event"].wait(timeout):
            raise TimeoutError("WinRT 调用超时")
        if "error" in box:
            raise box["error"]
        return box.get("value")


_EXEC = None
_EXEC_LOCK = threading.Lock()
_HELLO_CACHE = None


def _mta():
    global _EXEC
    if _EXEC is None:
        with _EXEC_LOCK:
            if _EXEC is None:
                _EXEC = _MtaExecutor()
    return _EXEC


def _enum_hello_on_mta():
    groups = _frames.MediaFrameSourceGroup.find_all_async().get()
    out = {}
    for g in groups:
        color = ir = None
        for info in g.source_infos:
            if info.source_kind == _frames.MediaFrameSourceKind.COLOR and color is None:
                color = info
            elif info.source_kind == _frames.MediaFrameSourceKind.INFRARED and ir is None:
                ir = info
        if color is None or ir is None:
            continue
        cinfo = color.device_information
        iinfo = ir.device_information
        if cinfo is None or iinfo is None:
            continue
        out[str(cinfo.name).lower()] = {
            "group_id": str(g.id),
            "group_name": str(g.display_name),
            "color_name": str(cinfo.name),
            "ir_name": str(iinfo.name),
        }
    return out


def hello_camera_map(refresh=False):
    """返回 {RGB 摄像头名称(小写): Hello 组信息}，只含同时具备 Color 与 Infrared 源的组。"""
    global _HELLO_CACHE
    if not HAS_WINRT:
        return {}
    if not refresh and _HELLO_CACHE is not None:
        return dict(_HELLO_CACHE)
    try:
        out = _mta().call(_enum_hello_on_mta)
        if out:
            _HELLO_CACHE = out
        return out or dict(_HELLO_CACHE or {})
    except Exception:
        return dict(_HELLO_CACHE or {})


def hello_for_camera(name: str):
    """按 DirectShow 设备名查找对应的 Windows Hello IR 组。"""
    return hello_camera_map().get(str(name or "").lower())


class IRCapture:
    """打开指定 Hello 组的红外帧读取器，可与 RGB 摄像头并行工作。"""

    def __init__(self, group_id: str):
        self.group_id = group_id
        self.mc = None
        self.reader = None
        self.ok = False
        self.illuminated = False
        self.last_error = ""

    def _start_on_mta(self):
        groups = _frames.MediaFrameSourceGroup.find_all_async().get()
        group = next((g for g in groups if str(g.id) == self.group_id), None)
        if group is None:
            raise RuntimeError("未找到 Windows Hello 摄像头组")
        settings = _cap.MediaCaptureInitializationSettings()
        settings.source_group = group
        settings.memory_preference = _cap.MediaCaptureMemoryPreference.CPU
        settings.streaming_capture_mode = _cap.StreamingCaptureMode.VIDEO
        mc = _cap.MediaCapture()
        mc.initialize_async(settings).get()
        ir_src = next(
            (s for s in mc.frame_sources.values()
             if s.info.source_kind == _frames.MediaFrameSourceKind.INFRARED),
            None)
        if ir_src is None:
            mc.close()
            raise RuntimeError("红外源不可用")
        reader = mc.create_frame_reader_async(ir_src).get()
        reader.start_async().get()
        self.mc, self.reader = mc, reader
        self.ok = True

    def start(self) -> bool:
        if not HAS_WINRT:
            self.last_error = "缺少 WinRT 运行库"
            return False
        self.close()
        try:
            _mta().call(self._start_on_mta)
            self.last_error = ""
            return True
        except Exception as exc:
            self.last_error = str(exc)
            self.close()
            return False

    def _read_on_mta(self):
        if self.reader is None:
            return None
        ref = self.reader.try_acquire_latest_frame()
        if ref is None:
            return None
        vb = ref.video_media_frame
        if vb is None:
            return None
        irf = vb.infrared_media_frame
        self.illuminated = bool(irf.is_illuminated) if irf is not None else False
        vf = vb.get_video_frame()
        sb = vf.software_bitmap if vf is not None else None
        if sb is None:
            return None
        w, h = int(sb.pixel_width), int(sb.pixel_height)
        n = w * h
        buf = Buffer(n)
        sb.copy_to_buffer(buf)
        out = Array("B", buf.length)
        DataReader.from_buffer(buf).read_bytes(out)
        raw = bytes(out)
        if len(raw) != n:
            return None
        return np.frombuffer(raw, dtype=np.uint8).reshape((h, w))

    def read_gray(self):
        """返回最新红外灰度帧 np.uint8 (H, W)，失败返回 None。"""
        if not self.ok or self.reader is None:
            return None
        try:
            return _mta().call(self._read_on_mta, timeout=3.0)
        except Exception:
            return None

    def _close_on_mta(self):
        try:
            if self.reader is not None:
                self.reader.close()
        except Exception:
            pass
        try:
            if self.mc is not None:
                self.mc.close()
        except Exception:
            pass
        self.reader = None
        self.mc = None
        self.ok = False
        self.illuminated = False

    def close(self):
        if self.reader is not None or self.mc is not None:
            try:
                _mta().call(self._close_on_mta, timeout=5.0)
            except Exception:
                pass
        self.reader = None
        self.mc = None
        self.ok = False
        self.illuminated = False


_IR_CLASSIFIERS = None


def _classifiers():
    global _IR_CLASSIFIERS
    if _IR_CLASSIFIERS is None:
        base = cv2.data.haarcascades
        _IR_CLASSIFIERS = [
            cv2.CascadeClassifier(os.path.join(base, f))
            for f in ("haarcascade_upperbody.xml",
                      "haarcascade_frontalface_default.xml",
                      "haarcascade_profileface.xml")
        ]
        _IR_CLASSIFIERS = [c for c in _IR_CLASSIFIERS if c is not None and not c.empty()]
    return _IR_CLASSIFIERS


def detect_ir_person(gray, min_neighbors=3) -> bool:
    """在红外灰度帧上做直方图均衡 + Haar 辅助检测，仅作为额外命中票。"""
    if gray is None or gray.size == 0:
        return False
    eq = cv2.equalizeHist(gray)
    nb = max(2, min(6, int(min_neighbors)))
    for clf in _classifiers():
        try:
            boxes = clf.detectMultiScale(eq, scaleFactor=1.1, minNeighbors=nb, minSize=(60, 60))
            if len(boxes) > 0:
                return True
        except Exception:
            continue
    return False
