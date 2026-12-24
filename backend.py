#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""PresenceLock Python 后端（由 Electron 主进程托管）。

通过 stdin/stdout 的 JSON 行协议与 Electron 通信：
  收到: {"cmd": "set_config", "patch": {...}} / {"cmd": "set_debug", "value": true} ...
  发出: {"type": "hello"|"state"|"frame"|"learn"|"cameras", ...}

所有 print 输出已被 presence_lock.setup_logging 重定向到样本目录的
presence_lock.log，因此 stdout 只用于 JSON 协议，不会混入日志。
"""

import base64
import io
import json
import os
import queue
import sys
import threading
import time
from collections import deque

import cv2
import numpy as np
from PIL import Image, ImageDraw

from presence_lock import (
    DEFAULT_CONFIG, VIDEO_H, VIDEO_W,
    MissedSampleCollector, PersonDetector, default_sample_dir,
    is_workstation_locked, list_camera_devices, load_config, lock_workstation,
    log_file_path, model_path_for_device, open_camera, resolve_camera, save_config,
    seconds_since_input,
)
from screen_dim import ScreenDimmer
import gpu_select
from sample_learning import (
    learn_from_samples, load_reviews, read_samples, sample_stats, save_reviews,
)
try:
    import ir_camera
except Exception:
    ir_camera = None

MON_W, MON_H = 400, 300
BOX_COLORS = {
    "YOLO": (46, 204, 113), "FACE": (219, 152, 52),
    "PROFILE": (15, 196, 241), "UPPER": (241, 196, 15),
    "BODY": (211, 71, 160),
}


def apply_cv_threads(full_speed: bool = False) -> int:
    """不强行限制 OpenCV 线程数。

    全分辨率 Haar 实测：单线程 CPU 192.7ms/墙钟 196.4ms，默认 16 线程
    CPU 177.1ms/墙钟 44.6ms —— 强行压到 1 线程既不省 CPU 又拖慢响应。
    真正的降耗由 PersonDetector.detect 的「无判定价值跳过」完成。
    """
    try:
        return int(cv2.getNumThreads())
    except Exception:
        return -1


def set_efficiency_mode(enable: bool = True, include_parent: bool = True):
    """切换 Windows「效率模式」（与任务管理器 → 详细信息 → 效率模式等价）。

    同时作用于当前 Python 后端进程与 Electron 主进程（父进程）：
      - SetProcessInformation(ProcessPowerThrottling, EXECUTION_SPEED)
      - SetPriorityClass(BELOW_NORMAL_PRIORITY_CLASS / NORMAL_PRIORITY_CLASS)
    返回 (self_ok, parent_ok)，不支持的系统静默返回 False。
    """
    if sys.platform != "win32":
        return False, False
    try:
        import ctypes
        from ctypes import wintypes

        k = ctypes.WinDLL("kernel32", use_last_error=True)
        k.GetCurrentProcess.restype = wintypes.HANDLE
        k.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        k.OpenProcess.restype = wintypes.HANDLE
        k.CloseHandle.argtypes = [wintypes.HANDLE]
        k.SetProcessInformation.argtypes = [
            wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD]
        k.SetProcessInformation.restype = wintypes.BOOL
        k.SetPriorityClass.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        k.SetPriorityClass.restype = wintypes.BOOL

        class PROCESS_POWER_THROTTLING_STATE(ctypes.Structure):
            _fields_ = [("Version", wintypes.ULONG),
                        ("ControlMask", wintypes.ULONG),
                        ("StateMask", wintypes.ULONG)]

        PROCESS_POWER_THROTTLING_CURRENT_VERSION = 1
        PROCESS_POWER_THROTTLING_EXECUTION_SPEED = 0x1
        ProcessPowerThrottling = 4
        # 任务管理器「效率模式」= Low(IDLE) 优先级 + EcoQoS，二者缺一不会显示绿色叶子
        IDLE_PRIORITY_CLASS = 0x00000040
        NORMAL_PRIORITY_CLASS = 0x00000020
        PROCESS_SET_INFORMATION = 0x0200

        def apply(h):
            st = PROCESS_POWER_THROTTLING_STATE(
                PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                PROCESS_POWER_THROTTLING_EXECUTION_SPEED,
                PROCESS_POWER_THROTTLING_EXECUTION_SPEED if enable else 0,
            )
            ok_throttle = bool(k.SetProcessInformation(
                h, ProcessPowerThrottling, ctypes.byref(st), ctypes.sizeof(st)))
            ok_prio = bool(k.SetPriorityClass(
                h, IDLE_PRIORITY_CLASS if enable else NORMAL_PRIORITY_CLASS))
            return ok_throttle and ok_prio

        self_ok = apply(k.GetCurrentProcess())
        parent_ok = False
        if include_parent:
            ppid = os.getppid()
            if ppid and ppid != os.getpid():
                ph = k.OpenProcess(PROCESS_SET_INFORMATION, False, ppid)
                if ph:
                    try:
                        parent_ok = apply(ph)
                    finally:
                        k.CloseHandle(ph)
        return self_ok, parent_ok
    except Exception:
        return False, False


class Backend:
    @staticmethod
    def _hello_supported_for(cam_value, devices=None):
        """判断指定摄像头（索引字符串或设备名）是否属于 Windows Hello 组。"""
        try:
            if devices is None:
                devices = list_camera_devices()
            target = str(cam_value)
            name = next((str(n) for i, n in devices if str(i) == target), "")
            if not name:
                name = target
            hello = ir_camera.hello_camera_map() if ir_camera else {}
            return bool(hello.get(name.lower()))
        except Exception:
            return False

    def __init__(self, proto_out):
        self.proto = proto_out
        self.cfg = load_config()
        if self.cfg.get("use_ir") and not self._hello_supported_for(self.cfg.get("camera")):
            self.cfg["use_ir"] = False
            save_config(self.cfg)
        self.enabled = bool(self.cfg.get("enabled", True))
        self.inspect = bool(self.cfg.get("inspect", False))
        self.debug_on = False  # 永不持久化
        self.stop_event = threading.Event()
        self.cam_lock = threading.Lock()
        self.cap = None
        self.cam_index = None
        self.devices = []
        self.ir_capture = None
        self.ir_group_id = ""
        self.ir_active = False
        self.ir_illuminated = False
        self.collector = None
        self.commands = queue.Queue()
        self.send_lock = threading.Lock()
        self.samples_since_learn = 0
        self.learning = False
        self.learn_result = None
        self.startup_delay = False
        self.dimmer = ScreenDimmer(max(1.0, min(15.0, float(self.cfg.get("dim_seconds") or 3.0))))

    def _sync_cv_threads(self):
        n = apply_cv_threads(bool(self.cfg.get("full_speed", False)))
        self.print_log(f"[INFO] OpenCV 并行线程数 {n}（全分辨率 Haar，不降分辨率）")

    def _sync_efficiency_mode(self):
        """效率模式仅在配置允许且未开启实时调试时生效。"""
        enable = bool(self.cfg.get("efficiency_mode", True)) and not self.debug_on
        s_ok, p_ok = set_efficiency_mode(enable)
        self.print_log(f"[INFO] 效率模式已{'开启' if enable else '退出'}"
                       f"（后端={s_ok}, 主界面={p_ok}）")

    # ------------------------------------------------------------ 协议
    def emit(self, obj):
        try:
            line = json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
            with self.send_lock:
                self.proto.write(line + "\n")
                self.proto.flush()
        except Exception:
            pass

    def print_log(self, *args, **kwargs):
        print(*args, **kwargs, flush=True)

    def _cameras_payload(self):
        """把 [(index, name), ...] 序列化为前端易读的对象数组（含 Windows Hello 支持标记）。"""
        try:
            devices = list_camera_devices()
        except Exception:
            devices = []
        hello = ir_camera.hello_camera_map() if ir_camera else {}
        out = []
        for idx, name in devices:
            name = str(name)
            info = hello.get(name.lower())
            out.append({
                "index": int(idx), "name": name,
                "hello_supported": bool(info),
                "ir_name": (info or {}).get("ir_name", ""),
            })
        return out

    # ------------------------------------------------------------ 初始化
    def _build_detector(self):
        cfg = self.cfg
        dev = str(cfg.get("compute_device") or "auto")
        det = PersonDetector(
            min_neighbors=max(1, min(8, int(cfg["min_neighbors"]))),
            use_hog=bool(cfg["detectors"].get("BODY")),
            yolo_conf=max(0.1, min(0.95, float(cfg["yolo_conf"]))),
            yolo_model=model_path_for_device(cfg, dev),
            compute_device=dev,
        )
        for d in det.detectors:
            if d["key"] in cfg["detectors"]:
                d["enabled"] = bool(cfg["detectors"][d["key"]]) and (
                    d["key"] != "YOLO" or d["yolo"] is not None)
        det.debug_mode = self.debug_on
        return det

    def _init_collector(self):
        d = str(self.cfg.get("sample_dir") or default_sample_dir())
        if self.cfg.get("samples", True):
            try:
                self.collector = MissedSampleCollector(d)
            except OSError as exc:
                self.collector = None
                self.print_log(f"[WARN] 无法创建留样目录 {d}: {exc}")
        else:
            self.collector = None

    def _close_ir(self):
        if self.ir_capture is not None:
            self.ir_capture.close()
            self.ir_capture = None
        self.ir_group_id = ""
        self.ir_active = False
        self.ir_illuminated = False

    def _release_cameras(self):
        """同时释放 RGB 摄像头与 WinRT 红外通道，供锁屏前/停用时调用。"""
        with self.cam_lock:
            if self.cap is not None:
                self.cap.release()
                self.cap = None
        self._close_ir()

    def _sync_ir(self):
        """按当前选中摄像头与 use_ir 配置启停红外辅助通道。"""
        if ir_camera is None:
            return
        want = bool(self.cfg.get("use_ir")) and self.enabled
        hello = ir_camera.hello_camera_map()
        cam_name = next((str(n) for i, n in self.devices
                         if self.cam_index is not None and int(i) == int(self.cam_index)), "")
        info = hello.get(cam_name.lower()) if cam_name else None
        group_id = (info or {}).get("group_id", "")
        if want and group_id:
            if self.ir_capture is not None and self.ir_group_id == group_id and self.ir_capture.ok:
                self.ir_active = True
                return
            self._close_ir()
            self.ir_group_id = group_id
            self.ir_capture = ir_camera.IRCapture(group_id)
            ok = self.ir_capture.start()
            self.ir_active = ok
            if ok:
                self.print_log(f"[INFO] 红外辅助检测已开启：{info['ir_name']}")
            else:
                self.print_log(f"[WARN] 红外辅助检测启动失败：{self.ir_capture.last_error}")
        elif self.ir_capture is not None or self.ir_active:
            self._close_ir()
            self.print_log("[INFO] 红外辅助检测已关闭")

    def _open_camera(self):
        with self.cam_lock:
            if self.cap is not None:
                self.cap.release()
                self.cap = None
            self.devices = list_camera_devices()
            self.cam_index = resolve_camera(str(self.cfg.get("camera")), self.devices)
            if self.cam_index is None:
                self.cap = None
                self.print_log("[WARN] 未找到指定摄像头，请在设置中选择设备")
            else:
                self.cap = open_camera(self.cam_index, VIDEO_W, VIDEO_H)
                if self.cap is None:
                    self.print_log(f"[WARN] 摄像头 #{self.cam_index} 打开失败，稍后重试")
                else:
                    self.print_log(f"[INFO] 摄像头 #{self.cam_index} 已就绪")
        self._sync_ir()

    def _init_all(self):
        self.detector = self._build_detector()
        self._init_collector()
        self._open_camera()

    # ------------------------------------------------------------ 命令处理
    def _apply_config(self, patch):
        if not isinstance(patch, dict):
            return
        old = dict(self.cfg)
        merged = dict(self.cfg)
        for k, v in patch.items():
            if k in DEFAULT_CONFIG or k in merged:
                if k == "detectors" and isinstance(v, dict):
                    d = dict(merged.get("detectors") or {})
                    d.update(v)
                    merged[k] = d
                else:
                    merged[k] = v
        # 摄像头不支持 Windows Hello 时强制关闭 IR，并保持关闭直到用户重新显式开启
        if ("camera" in patch or "use_ir" in patch) and merged.get("use_ir"):
            if not self._hello_supported_for(merged.get("camera")):
                merged["use_ir"] = False
        self.cfg = merged
        if "enabled" in patch:
            self.enabled = bool(patch["enabled"])
        if "inspect" in patch:
            self.inspect = bool(patch["inspect"])
        save_config(self.cfg)

        det_keys = ("yolo_conf", "min_neighbors", "detectors")
        if any(old.get(k) != merged.get(k) for k in det_keys):
            self.detector = self._build_detector()
        sample_keys = ("samples", "sample_dir")
        if any(old.get(k) != merged.get(k) for k in sample_keys):
            self._init_collector()
        if "camera" in patch and str(old.get("camera")) != str(merged.get("camera")):
            self._open_camera()
            self.emit({"type": "cameras", "cameras": self._cameras_payload()})
        if "use_ir" in patch or "enabled" in patch or "camera" in patch:
            self._sync_ir()
        if "efficiency_mode" in patch:
            self._sync_efficiency_mode()
        if "compute_device" in patch or "gpu_pref" in patch:
            dev = str(merged.get("compute_device") or "auto").lower()
            if dev not in ("auto", "dgpu", "igpu", "cpu"):
                dev = "auto"
            pref = {"auto": 0, "igpu": 1, "dgpu": 2, "cpu": 0}.get(dev, 0)
            merged["gpu_pref"] = pref
            ok = gpu_select.apply_gpu_preference(pref)
            name = gpu_select.pick_gpu_name(gpu_select.list_physical_gpus(), pref)
            label = {"auto": "自动", "dgpu": "独显（高性能）",
                     "igpu": "集显（省电）", "cpu": "CPU"}.get(dev, "自动")
            restart_hint = "" if dev == "cpu" else "（独显/集显切换需重启程序生效）"
            try:
                backend_name = self.detector.set_compute_device(
                    dev, model_path_for_device(merged, dev))
            except Exception as exc:
                backend_name = self.detector.yolo_backend
                self.print_log(f"[WARN] 切换 YOLO 运行时失败: {exc}")
            self.print_log(f"[INFO] 推理设备已设为 {label}"
                           f"（{name or 'CPU'}；当前后端={backend_name}；偏好写入={ok}）"
                           f"{restart_hint}")
        if "dim_seconds" in patch:
            sec = max(1.0, min(15.0, float(merged.get("dim_seconds") or 3.0)))
            self.dimmer.restore()
            self.dimmer.seconds = sec
            self.print_log(f"[INFO] 暗屏提醒时长已设为 {sec:g}s")
        if "full_speed" in patch:
            self._sync_cv_threads()
            self.print_log(f"[INFO] 全速模式已{'开启' if merged.get('full_speed') else '关闭'}"
                           f"（采样间隔{'锁定为全速' if merged.get('full_speed') else '按设定值生效'}）")
        self.print_log("[INFO] 配置已热更新并写入 config.json")

    def _handle_cmd(self, cmd):
        name = cmd.get("cmd")
        if name == "get_config":
            self.emit({"type": "config", "config": self.cfg,
                       "enabled": self.enabled, "inspect": self.inspect,
                       "debug": self.debug_on, "cameras": self._cameras_payload(),
                       "log_path": log_file_path()})
        elif name == "set_config":
            self._apply_config(cmd.get("patch") or {})
            self.emit({"type": "config", "config": self.cfg,
                       "enabled": self.enabled, "inspect": self.inspect,
                       "debug": self.debug_on})
        elif name == "set_enabled":
            self.enabled = bool(cmd.get("value"))
            self.cfg["enabled"] = self.enabled
            save_config(self.cfg)
            if self.enabled and self.cap is None:
                self._open_camera()
            self._sync_ir()
            self.print_log(f"[INFO] 存在检测已{'开启' if self.enabled else '关闭'}")
        elif name == "set_debug":
            self.debug_on = bool(cmd.get("value"))
            if self.detector is not None:
                self.detector.debug_mode = self.debug_on
            self._sync_efficiency_mode()
        elif name == "learn":
            if self.learning:
                self.emit({"type": "learn", "ok": False, "reason": "正在学习中"})
                return
            self.learning = True
            threading.Thread(target=self._do_learn, daemon=True).start()
        elif name == "apply_learn":
            patch = {}
            if "yolo_conf" in cmd:
                patch["yolo_conf"] = float(cmd["yolo_conf"])
            if "min_neighbors" in cmd:
                patch["min_neighbors"] = int(cmd["min_neighbors"])
            self._apply_config(patch)
            self.emit({"type": "config", "config": self.cfg,
                       "enabled": self.enabled, "inspect": self.inspect})
        elif name == "review":
            path = str(self.cfg.get("sample_dir") or default_sample_dir())
            iw = float(self.cfg.get("sample_truth_window", self.cfg.get("input_window", 2.0)))
            action = cmd.get("action", "list")
            try:
                if action == "label":
                    raw = os.path.basename(str(cmd.get("sample") or ""))
                    label = cmd.get("label")
                    if label in ("positive", "negative", "excluded") and raw:
                        rev = load_reviews(path)
                        rev[raw] = label
                        save_reviews(path, rev)
                    self.emit({"type": "review", "ok": True})
                elif action == "thumb":
                    raw = os.path.basename(str(cmd.get("sample") or ""))
                    img_path = os.path.join(path, raw)
                    if os.path.isfile(img_path):
                        im = Image.open(img_path).convert("RGB")
                        im.thumbnail((240, 180))
                        buf = io.BytesIO()
                        im.save(buf, format="JPEG", quality=70)
                        b64 = base64.b64encode(buf.getvalue()).decode("ascii")
                    else:
                        b64 = ""
                    self.emit({"type": "review", "thumb": b64, "sample": raw})
                else:
                    items = read_samples(path, iw)
                    out = [{"raw": os.path.basename(p),
                            "time": meta.get("time", ""),
                            "label": label,
                            "last_input_sec": meta.get("last_input_sec"),
                            "gate": meta.get("gate", "")}
                           for p, meta, label in items[-80:][::-1]]
                    self.emit({"type": "review", "items": out})
            except Exception as exc:
                self.emit({"type": "review", "error": str(exc)})
        elif name == "sample_stats":
            self.emit({"type": "sample_stats",
                       "data": sample_stats(
                           str(self.cfg.get("sample_dir") or default_sample_dir()),
                           float(self.cfg.get("sample_truth_window", self.cfg.get("input_window", 2.0))))})
        elif name == "clear_samples":
            path = str(self.cfg.get("sample_dir") or default_sample_dir())
            if self.learning:
                self.emit({"type": "cleared", "ok": False, "reason": "正在学习中，请稍后再清除"})
                return
            try:
                removed = 0
                meta_files = ("samples.jsonl", "reviews.json",
                              "samples.jsonl.tmp", "reviews.json.tmp")
                if os.path.isdir(path):
                    for fn in os.listdir(path):
                        low = fn.lower()
                        if low.endswith((".jpg", ".jpeg")) or low in meta_files:
                            full = os.path.join(path, fn)
                            if os.path.isfile(full):
                                os.remove(full)
                                removed += 1
                if self.collector is not None:
                    self.collector.count = 0
                    self.collector.last_time = 0.0
                    self.collector.last_thumb = None
                self.print_log(f"[INFO] 已清除留样：{removed} 个文件（日志与配置保留）")
                self.emit({"type": "cleared", "ok": True, "removed": removed})
            except Exception as exc:
                self.print_log(f"[WARN] 清除留样失败: {exc}")
                self.emit({"type": "cleared", "ok": False, "reason": str(exc)})
        elif name == "list_cameras":
            self.emit({"type": "cameras", "cameras": self._cameras_payload()})
        elif name == "quit":
            self.stop_event.set()

    def _do_learn(self):
        try:
            res = learn_from_samples(
                str(self.cfg.get("sample_dir") or default_sample_dir()),
                float(self.cfg["yolo_conf"]), int(self.cfg["min_neighbors"]),
                dict(self.cfg.get("detectors") or {}),
                input_window=float(self.cfg.get("sample_truth_window", self.cfg.get("input_window", 2.0))),
                progress_cb=lambda d, t: self.emit(
                    {"type": "learn_progress", "done": d, "total": t}),
                cancel_check=self.stop_event.is_set,
            )
            self.learn_result = res
            if res.get("ok"):
                rec, cur = res["recommend"], res["current"]
                self.print_log(
                    f"[LEARN] 当前召回 {cur['recall']*100:.0f}% -> "
                    f"推荐 YOLO {rec['yolo_conf']:.2f}、Haar {rec['min_neighbors']}，"
                    f"召回 {rec['recall']*100:.0f}%")
            self.emit({"type": "learn", "result": res})
        except Exception as exc:
            self.emit({"type": "learn", "ok": False, "reason": str(exc)})
        finally:
            self.learning = False

    def _maybe_auto_learn(self):
        if not self.cfg.get("auto_learn", False) or self.learning:
            return
        if self.samples_since_learn < int(self.cfg.get("auto_learn_every", 10)):
            return
        self.samples_since_learn = 0
        self.print_log("[INFO] 新增留样达到阈值，开始后台样本学习...")
        threading.Thread(target=self._do_learn, daemon=True).start()

    # ------------------------------------------------------------ 帧编码
    def _encode_frame(self, frame, boxes, debug):
        im = Image.fromarray(cv2.cvtColor(frame, cv2.COLOR_BGR2RGB))
        im.thumbnail((MON_W, MON_H))
        canvas = Image.new("RGB", (MON_W, MON_H), (32, 36, 44))
        canvas.paste(im, ((MON_W - im.width) // 2, (MON_H - im.height) // 2))
        if debug and boxes:
            sx, sy = im.width / frame.shape[1], im.height / frame.shape[0]
            ox, oy = (MON_W - im.width) // 2, (MON_H - im.height) // 2
            draw = ImageDraw.Draw(canvas)
            for (x, y, w, h, key) in boxes:
                c = BOX_COLORS.get(key, (46, 204, 113))
                x1, y1 = ox + x * sx, oy + y * sy
                x2, y2 = ox + (x + w) * sx, oy + (y + h) * sy
                draw.rectangle([x1, y1, x2, y2], outline=c, width=2)
                label_w = max(44, 8 * len(key) + 8)
                draw.rectangle([x1, max(0, y1 - 14), x1 + label_w, max(0, y1)], fill=c)
                draw.text((x1 + 4, max(0, y1 - 12)), key, fill=(16, 20, 26))
        buf = io.BytesIO()
        canvas.save(buf, format="JPEG", quality=76)
        return base64.b64encode(buf.getvalue()).decode("ascii")

    # ------------------------------------------------------------ 监控循环
    def _monitor_loop(self):
        if self.startup_delay:
            time.sleep(10)
        stable_window = 1.5
        last_seen = time.monotonic()
        last_person_change = last_seen
        hit_times = deque()
        prev_stable = None
        next_detect = 0.0
        next_frame_push = 0.0
        last_state_push = 0.0
        cached_frame = None
        boxes, counts, scores = [], {}, {}
        ir_hit = False
        gate = "等待首帧"
        fps = 0.0
        detect_ms = 0.0
        frame_no = 0
        read_failures = 0
        locked_state = False
        prev_frame_time = last_seen
        camera_error = ""
        last_lock_at = 0.0
        dim_warned = False
        dimming = False
        last_grace_log = 0.0
        grace_used = False

        while not self.stop_event.is_set():
            if not self.enabled:
                self._release_cameras()
                self.dimmer.restore()
                dim_warned = False
                camera_error = ""
                time.sleep(0.2)
                continue

            if is_workstation_locked():
                if not locked_state:
                    self._release_cameras()
                    self.dimmer.restore()
                    dim_warned = False
                    locked_state = True
                    self.print_log("[INFO] 会话已锁定，暂停摄像头；解锁后自动恢复。")
                time.sleep(2.0)
                continue

            if locked_state:
                locked_state = False
                self._open_camera()
                last_seen = time.monotonic()
                last_person_change = last_seen
                hit_times.clear()
                prev_stable = None
                next_detect = 0.0
                self.print_log("[INFO] 会话已解锁，恢复监控。")

            with self.cam_lock:
                cap = self.cap
            if cap is None:
                self._open_camera()
                with self.cam_lock:
                    cap = self.cap
                if cap is None:
                    camera_error = "未找到摄像头，请在设置中选择设备"
                    time.sleep(1.5)
                    continue
                camera_error = ""
                last_seen = time.monotonic()
                last_person_change = last_seen
                hit_times.clear()
                prev_stable = None
                next_detect = 0.0

            now = time.monotonic()
            fast = self.debug_on or bool(self.cfg.get("full_speed", False))
            # 全速模式/实时调试不按采样间隔限速；普通模式按 interval 检测
            eff_interval = 0.0 if fast else max(0.0, float(self.cfg.get("interval") or 1.0))
            # 画面推送最高约 12fps，避免 JPEG 编码占满 CPU（不影响检测频率）
            min_push_gap = 0.08 if fast else eff_interval
            do_detect = (eff_interval <= 0.0 or now >= next_detect)
            if do_detect:
                try:
                    ok, frame = cap.read()
                except Exception:
                    ok, frame = False, None
                if not ok:
                    read_failures += 1
                    if read_failures >= 10:
                        self._open_camera()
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
                    camera_error = f"检测异常: {exc}"
                    time.sleep(1.0)
                    continue
                detect_ms = (time.monotonic() - t0) * 1000
                irc = self.ir_capture
                if self.ir_active and irc is not None and ir_camera is not None:
                    gray = irc.read_gray()
                    self.ir_illuminated = bool(irc.illuminated)
                    ir_hit = (gray is not None and
                              ir_camera.detect_ir_person(gray, self.detector.min_neighbors))
                    counts["IR"] = 1 if ir_hit else 0
                else:
                    ir_hit = False
                    counts.pop("IR", None)
                cached_frame = frame
                next_detect = now + eff_interval
                inst = 1.0 / max(0.001, now - prev_frame_time)
                fps = inst if fps == 0.0 else fps * 0.85 + inst * 0.15
                prev_frame_time = now
                frame_no += 1
                camera_error = ""
                if now >= next_frame_push:
                    next_frame_push = now + min_push_gap
                    try:
                        jpg = self._encode_frame(frame, boxes, True)
                        self.emit({"type": "frame", "data": jpg, "debug": self.debug_on,
                                   "frame_no": frame_no})
                    except Exception as exc:
                        self.print_log(f"[WARN] 画面编码失败: {exc}")
            else:
                frame = cached_frame

            person, dual_ready, gate = self.detector.judge(counts, ir_enabled=self.ir_active)
            if do_detect and person:
                hit_times.append(now)
            while hit_times and now - hit_times[0] > stable_window:
                hit_times.popleft()
            stable = len(hit_times) > 0
            if stable:
                last_seen = now
            if stable != prev_stable:
                last_person_change = now
                prev_stable = stable
                if stable:
                    self.print_log(f"[STATE] {time.strftime('%H:%M:%S')} 检测到有人 -> 保持不锁屏 ({gate})")
                else:
                    self.print_log(f"[STATE] {time.strftime('%H:%M:%S')} 无人 -> 开始倒计时")

            input_window = float(self.cfg.get("input_window", 2.0))
            sample_truth_window = float(
                self.cfg.get("sample_truth_window", self.cfg.get("input_window", 2.0)))
            idle_sec = seconds_since_input()
            input_active = idle_sec <= input_window
            sample_input_active = idle_sec <= sample_truth_window
            if self.collector is not None and do_detect and not stable and sample_input_active:
                path = self.collector.maybe_save(
                    frame, boxes, counts, scores, gate,
                    self.detector.yolo_conf, self.detector.min_neighbors,
                    idle_sec, now,
                )
                if path:
                    self.samples_since_learn += 1
                    self.print_log(
                        f"[SAMPLE] 有键鼠输入但判无人 -> 已留样 #{self.collector.count}: {path}")
                    self._maybe_auto_learn()

            timeout = float(self.cfg["timeout"])
            remaining = max(0.0, timeout - (now - last_seen))
            # 暗屏窗口与暂缓窗口都不超过锁屏阈值，避免 dim_seconds > timeout 时
            # 倒计时被重置后仍落在窗口内导致屏幕常暗或反复暂缓
            dim_window = min(self.dimmer.seconds, timeout)
            # 倒计时重置后允许下一轮重新给一次确认窗口
            if remaining >= timeout - 0.5:
                grace_used = False

            # 键鼠活动视为「肯定有人」：立即清零倒计时，避免最后一秒回来仍被锁
            if not stable and input_active and self.enabled and not self.inspect:
                last_seen = now
                remaining = timeout
                if now - last_grace_log > 3.0:
                    last_grace_log = now
                    self.print_log("[INFO] 检测到键鼠活动 -> 视为有人，重置倒计时")
            # 暗屏前 1 秒若 YOLO 或 IR 单组命中，只记录一次确认提示，不回拨/不续命倒计时。
            # 这样既给刚进画面的人留一次双模型确认机会，又保证暗屏与锁屏按阈值准时触发，
            # 避免 YOLO 持续单组误报把 remaining 反复推回暗屏窗口之外而卡死。
            elif (not stable and self.enabled and not self.inspect and not grace_used
                  and dim_window < remaining <= min(dim_window + 1.0, timeout)
                  and (counts.get("YOLO", 0) > 0 or (self.ir_active and ir_hit))):
                grace_used = True
                self.print_log(f"[INFO] 暗屏前检测到疑似有人 ({gate}) -> 等待双模型确认，倒计时继续")

            elapsed = max(0.0, timeout - remaining)

            # 倒计时末尾调低屏幕亮度提醒；仅当倒计时真正在走（elapsed>0）时生效，
            # 检测到人或键鼠活动把倒计时重置后应立即恢复亮度
            if self.enabled and not self.inspect and elapsed > 0 and 0 < remaining <= dim_window:
                dimming = True
                if not dim_warned:
                    dim_warned = True
                    if self.dimmer.dim():
                        self.print_log(
                            f"[INFO] 倒计时最后 {dim_window:g} 秒，已调低屏幕亮度提醒即将锁屏 "
                            f"(方式: {self.dimmer.method})")
                    else:
                        self.print_log(
                            f"[INFO] 倒计时最后 {dim_window:g} 秒，硬件调暗不可用，改用全屏遮罩提醒即将锁屏")
            else:
                dimming = False
                if self.dimmer.restore():
                    self.print_log("[INFO] 屏幕亮度已恢复")
                dim_warned = False

            if now - last_state_push >= 0.15:
                last_state_push = now
                stats = sample_stats(
                    str(self.cfg.get("sample_dir") or default_sample_dir()),
                    sample_truth_window)
                confs = [v for b, v in scores.items() if b[4] == "YOLO"]
                self.emit({
                    "type": "state",
                    "data": {
                        "enabled": self.enabled, "debug": self.debug_on,
                        "inspect": self.inspect, "camera": self.cam_index,
                        "full_speed": bool(self.cfg.get("full_speed", False)),
                        "interval": eff_interval,
                        "timeout": timeout, "stable": stable, "person": person,
                        "remaining": remaining, "elapsed": elapsed,
                        "counts": counts, "gate": gate,
                        "yolo_max_conf": max(confs) if confs else 0.0,
                        "fps": fps, "detect_ms": detect_ms,
                        "camera_error": camera_error, "locked": False,
                        "dimming": dimming,
                        "dim_method": (self.dimmer.method or "overlay") if dimming else "",
                        "ir_active": self.ir_active, "ir_hit": ir_hit,
                        "ir_illuminated": self.ir_illuminated,
                        "sample_count": self.collector.count if self.collector else 0,
                        "sample_stats": stats,
                    },
                })

            if not self.inspect and remaining <= 0:
                if now - last_lock_at >= 15.0:
                    last_lock_at = now
                    # 先通知前端撤掉调暗遮罩，再释放摄像头与红外通道
                    self.emit({"type": "state", "data": {
                        "dimming": False, "dim_method": "", "remaining": 0.0,
                    }})
                    # 先释放摄像头与红外通道，避免 Windows Hello 提示相机被占用
                    self._release_cameras()
                    self.dimmer.restore()
                    dim_warned = False
                    self.print_log("[INFO] 已释放摄像头与红外通道，准备锁屏")
                    time.sleep(0.4)
                    lock_workstation()
                # 等锁屏桌面切换完成，避免检测尚未生效就重复触发锁屏
                time.sleep(4.0)
            else:
                time.sleep(0.015 if self.debug_on else 0.05)

    def run(self):
        self._sync_cv_threads()
        self._sync_efficiency_mode()
        dev = str(self.cfg.get("compute_device") or "auto").lower()
        pref = {"auto": 0, "igpu": 1, "dgpu": 2, "cpu": 0}.get(dev, 0)
        if pref != 0:
            gpu_select.apply_gpu_preference(pref)
        self._init_all()
        self.print_log(f"[INFO] YOLO 推理后端：{getattr(self.detector, 'yolo_backend', 'OpenCV DNN · CPU')}"
                       f"（设备={dev}）")

        def stdin_loop():
            try:
                for line in sys.stdin:
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        self.commands.put(json.loads(line))
                    except Exception:
                        pass
            except Exception:
                pass
            finally:
                self.stop_event.set()

        threading.Thread(target=stdin_loop, name="BackendStdin", daemon=True).start()
        self.emit({"type": "hello", "config": self.cfg, "enabled": self.enabled,
                   "inspect": self.inspect, "cameras": self._cameras_payload(),
                   "gpus": gpu_select.list_physical_gpus(),
                   "gpu_pref": int(self.cfg.get("gpu_pref", 0) or 0),
                   "compute_device": str(self.cfg.get("compute_device") or "auto"),
                   "compute_backend": getattr(self.detector, "yolo_backend", "OpenCV DNN · CPU"),
                   "log_path": log_file_path(),
                   "sample_dir": str(self.cfg.get("sample_dir") or default_sample_dir())})
        self.print_log("[INFO] PresenceLock 后端已启动（日志写入样本目录）")

        thread = threading.Thread(target=self._monitor_loop, name="BackendMonitor", daemon=True)
        thread.start()
        while not self.stop_event.is_set():
            try:
                cmd = self.commands.get(timeout=0.2)
                self._handle_cmd(cmd)
            except queue.Empty:
                continue
            except Exception as exc:
                self.print_log(f"[WARN] 命令处理异常: {exc}")
        with self.cam_lock:
            if self.cap is not None:
                self.cap.release()
                self.cap = None
        self._close_ir()
        self.dimmer.restore()
        self.print_log("[INFO] PresenceLock 后端已退出，摄像头已释放。")


def run(proto_out, startup_delay=False):
    b = Backend(proto_out)
    b.startup_delay = startup_delay
    b.run()
    return 0


def main(startup_delay=False):
    """入口：先把原始 stdout 留给 JSON 协议，再把 print 重定向到日志文件。"""
    proto = os.fdopen(os.dup(1), "w", encoding="utf-8", buffering=1)
    from presence_lock import setup_logging
    setup_logging(tee=False)
    return run(proto, startup_delay=startup_delay)


if __name__ == "__main__":
    raise SystemExit(main())
