// PresenceLock 2.1.28 · Native — 统一 GPU 适配器枚举与 DirectML 显式绑定
// 文件：gpu.cpp（由 build_native.py / MSVC x64 编译）
//
// 设计要点：
// 1. 选卡只在此处完成，安装检测/运行时推理共用同一套过滤与识别规则；
// 2. 通过 ORT 1.22+ 的 GetEpDevices / SessionOptionsAppendExecutionProvider_V2
//    按 DxgiAdapterNumber 精确绑定 DmlExecutionProvider 硬件设备，
//    不依赖 Windows 每应用 GPU 偏好注册表、EcoQoS 或 device_id=0 的默认卡；
// 3. 日志与界面显示实际绑定的适配器名称，杜绝「显示独显、实跑集显」。

#include "gpu.h"

#include <dxgi1_4.h>
#include <wrl/client.h>

#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace pl {

namespace {

std::string hex4(UINT v) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04x", v);
  return buf;
}

// 过滤软件渲染、Microsoft Basic Render 与远程/虚拟显示适配器
bool is_virtual_or_software(const std::string& name, UINT vendor, UINT flags) {
  if (flags & DXGI_ADAPTER_FLAG_SOFTWARE) return true;
  if (vendor == 0x1414) return true;  // Microsoft Basic Render Driver
  std::string low = to_lower(name);
  static const char* kVirtual[] = {
      "microsoft basic render", "swiftshader", "orayidd", "mumu",
      "sunlogin", "virtual display", "hyper-v", "wbdi"};
  for (const char* kw : kVirtual) {
    if (low.find(kw) != std::string::npos) return true;
  }
  return false;
}

// 结合 PCI 厂商与项目既有的跨厂商型号规则判断独显
bool classify_discrete(const std::string& name, UINT vendor) {
  if (vendor == 0x10DE) return true;  // NVIDIA 均为独显
  return is_discrete_gpu(name);
}

int meta_int(const OrtApi* api, const OrtKeyValuePairs* kv, const char* key) {
  if (!kv) return -1;
  const char* const* keys = nullptr;
  const char* const* vals = nullptr;
  size_t count = 0;
  api->GetKeyValuePairs(kv, &keys, &vals, &count);
  for (size_t i = 0; i < count; ++i) {
    if (keys[i] && vals[i] && std::strcmp(keys[i], key) == 0) return std::atoi(vals[i]);
  }
  return -1;
}

std::string meta_str(const OrtApi* api, const OrtKeyValuePairs* kv, const char* key) {
  if (!kv) return {};
  const char* const* keys = nullptr;
  const char* const* vals = nullptr;
  size_t count = 0;
  api->GetKeyValuePairs(kv, &keys, &vals, &count);
  for (size_t i = 0; i < count; ++i) {
    if (keys[i] && vals[i] && std::strcmp(keys[i], key) == 0) return vals[i];
  }
  return {};
}

}  // namespace

std::vector<GpuAdapterInfo> list_gpu_adapters() {
  std::vector<GpuAdapterInfo> out;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return out;

  std::unordered_set<std::string> seen_pci;
  for (UINT i = 0; i < 32; ++i) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc))) continue;
    std::string name = to_utf8(desc.Description);
    if (is_virtual_or_software(name, desc.VendorId, desc.Flags)) continue;
    std::string key = hex4(desc.VendorId) + ":" + hex4(desc.DeviceId);
    if (!seen_pci.insert(key).second) continue;  // 同一物理卡可能被重复枚举

    GpuAdapterInfo info;
    info.name = name;
    info.pci_vendor = hex4(desc.VendorId);
    info.pci_device = hex4(desc.DeviceId);
    info.vram_bytes = desc.DedicatedVideoMemory;
    info.discrete = classify_discrete(name, desc.VendorId);
    info.dxgi_index = (int)i;
    out.push_back(std::move(info));
  }
  return out;
}

// 硬件可用性门禁：仅按物理适配器判断，不因用户所选模型而禁用任何设备
bool device_available(const std::string& compute_device) {
  if (compute_device == "cpu" || compute_device == "auto") return true;
  auto adapters = list_gpu_adapters();
  if (compute_device == "dgpu") {
    for (const auto& a : adapters) if (a.discrete) return true;
    return false;
  }
  return !adapters.empty();  // igpu
}

GpuSelection select_gpu(const std::string& compute_device) {
  static std::mutex mu;
  static std::unordered_map<std::string, GpuSelection> cache;

  std::lock_guard<std::mutex> lk(mu);
  auto it = cache.find(compute_device);
  if (it != cache.end()) return it->second;

  GpuSelection sel;
  sel.requested = compute_device;
  auto adapters = list_gpu_adapters();

  auto make_cpu = [&](const std::string& note) {
    sel.use_dml = false;
    sel.dxgi_index = -1;
    sel.adapter_name.clear();
    sel.backend = "ONNX Runtime · CPU";
    sel.label = note.empty() ? "CPU" : "CPU（" + note + "）";
    sel.note = note;
  };

  if (compute_device == "cpu") {
    make_cpu("");
  } else if (compute_device == "dgpu") {
    const GpuAdapterInfo* picked = nullptr;
    for (const auto& a : adapters) {
      if (a.discrete) { picked = &a; break; }
    }
    if (picked) {
      sel.use_dml = true;
      sel.dxgi_index = picked->dxgi_index;
      sel.adapter_name = picked->name;
      sel.backend = "ONNX Runtime · DirectML";
      sel.label = "DirectML · " + picked->name;
    } else {
      make_cpu("未找到可用独显，已回退 CPU");
      log_warn("GPU 决策：请求独显但未找到可用物理独显，显式回退 CPU");
    }
  } else {
    // igpu：优先非独显物理适配器；若没有则退到任意可用物理适配器
    const GpuAdapterInfo* picked = nullptr;
    for (const auto& a : adapters) {
      if (!a.discrete) { picked = &a; break; }
    }
    if (!picked && !adapters.empty()) picked = &adapters.front();
    if (picked) {
      sel.use_dml = true;
      sel.dxgi_index = picked->dxgi_index;
      sel.adapter_name = picked->name;
      sel.backend = "ONNX Runtime · DirectML";
      sel.label = "DirectML · " + picked->name;
    } else {
      make_cpu("未找到可用集显，已回退 CPU");
      log_warn("GPU 决策：请求集显但未找到可用物理适配器，显式回退 CPU");
    }
  }

  if (sel.note.empty()) {
    log_info("GPU 决策：" + (compute_device.empty() ? "默认" : compute_device) +
             " -> " + sel.label +
             (sel.dxgi_index >= 0 ? "（DXGI adapter " + std::to_string(sel.dxgi_index) + "）" : ""));
  }
  cache[compute_device] = sel;
  return sel;
}

// 通过 ORT 官方 EP 设备 API 显式绑定目标物理适配器
bool bind_dml(const OrtApi* api, OrtEnv* env, OrtSessionOptions* so,
              const GpuSelection& sel, std::string& err) {
  err.clear();
  if (!api || !env || !so) { err = "ORT API/Env/SessionOptions 为空"; return false; }
  if (!sel.use_dml || sel.dxgi_index < 0) return true;  // CPU 模式不挂载 DML EP

  const OrtEpDevice* const* devs = nullptr;
  size_t count = 0;
  auto st = api->GetEpDevices(env, &devs, &count);
  if (st != nullptr) {
    err = std::string("GetEpDevices 失败: ") + api->GetErrorMessage(st);
    api->ReleaseStatus(st);
    return false;
  }

  const OrtEpDevice* chosen = nullptr;
  for (size_t i = 0; i < count; ++i) {
    const char* ep = api->EpDevice_EpName(devs[i]);
    if (!ep || std::strcmp(ep, "DmlExecutionProvider") != 0) continue;
    const OrtHardwareDevice* hw = api->EpDevice_Device(devs[i]);
    const OrtKeyValuePairs* kv = hw ? api->HardwareDevice_Metadata(hw) : nullptr;
    if (meta_int(api, kv, "DxgiAdapterNumber") == sel.dxgi_index) {
      chosen = devs[i];
      break;
    }
  }
  if (!chosen) {
    err = "ORT 未找到与 DXGI adapter " + std::to_string(sel.dxgi_index) +
          " 对应的 DmlExecutionProvider 设备";
    return false;
  }

  const OrtHardwareDevice* hw = api->EpDevice_Device(chosen);
  std::string desc = meta_str(api, hw ? api->HardwareDevice_Metadata(hw) : nullptr, "Description");
  st = api->SessionOptionsAppendExecutionProvider_V2(so, env, &chosen, 1, nullptr, nullptr, 0);
  if (st != nullptr) {
    err = std::string("SessionOptionsAppendExecutionProvider_V2 失败: ") + api->GetErrorMessage(st);
    api->ReleaseStatus(st);
    return false;
  }
  log_info("DirectML 显式绑定：" + (desc.empty() ? sel.label : desc) +
           "（DXGI adapter " + std::to_string(sel.dxgi_index) + "）");
  return true;
}

}  // namespace pl
