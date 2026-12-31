// PresenceLock 2.1.29 · Native — 统一 GPU 适配器枚举与 DirectML 显式绑定（单一真源）
// 文件：gpu.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"
#include "../_deps/ort/include/onnxruntime_c_api.h"

namespace pl {

// 物理 GPU 适配器信息（DXGI 枚举结果，已过滤虚拟/软件适配器并按 PCI 设备去重）
struct GpuAdapterInfo {
  std::string name;        // 适配器名称，如 "NVIDIA GeForce RTX 5060 Ti"
  std::string pci_vendor;  // 4 位十六进制，如 "10DE"
  std::string pci_device;  // 4 位十六进制
  size_t vram_bytes = 0;
  bool discrete = false;   // 是否独立显卡
  int dxgi_index = -1;     // DXGI EnumAdapters1 序号
};

// 一次运行内统一的 GPU 决策结果；三个 ONNX 运行时共用同一份
struct GpuSelection {
  std::string requested;   // compute_device: dgpu / igpu / cpu
  bool use_dml = false;
  int dxgi_index = -1;     // 显式绑定的 DXGI 适配器序号
  std::string adapter_name;
  std::string backend;     // "ONNX Runtime · DirectML" / "ONNX Runtime · CPU"
  std::string label;       // 含实际适配器名，供日志与界面显示
  std::string note;        // 降级或异常说明（空表示正常）
};

// 枚举全部可用物理适配器（过滤虚拟/软件/重复 PCI 设备）
std::vector<GpuAdapterInfo> list_gpu_adapters();

// 判断推理设备在当前硬件上是否可用（唯一硬件门禁，与模型规格无关）
// cpu 永远可用；dgpu 需要物理独显；igpu 需要任意物理适配器；auto 允许并自动回退
bool device_available(const std::string& compute_device);

// 按推理设备偏好选出目标适配器；结果与进程内缓存一致
GpuSelection select_gpu(const std::string& compute_device);

// 使用 ORT 1.22+ 的 EP 设备 API，把 SessionOptions 显式绑定到 sel.dxgi_index 对应的
// DmlExecutionProvider 硬件设备。不依赖 Windows GPU 偏好注册表、EcoQoS 或 device_id=0。
bool bind_dml(const OrtApi* api, OrtEnv* env, OrtSessionOptions* so,
              const GpuSelection& sel, std::string& err);

}  // namespace pl
