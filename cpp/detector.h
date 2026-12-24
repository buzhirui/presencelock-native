// PresenceLock 2.1.5 · Native — 综合存在检测器 PersonDetector 与判定结果结构声明
// 文件：detector.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"

namespace pl {

struct DetectResult {
  std::vector<Box> boxes;
  std::unordered_map<std::string, int> counts;
  std::unordered_map<Box, float, BoxHash> scores;
};

struct JudgeResult {
  bool person = false;
  bool dual_ready = false;
  std::string gate;
};

class PersonDetector {
 public:
  PersonDetector(const Config& cfg, bool debug_mode);
  bool configure(const Config& cfg);
  void set_debug(bool on) { debug_mode_ = on; }
  void set_yolo_conf(float c) { yolo_conf_ = c; }
  void set_min_neighbors(int n) { min_neighbors_ = n; }
  std::string backend() const;
  std::vector<std::string> enabled_keys() const;
  bool enabled(const std::string& key) const;
  DetectResult detect(const cv::Mat& frame_bgr);
  JudgeResult judge(const std::unordered_map<std::string, int>& counts,
                    bool ir_enabled = false) const;

  // 留样学习用的低阈值候选计算
  bool yolo_candidates(const cv::Mat& frame_bgr, float min_conf,
                       std::vector<float>& cand, std::vector<float>& confs);
  std::vector<Box> legacy_boxes(const cv::Mat& frame_bgr, const cv::Mat& gray,
                                int neighbors, const std::set<std::string>& flags);

  static std::string assets_dir();
  static bool detect_ir_person(const cv::Mat& gray, int min_neighbors);

 private:
  bool load_cascades(const std::string& dir);
  bool load_face(const Config& cfg);
  bool load_pose(const Config& cfg);
  bool face_gpu_ready_ = false;
  bool pose_ready_ = false;
  std::string face_kind_ = "yunet";
  float yolo_conf_ = 0.5f;
  int min_neighbors_ = 3;
  bool debug_mode_ = false;
  bool use_hog_ = false;
  std::string compute_device_ = "auto";
  std::map<std::string, cv::CascadeClassifier> cascades_;
  std::map<std::string, float> weights_;
  cv::HOGDescriptor hog_;
  bool hog_ready_ = false;

  // 1 秒内复用 Haar 结果缓存
  double cache_t_ = 0.0;
  std::unordered_map<std::string, int> cache_counts_;
  std::vector<Box> cache_boxes_;
  std::unordered_map<Box, float, BoxHash> cache_scores_;
};

}  // namespace pl
