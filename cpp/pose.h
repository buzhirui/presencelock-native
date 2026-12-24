// PresenceLock 2.1.5 · Native — 姿态骨架运行时 PoseRuntime 声明（YOLOv8n-pose）
// 文件：pose.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"
#include "yolo.h"

namespace pl {

// YOLOv8n-pose ONNX 姿态关键点运行时（DirectML 优先，CPU 兜底）
// 输出人体框；要求至少 5 个关键点可见，避免把静态背景误判为人体骨架
class PoseRuntime {
 public:
  static PoseRuntime& instance();
  bool load(const std::string& model_path, const std::string& device);
  void close();
  bool ready() const { return ready_; }
  std::string backend() const { return backend_; }
  std::string last_error() const { return last_error_; }
  bool detect(const cv::Mat& frame_bgr, float min_conf, std::vector<YoloCandidate>& out);

 private:
  PoseRuntime();
  ~PoseRuntime();
  bool ensure_dll();
  void close_locked();

  void* dll_ = nullptr;
  void* env_ = nullptr;
  void* session_ = nullptr;
  std::string input_name_;
  std::string output_name_;
  std::string backend_;
  std::string last_error_;
  bool ready_ = false;
};

}  // namespace pl
