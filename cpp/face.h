// PresenceLock 2.1.5 · Native — 人脸检测运行时 FaceRuntime 与 FaceBox 声明（YuNet / SCRFD）
// 文件：face.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"

namespace pl {

struct FaceBox {
  float x, y, w, h;   // 原始帧坐标
  float conf;
};

// YuNet ONNX 人脸检测运行时，优先通过 ONNX Runtime DirectML 在独显上执行
class FaceRuntime {
 public:
  static FaceRuntime& instance();
  bool load(const std::string& model_path, const std::string& device,
            const std::string& kind = "yunet");
  void close();
  bool ready() const { return ready_; }
  std::string backend() const { return backend_; }
  std::string kind() const { return kind_; }
  std::string last_error() const { return last_error_; }
  bool detect(const cv::Mat& frame_bgr, float min_conf, std::vector<FaceBox>& out);

 private:
  FaceRuntime();
  ~FaceRuntime();
  bool ensure_dll();
  void close_locked();

  void* dll_ = nullptr;
  void* env_ = nullptr;
  void* session_ = nullptr;
  std::string input_name_;
  std::string model_path_;
  std::string device_;
  std::string backend_;
  std::string kind_ = "yunet";
  std::string last_error_;
  bool ready_ = false;
};

}  // namespace pl
