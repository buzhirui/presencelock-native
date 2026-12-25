// PresenceLock 2.1.26 · Native — 漏检留样 collector、SampleItem 与学习结果结构声明
// 文件：samples.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"
#include "detector.h"

namespace pl {

// SampleItem：单条留样记录（图片路径、时间戳、复核标签）
struct SampleItem {
  std::string path;
  std::string raw;
  json meta;
  std::string label;  // positive / negative / excluded
};

// SampleCollector：漏检留样采集器，负责按策略保存帧与复核元数据
class SampleCollector {
 public:
  // 漏检留样采集器，负责按策略保存帧与复核元数据
  explicit SampleCollector(const std::string& dir);
  std::string maybe_save(const cv::Mat& frame_bgr, const std::vector<Box>& boxes,
                         const std::unordered_map<std::string, int>& counts,
                         const std::unordered_map<Box, float, BoxHash>& scores,
                         const std::string& gate, float yolo_conf, int min_neighbors,
                         double idle_sec, double now);
  int count() const { return count_; }
  // 重置状态与累计计数
  void reset();

 private:
  std::string dir_;
  std::string jsonl_;
  double last_time_ = 0.0;
  cv::Mat last_thumb_;
  int count_ = 0;
};

std::vector<SampleItem> read_samples(const std::string& dir, double input_window);
json sample_stats(const std::string& dir, double input_window);
json load_reviews(const std::string& dir);
bool save_reviews(const std::string& dir, const json& reviews);
bool set_review_label(const std::string& dir, const std::string& raw, const std::string& label);
int clear_samples(const std::string& dir, SampleCollector* collector);

// LearnResult：样本回放学习结果（命中率与参数建议）
struct LearnResult {
  bool ok = false;
  std::string reason;
  int total = 0, positive = 0, negative = 0;
  double current_yolo_conf = 0.5, current_recall = 0.0;
  int current_min_neighbors = 3, current_fp = 0;
  double best_yolo_conf = 0.5, best_recall = 0.0;
  int best_min_neighbors = 3, best_fp = 0;
};

LearnResult learn_from_samples(const Config& cfg, PersonDetector& det,
                               std::function<void(int, int)> progress,
                               std::function<bool()> cancel);

}  // namespace pl
