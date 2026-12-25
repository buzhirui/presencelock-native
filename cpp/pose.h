// PresenceLock 2.1.16 · Native — 姿态骨架运行时 PoseRuntime 声明（YOLOv8n-pose）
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
  // 返回全局单例实例
  static PoseRuntime& instance();
  // 加载 ONNX 模型并初始化会话
  bool load(const std::string& model_path, const std::string& device);
  // 关闭推理会话并释放资源
  void close();
  bool ready() const { return ready_; }
  std::string backend() const { return backend_; }
  std::string last_error() const { return last_error_; }
  // 执行一轮多通道检测并输出融合判定结果
  bool detect(const cv::Mat& frame_bgr, float min_conf, std::vector<YoloCandidate>& out);

 private:
  PoseRuntime();
  ~PoseRuntime();
  // 按需动态加载 ONNX Runtime 与 DirectML DLL
  bool ensure_dll();
  // 在持锁状态下释放推理会话内部资源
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
