// PresenceLock 2.1.28 · Native — 综合存在检测器实现：按预设装配 YOLO/人脸/姿态/HOG 通道并做 AND 融合判定
// 文件：detector.cpp（由 build_native.py / MSVC x64 编译）

#include "detector.h"
#include "face.h"
#include "pose.h"
#include "yolo.h"

namespace pl {

// 返回模型与级联分类器资源目录
std::string PersonDetector::assets_dir() {
  for (auto& base : {app_dir(), join_path(app_dir(), "resources\\backend")}) {
    auto d = join_path(base, "assets");
    if (dir_exists(d)) return d;
  }
  return join_path(app_dir(), "assets");
}

// 构造 PersonDetector：综合存在检测器：按预设装配并融合 YOLO/人脸/姿态/HOG 通道
PersonDetector::PersonDetector(const Config& cfg, bool debug_mode) {
  configure(cfg);
  debug_mode_ = debug_mode;
}

// 按配置装配启用的检测通道与阈值
bool PersonDetector::configure(const Config& cfg) {
  yolo_conf_ = (float)cfg.yolo_conf();
  min_neighbors_ = cfg.min_neighbors();
  use_hog_ = cfg.detector_enabled("BODY");
  compute_device_ = cfg.compute_device();
  channel_flags_.clear();
  if (cfg.data.contains("detectors") && cfg.data["detectors"].is_object()) {
    for (auto it = cfg.data["detectors"].begin(); it != cfg.data["detectors"].end(); ++it) {
      channel_flags_[it.key()] = it.value().is_boolean() && it.value().get<bool>();
    }
  }
  // 「仅核心」组合关闭全部人脸通道时不加载任何人脸模型/级联，最大化节省 CPU
  // 注意：enabled() 依赖 face_gpu_ready_/cascades_ 的运行态，配置阶段必须直接看 channel_flags_，
  // 否则首次 configure 时 face_on 恒为 false，人脸 ONNX 模型永远不会被加载。
  auto face_flag = [&](const std::string& k) {
    auto it = channel_flags_.find(k);
    return it == channel_flags_.end() ? true : it->second;
  };
  bool face_on = face_flag("FACE") || face_flag("PROFILE") || face_flag("UPPER");
  cascades_.clear();
  if (!face_on) FaceRuntime::instance().close();
  face_gpu_ready_ = face_on && load_face(cfg);
  if (face_gpu_ready_) {
    log_info("人脸推理后端：" + FaceRuntime::instance().backend() +
             "（" + (face_kind_ == "scrfd" ? "SCRFD" : "YuNet") + "）");
  } else if (face_on) {
    load_cascades(assets_dir());
    log_warn("ONNX 人脸模型不可用，回退 CPU Haar 级联");
  }
  pose_ready_ = load_pose(cfg);
  if (pose_ready_)
    log_info("姿态推理后端：" + PoseRuntime::instance().backend() + "（YOLOv8n-pose）");
  hog_.setSVMDetector(cv::HOGDescriptor::getDefaultPeopleDetector());
  hog_ready_ = true;
  // 核心模型与推理设备正交：模型路径按 core_model 解析，执行后端按 compute_device 绑定
  bool yolo_ok = YoloRuntime::instance().load(cfg.model_path_for(cfg.core_model()), compute_device_);
  if (!yolo_ok) log_warn("YOLO 模型加载失败: " + YoloRuntime::instance().last_error());
  return yolo_ok;
}

// 返回当前推理后端标签（DirectML / CPU）
std::string PersonDetector::backend() const {
  return YoloRuntime::instance().ready() ? YoloRuntime::instance().backend()
                                         : "OpenCV DNN · CPU";
}

// 加载人脸模型（YuNet 或 SCRFD）
bool PersonDetector::load_face(const Config& cfg) {
  if (cfg.face_model() == "scrfd") {
    auto scrfd = cfg.model_path_for("scrfd");
    if (!scrfd.empty() && file_exists(scrfd)) {
      face_kind_ = "scrfd";
      bool ok = FaceRuntime::instance().load(scrfd, compute_device_, "scrfd");
      if (!ok) log_warn("SCRFD 加载失败: " + FaceRuntime::instance().last_error());
      return ok;
    }
    log_warn("已选择 SCRFD 但未找到模型文件，回退 YuNet");
  }
  face_kind_ = "yunet";
  auto p = join_path(assets_dir(), "face_detection_yunet_2023mar.onnx");
  bool ok = FaceRuntime::instance().load(p, compute_device_, "yunet");
  if (!ok) log_warn("YuNet 加载失败: " + FaceRuntime::instance().last_error());
  return ok;
}

// 加载姿态骨架模型
bool PersonDetector::load_pose(const Config& cfg) {
  if (!cfg.detector_enabled("POSE")) { PoseRuntime::instance().close(); return false; }
  auto p = cfg.model_path_for("pose");
  if (p.empty() || !file_exists(p)) return false;
  bool ok = PoseRuntime::instance().load(p, compute_device_);
  if (!ok) log_warn("姿态模型加载失败: " + PoseRuntime::instance().last_error());
  return ok;
}

// 加载 Haar 级联分类器作为回退通道
bool PersonDetector::load_cascades(const std::string& dir) {
  static const std::pair<const char*, const char*> files[] = {
      {"FACE", "haarcascade_frontalface_default.xml"},
      {"PROFILE", "haarcascade_profileface.xml"},
      {"UPPER", "haarcascade_upperbody.xml"},
  };
  weights_ = {{"FACE", 1.0f}, {"PROFILE", 1.0f}, {"UPPER", 0.85f}, {"BODY", 1.0f}};
  cascades_.clear();
  for (auto& [key, fn] : files) {
    auto p = join_path(dir, fn);
    if (!file_exists(p)) {
      log_warn("缺少 Haar 级联文件: " + p);
      continue;
    }
    cv::CascadeClassifier clf;
    if (clf.load(p) && !clf.empty()) cascades_[key] = std::move(clf);
  }
  return !cascades_.empty();
}

// 返回当前启用的检测通道键列表
std::vector<std::string> PersonDetector::enabled_keys() const {
  std::vector<std::string> out;
  if (YoloRuntime::instance().ready()) out.push_back("YOLO");
  if (face_gpu_ready_) {
    out.push_back("FACE");
    out.push_back("PROFILE");
    out.push_back("UPPER");
  } else {
    for (auto& [k, c] : cascades_) out.push_back(k);
  }
  if (hog_ready_) out.push_back("BODY");
  if (pose_ready_) out.push_back("POSE");
  return out;
}

// 读取存在检测总开关：配置中显式关闭的通道直接停用
bool PersonDetector::enabled(const std::string& key) const {
  auto flag = channel_flags_.find(key);
  if (flag != channel_flags_.end() && !flag->second) return false;
  if (key == "YOLO") return YoloRuntime::instance().ready();
  if (key == "BODY") return use_hog_ && hog_ready_;
  if (key == "POSE") return pose_ready_;
  if (face_gpu_ready_ && (key == "FACE" || key == "PROFILE" || key == "UPPER")) return true;
  auto it = cascades_.find(key);
  return it != cascades_.end();
}

// 从 YOLO 输出中解析人体候选框
bool PersonDetector::yolo_candidates(const cv::Mat& frame_bgr, float min_conf,
                                     std::vector<float>& cand,
                                     std::vector<float>& confs) {
  return YoloRuntime::instance().infer_raw(frame_bgr, min_conf, cand, confs);
}

// 返回 Haar 级联分类器的回退检测框
std::vector<Box> PersonDetector::legacy_boxes(const cv::Mat& frame_bgr, const cv::Mat& gray,
                                              int neighbors,
                                              const std::set<std::string>& flags) {
  int w = frame_bgr.cols, h = frame_bgr.rows;
  cv::Size min_size(std::max(36, (int)(w * 0.08)), std::max(36, (int)(h * 0.08)));
  std::vector<Box> out;
  if (face_gpu_ready_) {
    std::vector<FaceBox> faces;
    // 沿用「严格度」滑块映射到人脸置信度阈值（3 -> 0.35，8 -> 0.60）
    float face_conf = std::min(0.65f, 0.20f + 0.05f * std::max(1, neighbors));
    if (FaceRuntime::instance().detect(frame_bgr, face_conf, faces)) {
      for (const auto& f : faces) {
        int x = (int)std::lround(f.x), y = (int)std::lround(f.y);
        int fw = (int)std::lround(f.w), fh = (int)std::lround(f.h);
        if (fw < 8 || fh < 8) continue;
        if (flags.count("FACE")) out.push_back({x, y, fw, fh, "FACE"});
        if (flags.count("PROFILE")) out.push_back({x, y, fw, fh, "PROFILE"});
        if (flags.count("UPPER")) {
          int ux = std::max(0, x - fw / 3);
          int uy = std::max(0, y - fh / 2);
          int ux2 = std::min(w - 1, x + fw + fw / 3);
          int uy2 = std::min(h - 1, y + fh * 3);
          if (ux2 > ux && uy2 > uy) out.push_back({ux, uy, ux2 - ux, uy2 - uy, "UPPER"});
        }
      }
    }
  } else {
    for (auto& [key, clf] : cascades_) {
      if (!flags.count(key)) continue;
      int nb = std::max(1, (int)std::lround(neighbors * weights_.at(key)));
      std::vector<cv::Rect> rects;
      clf.detectMultiScale(gray, rects, 1.1, nb, 0, min_size);
      for (auto& r : rects) out.push_back({r.x, r.y, r.width, r.height, key});
    }
  }
  if (pose_ready_ && flags.count("POSE")) {
    std::vector<YoloCandidate> pc;
    if (PoseRuntime::instance().detect(frame_bgr, yolo_conf_, pc)) {
      for (const auto& c : pc) {
        int x = (int)std::lround(c.x), y = (int)std::lround(c.y);
        int pw = (int)std::lround(c.w), ph = (int)std::lround(c.h);
        if (pw >= 8 && ph >= 8) out.push_back({x, y, pw, ph, "POSE"});
      }
    }
  }
  if (flags.count("BODY") && hog_ready_) {
    std::vector<cv::Rect> rects;
    std::vector<double> scores;
    hog_.detectMultiScale(frame_bgr, rects, scores, 0.8, cv::Size(8, 8),
                          cv::Size(8, 8), 1.05, 2);
    for (size_t i = 0; i < rects.size(); ++i) {
      auto& r = rects[i];
      double ratio = r.height / (double)std::max(1, r.width);
      if (ratio >= 1.3 && ratio <= 3.5 && r.height >= h * 0.25)
        out.push_back({r.x, r.y, r.width, r.height, "BODY"});
    }
  }
  return out;
}

// 执行一轮多通道检测并输出融合判定结果
DetectResult PersonDetector::detect(const cv::Mat& frame_bgr) {
  DetectResult res;
  for (auto& k : enabled_keys()) res.counts[k] = 0;
  bool has_yolo = YoloRuntime::instance().ready();
  std::vector<Box> yolo_boxes;
  if (has_yolo) {
    std::vector<YoloCandidate> yc;
    if (YoloRuntime::instance().infer(frame_bgr, yolo_conf_, yc)) {
      for (auto& c : yc) {
        Box b{(int)std::lround(c.x), (int)std::lround(c.y),
              (int)std::lround(c.w), (int)std::lround(c.h), "YOLO"};
        yolo_boxes.push_back(b);
        res.scores[b] = c.conf;
      }
    }
    res.counts["YOLO"] = (int)yolo_boxes.size();
  }
  std::vector<Box> boxes = yolo_boxes;
  double now = monotonic_sec();
  const std::set<std::string> legacy_keys = {"FACE", "PROFILE", "UPPER", "BODY", "POSE"};
  bool skip_legacy = false;
  if (!debug_mode_ && has_yolo) {
    if (res.counts["YOLO"] == 0) {
      skip_legacy = true;
    } else if (now - cache_t_ < 1.0) {
      bool any = false;
      for (auto& k : legacy_keys) if (cache_counts_.count(k) && cache_counts_[k] > 0) any = true;
      if (any) {
        for (auto& k : legacy_keys) {
          if (enabled(k)) res.counts[k] = cache_counts_.count(k) ? cache_counts_[k] : 0;
        }
        for (auto& b : cache_boxes_) if (enabled(b.key)) boxes.push_back(b);
        for (auto& kv : cache_scores_) if (enabled(kv.first.key)) res.scores[kv.first] = kv.second;
        skip_legacy = true;
      }
    }
  }
  if (!skip_legacy) {
    cv::Mat gray;
    if (!face_gpu_ready_) {
      cv::cvtColor(frame_bgr, gray, cv::COLOR_BGR2GRAY);
      cv::equalizeHist(gray, gray);
    }
    std::set<std::string> flags;
    for (auto& k : legacy_keys) if (enabled(k)) flags.insert(k);
    auto leg = legacy_boxes(frame_bgr, gray, min_neighbors_, flags);
    for (auto& b : leg) {
      boxes.push_back(b);
      res.scores[b] = 1.0f;
    }
    cache_t_ = now;
    cache_counts_.clear(); cache_boxes_.clear(); cache_scores_.clear();
    for (auto& k : legacy_keys) cache_counts_[k] = 0;
    for (auto& b : leg) {
      cache_counts_[b.key]++;
      cache_boxes_.push_back(b);
      cache_scores_[b] = 1.0f;
    }
    for (auto& [k, v] : cache_counts_) if (flags.count(k)) res.counts[k] = v;
  }
  // 同检测器去重
  const std::map<std::string, int> priority = {
      {"YOLO", 0}, {"FACE", 1}, {"PROFILE", 2}, {"UPPER", 3}, {"BODY", 4}, {"POSE", 5}};
  std::stable_sort(boxes.begin(), boxes.end(), [&](const Box& a, const Box& b) {
    int pa = priority.count(a.key) ? priority.at(a.key) : 9;
    int pb = priority.count(b.key) ? priority.at(b.key) : 9;
    return pa < pb;
  });
  std::vector<Box> merged;
  for (auto& b : boxes) {
    bool dup = false;
    for (auto& m : merged) {
      if (m.key != b.key) continue;
      int ix = std::max(0, std::min(b.x + b.w, m.x + m.w) - std::max(b.x, m.x));
      int iy = std::max(0, std::min(b.y + b.h, m.y + m.h) - std::max(b.y, m.y));
      if (ix * iy > 0.5 * std::min(b.w * b.h, m.w * m.h)) { dup = true; break; }
    }
    if (!dup) merged.push_back(b);
  }
  std::stable_sort(merged.begin(), merged.end(), [](const Box& a, const Box& b) {
    return a.w * a.h > b.w * b.h;
  });
  res.boxes = std::move(merged);
  return res;
}

// 按通道命中情况与 AND/OR 规则做最终有人/无人判定
JudgeResult PersonDetector::judge(const std::unordered_map<std::string, int>& counts,
                                  bool ir_enabled) const {
  JudgeResult jr;
  bool yolo_on = enabled("YOLO");
  std::vector<std::string> legacy_on;
  for (auto& k : {"FACE", "PROFILE", "UPPER", "BODY", "POSE"})
    if (enabled(k)) legacy_on.push_back(k);
  if (ir_enabled) legacy_on.push_back("IR");
  int yolo_hit = yolo_on && counts.count("YOLO") && counts.at("YOLO") > 0 ? 1 : 0;
  std::vector<std::string> legacy_hits;
  for (auto& k : legacy_on) if (counts.count(k) && counts.at(k) > 0) legacy_hits.push_back(k);
  jr.dual_ready = yolo_on && !legacy_on.empty();
  if (jr.dual_ready) {
    jr.person = yolo_hit > 0 && !legacy_hits.empty();
    if (legacy_hits.empty()) {
      std::string s;
      for (auto& k : legacy_on) { if (!s.empty()) s += "/"; s += k; }
      jr.gate = "YOLO=" + std::to_string(counts.count("YOLO") ? counts.at("YOLO") : 0) + " + " + s;
    } else {
      std::string s;
      for (auto& k : legacy_hits) {
        if (!s.empty()) s += "+";
        s += k + "=" + std::to_string(counts.count(k) ? counts.at(k) : 0);
      }
      jr.gate = "YOLO=" + std::to_string(counts.at("YOLO")) + " + " + s;
    }
  } else {
    jr.person = yolo_hit > 0 || !legacy_hits.empty();
    jr.gate = yolo_on ? "仅核心（YOLO）" : "单组模式（另一组已关闭）";
  }
  return jr;
}

// 基于红外/Hello 摄像头帧判断是否有人
bool PersonDetector::detect_ir_person(const cv::Mat& gray, int min_neighbors) {
  if (gray.empty()) return false;
  cv::Mat eq;
  cv::equalizeHist(gray, eq);
  int nb = std::max(2, std::min(6, min_neighbors));
  static const char* files[] = {
      "haarcascade_upperbody.xml",
      "haarcascade_frontalface_default.xml",
      "haarcascade_profileface.xml",
  };
  static std::vector<cv::CascadeClassifier> clfs = [] {
    std::vector<cv::CascadeClassifier> v;
    auto dir = assets_dir();
    for (auto f : files) {
      cv::CascadeClassifier c;
      if (c.load(join_path(dir, f)) && !c.empty()) v.push_back(std::move(c));
    }
    return v;
  }();
  for (auto& c : clfs) {
    std::vector<cv::Rect> rects;
    try {
      c.detectMultiScale(eq, rects, 1.1, nb, 0, cv::Size(60, 60));
      if (!rects.empty()) return true;
    } catch (...) {}
  }
  return false;
}

}  // namespace pl
