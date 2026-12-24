// PresenceLock 2.1.5 · Native — 红外/Hello 摄像头枚举 IRCapture 与 HelloGroupInfo 声明
// 文件：ir.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"

namespace pl {

struct HelloGroupInfo {
  std::string group_id;
  std::string group_name;
  std::string color_name;
  std::string ir_name;
};

class IRCapture {
 public:
  IRCapture();
  ~IRCapture();
  bool start(const std::string& group_id);
  cv::Mat read_gray();
  void close();
  bool ok() const { return ok_; }
  bool illuminated() const { return illuminated_; }
  std::string last_error() const { return last_error_; }

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::string group_id_;
  std::atomic<bool> ok_{false};
  std::atomic<bool> illuminated_{false};
  std::string last_error_;
  std::mutex mu_;
};

// 返回 {RGB 摄像头名称(小写) -> Hello 组信息}
std::map<std::string, HelloGroupInfo> hello_camera_map(bool refresh = false);

}  // namespace pl
