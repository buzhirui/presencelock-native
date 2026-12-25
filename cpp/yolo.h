// PresenceLock 2.1.20 · Native — YOLO 人体检测运行时 YoloRuntime 与 YoloCandidate 声明
// 文件：yolo.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"

namespace pl {

// YoloCandidate：YOLO 人体候选框（坐标、类别与置信度）
struct YoloCandidate {
  float x, y, w, h;   // 原始帧坐标
  float conf;
};

// YoloRuntime：YOLO 人体检测运行时，动态加载 ONNX Runtime
class YoloRuntime {
 public:
  // 返回全局单例实例
  static YoloRuntime& instance();
  // 加载 ONNX 模型并初始化会话
  bool load(const std::string& model_path, const std::string& device);
  // 关闭推理会话并释放资源
  void close();
  bool ready() const { return ready_; }
  std::string backend() const { return backend_; }
  std::string last_error() const { return last_error_; }
  // 与 cv2.dnn.blobFromImage(frame, 1/255, (640,640), swapRB=True, crop=False) + forward()[0] 完全一致
  bool infer(const cv::Mat& frame_bgr, float min_conf, std::vector<YoloCandidate>& out);
  // 学习专用：低阈值返回所有候选框（不带 NMS）
  bool infer_raw(const cv::Mat& frame_bgr, float min_conf,
                 std::vector<float>& cand, std::vector<float>& confs);

 private:
  YoloRuntime();
  ~YoloRuntime();
  // 按需动态加载 ONNX Runtime 与 DirectML DLL
  bool ensure_dll();
  // 在持锁状态下释放推理会话内部资源
  void close_locked();
  // 执行 session
  bool run_session(const cv::Mat& frame_bgr, std::vector<float>& output);

  void* dll_ = nullptr;
  void* env_ = nullptr;
  void* session_ = nullptr;
  std::string input_name_;
  std::string output_name_;
  std::string model_path_;
  std::string device_;
  std::string backend_;
  std::string last_error_;
  bool ready_ = false;
};

}  // namespace pl
