// PresenceLock 2.1.10 · Native — 屏幕亮度提醒器实现：DDC/CI 与 Gamma 两种调光方式，支持恢复原亮度
// 文件：dimmer.cpp（由 build_native.py / MSVC x64 编译）

#include "dimmer.h"
#include <d3d9types.h>
#include <dxva2api.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#pragma comment(lib, "dxva2.lib")
#pragma comment(lib, "gdi32.lib")

namespace pl {

// 构造 ScreenDimmer：屏幕亮度提醒器：锁屏前渐暗并在需要时恢复
ScreenDimmer::ScreenDimmer(double seconds, double ratio)
    : seconds(seconds), ratio_(ratio) {}
// 释放 ScreenDimmer 持有的资源
ScreenDimmer::~ScreenDimmer() { restore(); }

namespace {
std::vector<HMONITOR> g_monitors;
BOOL CALLBACK collect_monitors(HMONITOR h, HDC, LPRECT, LPARAM) {
  g_monitors.push_back(h);
  return TRUE;
}
}  // namespace

// 通过显示器 DDC/CI 调节亮度
bool ScreenDimmer::dim_ddc() {
  bool changed = false;
  g_monitors.clear();
  EnumDisplayMonitors(nullptr, nullptr, collect_monitors, 0);
  for (HMONITOR hmon : g_monitors) {
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hmon, &count) || !count) continue;
    std::vector<PHYSICAL_MONITOR> arr(count);
    if (!GetPhysicalMonitorsFromHMONITOR(hmon, count, arr.data())) continue;
    for (auto& pm : arr) {
      DWORD mn = 0, cur = 0, mx = 0;
      if (GetMonitorBrightness(pm.hPhysicalMonitor, &mn, &cur, &mx) && mx > mn && cur > mn) {
        DWORD target = mn + std::max<DWORD>(1u, (DWORD)std::lround((cur - mn) * ratio_));
        target = std::min(target, mx);
        if (target < cur && SetMonitorBrightness(pm.hPhysicalMonitor, target)) {
          ddc_entries_.emplace_back(pm.hPhysicalMonitor, cur, mn, mx);
          changed = true;
          continue;
        }
      }
      DestroyPhysicalMonitor(pm.hPhysicalMonitor);
    }
  }
  return changed;
}

// 通过 Gamma 表调节屏幕亮度（DDC 不可用时的回退）
bool ScreenDimmer::dim_gamma() {
  static const double factors[] = {0.5, 0.55, 0.6, 0.7, 0.8};
  bool changed = false;
  for (int i = 0; i < 16; ++i) {
    DISPLAY_DEVICEW dev{};
    dev.cb = sizeof(dev);
    if (!EnumDisplayDevicesW(nullptr, i, &dev, 0)) break;
    HDC dc = CreateDCW(nullptr, dev.DeviceName, nullptr, nullptr);
    if (!dc) continue;
    std::array<WORD, 768> orig{};
    if (!GetDeviceGammaRamp(dc, orig.data())) {
      for (int ch = 0; ch < 3; ++ch)
        for (int k = 0; k < 256; ++k) orig[ch * 256 + k] = (WORD)(k * 257);
    }
    bool applied = false;
    for (double f : factors) {
      std::array<WORD, 768> target{};
      for (size_t k = 0; k < 768; ++k)
        target[k] = (WORD)std::min(65535, (int)std::lround(orig[k] * f));
      if (SetDeviceGammaRamp(dc, target.data())) {
        gamma_entries_.emplace_back(dc, orig);
        changed = true;
        applied = true;
        break;
      }
    }
    if (!applied) DeleteDC(dc);
  }
  return changed;
}

// 降低屏幕亮度作为锁屏前提醒
bool ScreenDimmer::dim() {
  if (dimmed_) return true;
  if (dim_ddc()) { method_ = "ddc"; dimmed_ = true; return true; }
  if (dim_gamma()) { method_ = "gamma"; dimmed_ = true; return true; }
  method_.clear();
  return false;
}

// 恢复调光前的原始屏幕亮度
bool ScreenDimmer::restore() {
  if (!dimmed_) return false;
  for (auto& [h, orig, _mn, _mx] : ddc_entries_) {
    SetMonitorBrightness(h, orig);
    DestroyPhysicalMonitor(h);
  }
  ddc_entries_.clear();
  for (auto& [dc, orig] : gamma_entries_) {
    SetDeviceGammaRamp(dc, orig.data());
    DeleteDC(dc);
  }
  gamma_entries_.clear();
  method_.clear();
  dimmed_ = false;
  return true;
}

}  // namespace pl
