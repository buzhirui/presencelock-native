// PresenceLock 2.1.23 · Native — 屏幕亮度提醒器 ScreenDimmer 声明（锁屏前渐暗提示）
// 文件：dimmer.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"

namespace pl {

// ScreenDimmer：屏幕亮度提醒器：锁屏前渐暗并在需要时恢复
class ScreenDimmer {
 public:
  explicit ScreenDimmer(double seconds = 3.0, double ratio = 0.05);
  ~ScreenDimmer();
  // 降低屏幕亮度作为锁屏前提醒
  bool dim();
  // 恢复调光前的原始屏幕亮度
  bool restore();
  bool dimmed() const { return dimmed_; }
  std::string method() const { return method_; }
  double seconds = 3.0;

 private:
  // 通过显示器 DDC/CI 调节亮度
  bool dim_ddc();
  // 通过 Gamma 表调节屏幕亮度（DDC 不可用时的回退）
  bool dim_gamma();
  double ratio_ = 0.05;
  bool dimmed_ = false;
  std::string method_;
  std::vector<std::tuple<HANDLE, DWORD, DWORD, DWORD>> ddc_entries_;
  std::vector<std::pair<HDC, std::array<WORD, 768>>> gamma_entries_;
};

}  // namespace pl
