#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""YOLO 推理运行时：在独显 / 集显 / CPU 上执行 ONNX 模型。

使用 ONNX Runtime（DirectML + CPU providers）统一承载三种算力：
  - auto / dgpu / igpu：DmlExecutionProvider，实际适配器由 Windows 每应用
    GPU 偏好（HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences）决定，
    分别对应系统默认 / 高性能（独显）/ 省电（集显）；
  - cpu：CPUExecutionProvider，完全不使用 GPU。

对外提供与 cv2.dnn.Net 兼容的 setInput() / forward() 接口，便于无缝替换。
若 ONNX Runtime 不可用，自动回退到 OpenCV DNN（CPU）。
"""

import os

try:
    import cv2
except ImportError:
    cv2 = None

try:
    import numpy as np
except ImportError:
    np = None

try:
    import onnxruntime as ort
except Exception:
    ort = None

COMPUTE_DEVICES = ("auto", "dgpu", "igpu", "cpu")


def ort_available():
    return ort is not None


def available_providers():
    if ort is None:
        return []
    try:
        return list(ort.get_available_providers())
    except Exception:
        return []


class YoloNet:
    """兼容 cv2.dnn.Net 的 YOLO 推理封装。"""

    def __init__(self, model_path: str, device: str = "auto"):
        self.model_path = model_path
        self.device = device if device in COMPUTE_DEVICES else "auto"
        self.backend = "OpenCV DNN · CPU"
        self.error = ""
        self._session = None
        self._input_name = "images"
        self._blob = None
        self._cv_net = None

        if not os.path.isfile(model_path):
            raise FileNotFoundError(model_path)

        if ort is not None:
            try:
                self._init_ort()
                return
            except Exception as exc:
                self.error = str(exc)
        if cv2 is not None:
            self._cv_net = cv2.dnn.readNetFromONNX(model_path)
            self.backend = "OpenCV DNN · CPU"
        else:
            raise RuntimeError(f"无法初始化 YOLO 推理运行时: {self.error}")

    def _init_ort(self):
        opts = ort.SessionOptions()
        try:
            opts.log_severity_level = 3
            # 小模型 + DirectML 不需要多线程 CPU 池；固定 1 线程可避免
            # 线程池在多次推理间反复唤醒造成的 CPU 抖动与耗电
            opts.intra_op_num_threads = 1
            opts.inter_op_num_threads = 1
            opts.execution_mode = ort.ExecutionMode.ORT_SEQUENTIAL
        except Exception:
            pass
        dml = "DmlExecutionProvider" in available_providers()
        if self.device == "cpu" or not dml:
            providers = ["CPUExecutionProvider"]
            provider_opts = [{}]
        else:
            providers = ["DmlExecutionProvider", "CPUExecutionProvider"]
            # Windows 每应用 GPU 偏好决定 device_id=0 对应的物理适配器
            provider_opts = [{"device_id": "0"}, {}]
        session = ort.InferenceSession(
            self.model_path, opts, providers=providers, provider_options=provider_opts)
        active = session.get_providers()
        self._session = session
        self._input_name = session.get_inputs()[0].name
        if "DmlExecutionProvider" in active:
            self.backend = "ONNX Runtime · DirectML"
        else:
            self.backend = "ONNX Runtime · CPU"

    def setInput(self, blob):
        self._blob = blob

    def forward(self):
        if self._session is not None:
            out = self._session.run(None, {self._input_name: self._blob})[0]
            return np.ascontiguousarray(out)
        self._cv_net.setInput(self._blob)
        return self._cv_net.forward()

    def close(self):
        self._session = None
        self._cv_net = None
        self._blob = None
