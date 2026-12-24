#pragma once
#include "common.h"

namespace pl {

class ScreenDimmer {
 public:
  explicit ScreenDimmer(double seconds = 3.0, double ratio = 0.05);
  ~ScreenDimmer();
  bool dim();
  bool restore();
  bool dimmed() const { return dimmed_; }
  std::string method() const { return method_; }
  double seconds = 3.0;

 private:
  bool dim_ddc();
  bool dim_gamma();
  double ratio_ = 0.05;
  bool dimmed_ = false;
  std::string method_;
  std::vector<std::tuple<HANDLE, DWORD, DWORD, DWORD>> ddc_entries_;
  std::vector<std::pair<HDC, std::array<WORD, 768>>> gamma_entries_;
};

}  // namespace pl
