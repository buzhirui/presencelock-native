// PresenceLock 2.1.23 · Native — 红外/Hello 摄像头枚举 IRCapture 与 HelloGroupInfo 声明
// 文件：ir.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"

namespace pl {

// HelloGroupInfo：Windows Hello / 红外摄像头设备分组信息
struct HelloGroupInfo {
  std::string group_id;
  std::string group_name;
  std::string color_name;
  std::string ir_name;
};

// IRCapture：红外/Hello 摄像头采集器，通过 WinRT MediaCapture 实现
class IRCapture {
 public:
  IRCapture();
  ~IRCapture();
  // 启动异步采集或任务执行
  bool start(const std::string& group_id);
  // 把采集帧转换为灰度图供级联分类器使用
  cv::Mat read_gray();
  // 关闭推理会话并释放资源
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
