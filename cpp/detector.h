// PresenceLock 2.1.26 · Native — 综合存在检测器 PersonDetector 与判定结果结构声明
// 文件：detector.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"

namespace pl {

// DetectResult：单轮多通道检测结果（各通道命中框与置信度）
struct DetectResult {
  std::vector<Box> boxes;
  std::unordered_map<std::string, int> counts;
  std::unordered_map<Box, float, BoxHash> scores;
};

// JudgeResult：存在判定结果（有人/无人、命中通道与稳定标记）
struct JudgeResult {
  bool person = false;
  bool dual_ready = false;
  std::string gate;
};

// PersonDetector：综合存在检测器：按预设装配并融合 YOLO/人脸/姿态/HOG 通道
class PersonDetector {
 public:
  PersonDetector(const Config& cfg, bool debug_mode);
  // 按配置装配启用的检测通道与阈值
  bool configure(const Config& cfg);
  void set_debug(bool on) { debug_mode_ = on; }
  void set_yolo_conf(float c) { yolo_conf_ = c; }
  void set_min_neighbors(int n) { min_neighbors_ = n; }
  // 返回当前推理后端标签（DirectML / CPU）
  std::string backend() const;
  // 返回当前启用的检测通道键列表
  std::vector<std::string> enabled_keys() const;
  // 读取存在检测总开关
  bool enabled(const std::string& key) const;
  // 执行一轮多通道检测并输出融合判定结果
  DetectResult detect(const cv::Mat& frame_bgr);
  JudgeResult judge(const std::unordered_map<std::string, int>& counts,
                    bool ir_enabled = false) const;

  // 留样学习用的低阈值候选计算
  bool yolo_candidates(const cv::Mat& frame_bgr, float min_conf,
                       std::vector<float>& cand, std::vector<float>& confs);
  std::vector<Box> legacy_boxes(const cv::Mat& frame_bgr, const cv::Mat& gray,
                                int neighbors, const std::set<std::string>& flags);

  // 返回模型与级联分类器资源目录
  static std::string assets_dir();
  // 基于红外/Hello 摄像头帧判断是否有人
  static bool detect_ir_person(const cv::Mat& gray, int min_neighbors);

 private:
  // 加载 Haar 级联分类器作为回退通道
  bool load_cascades(const std::string& dir);
  // 加载人脸模型（YuNet 或 SCRFD）
  bool load_face(const Config& cfg);
  // 加载姿态骨架模型
  bool load_pose(const Config& cfg);
  // 各检测通道的启用开关（来自 detectors 配置，支持「仅核心」关闭人脸/姿态辅助）
  std::map<std::string, bool> channel_flags_;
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
