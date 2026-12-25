// PresenceLock 2.1.24 · Native — 漏检留样实现：按帧保存样本、复核标注读写、样本清理与回放学习
// 文件：samples.cpp（由 build_native.py / MSVC x64 编译）

#include "samples.h"

namespace pl {

namespace {
const char* REVIEWS_FILE = "reviews.json";

// 序列化为单行 JSONL，非法 UTF-8 以替换字符处理避免整行写入失败
std::string json_line(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }
}  // namespace

// 构造 SampleCollector：漏检留样采集器，负责按策略保存帧与复核元数据
SampleCollector::SampleCollector(const std::string& dir) : dir_(dir) {
  std::error_code ec;
  fs::create_directories(fs::u8path(dir_), ec);
  jsonl_ = join_path(dir_, "samples.jsonl");
  // 以已有留样数量初始化计数
  auto items = read_samples(dir_, 9999.0);
  count_ = (int)items.size();
}

// 重置状态与累计计数
void SampleCollector::reset() {
  last_time_ = 0.0;
  last_thumb_.release();
  count_ = 0;
}

// 按留样策略判断是否保存当前帧
std::string SampleCollector::maybe_save(
    const cv::Mat& frame_bgr, const std::vector<Box>& boxes,
    const std::unordered_map<std::string, int>& counts,
    const std::unordered_map<Box, float, BoxHash>& scores,
    const std::string& gate, float yolo_conf, int min_neighbors,
    double idle_sec, double now) {
  if (now - last_time_ < 3.0) return {};
  cv::Mat thumb;
  cv::resize(frame_bgr, thumb, cv::Size(160, 120));
  if (!last_thumb_.empty()) {
    cv::Mat diff;
    cv::absdiff(thumb, last_thumb_, diff);
    if (cv::mean(diff)[0] < 6.0) return {};
  }
  last_time_ = now;
  last_thumb_ = thumb;
  ++count_;
  std::string stamp = stamp_str();
  std::string raw = stamp + ".jpg";
  std::string raw_path = join_path(dir_, raw);
  std::vector<int> params{cv::IMWRITE_JPEG_QUALITY, 90};
  if (!cv::imwrite(raw_path, frame_bgr, params)) {
    log_warn("留样写入失败（目标磁盘可能不可用）: " + raw_path);
    return {};
  }
  cv::Mat vis = frame_bgr.clone();
  for (auto& b : boxes) {
    cv::Scalar c(0, 255, 0);
    if (b.key == "YOLO") c = cv::Scalar(113, 204, 46);
    else if (b.key == "FACE") c = cv::Scalar(52, 152, 219);
    else if (b.key == "PROFILE") c = cv::Scalar(241, 196, 15);
    else if (b.key == "UPPER") c = cv::Scalar(15, 196, 241);
    else if (b.key == "BODY") c = cv::Scalar(160, 71, 211);
    cv::rectangle(vis, cv::Point(b.x, b.y), cv::Point(b.x + b.w, b.y + b.h), c, 2);
    cv::putText(vis, b.key, cv::Point(b.x + 2, std::max(14, b.y - 3)),
                cv::FONT_HERSHEY_SIMPLEX, 0.45, c, 1, cv::LINE_AA);
  }
  std::vector<int> params2{cv::IMWRITE_JPEG_QUALITY, 88};
  cv::imwrite(join_path(dir_, stamp + "_annot.jpg"), vis, params2);
  json meta = {
      {"time", local_time_str()},
      {"raw", raw},
      {"annotated", stamp + "_annot.jpg"},
      {"gate", gate},
      {"counts", counts},
      {"yolo_conf", yolo_conf},
      {"min_neighbors", min_neighbors},
      {"last_input_sec", std::round(idle_sec * 100.0) / 100.0},
  };
  std::ofstream f(fs::u8path(jsonl_), std::ios::app);
  if (f) f << json_line(meta) << "\n";
  return raw_path;
}

// 读取复核标注 reviews.json（文件名 -> positive/negative/excluded），不存在时返回空对象
json load_reviews(const std::string& dir) {
  auto p = join_path(dir, REVIEWS_FILE);
  if (!file_exists(p)) return json::object();
  try {
    std::ifstream f(fs::u8path(p));
    json j; f >> j;
    if (j.is_object()) return j;
  } catch (...) {}
  return json::object();
}

// 原子写入复核标注：先写 .tmp 再替换，避免中断导致 reviews.json 损坏
bool save_reviews(const std::string& dir, const json& reviews) {
  try {
    auto p = join_path(dir, REVIEWS_FILE);
    auto tmp = p + ".tmp";
    { std::ofstream f(fs::u8path(tmp)); f << reviews.dump(2); }
    std::error_code ec;
    fs::rename(fs::u8path(tmp), fs::u8path(p), ec);
    if (ec) { fs::remove(fs::u8path(p), ec); fs::rename(fs::u8path(tmp), fs::u8path(p), ec); }
    return true;
  } catch (...) { return false; }
}

// 写入单张留样的复核标签；仅接受 positive/negative/excluded
bool set_review_label(const std::string& dir, const std::string& raw, const std::string& label) {
  if (label != "positive" && label != "negative" && label != "excluded") return false;
  auto rev = load_reviews(dir);
  rev[basename_of(raw)] = label;
  return save_reviews(dir, rev);
}

// 读取 samples.jsonl 并合并 reviews.json 标注；未复核样本按输入空闲窗口推断正/负
std::vector<SampleItem> read_samples(const std::string& dir, double input_window) {
  std::vector<SampleItem> out;
  auto jsonl = join_path(dir, "samples.jsonl");
  if (!file_exists(jsonl)) return out;
  auto reviews = load_reviews(dir);
  std::ifstream f(fs::u8path(jsonl));
  std::string line;
  while (std::getline(f, line)) {
    if (trim(line).empty()) continue;
    try {
      json meta = json::parse(line);
      if (!meta.contains("raw") || !meta["raw"].is_string()) continue;
      std::string raw = meta["raw"].get<std::string>();
      std::string path = join_path(dir, raw);
      if (!file_exists(path)) continue;
      std::string label;
      if (reviews.contains(raw) && reviews[raw].is_string())
        label = reviews[raw].get<std::string>();
      if (label != "positive" && label != "negative" && label != "excluded") {
        double idle = meta.contains("last_input_sec") ? meta["last_input_sec"].get<double>() : 9999.0;
        label = idle <= input_window ? "positive" : "negative";
      }
      out.push_back({path, raw, meta, label});
    } catch (...) {}
  }
  return out;
}

// 统计各标签留样数量与最后留样时间，供界面与引导页展示
json sample_stats(const std::string& dir, double input_window) {
  auto items = read_samples(dir, input_window);
  int pos = 0, neg = 0, exc = 0;
  for (auto& it : items) {
    if (it.label == "positive") ++pos;
    else if (it.label == "negative") ++neg;
    else ++exc;
  }
  return {{"total", (int)items.size()}, {"positive", pos}, {"negative", neg},
          {"excluded", exc}, {"last_time", items.empty() ? "" : items.back().meta.value("time", "")}};
}

// 清空留样：仅删除 jpg 与元数据文件，保留日志与配置，并重置采集器计数
int clear_samples(const std::string& dir, SampleCollector* collector) {
  static const std::set<std::string> meta_files = {
      "samples.jsonl", "reviews.json", "samples.jsonl.tmp", "reviews.json.tmp"};
  int removed = 0;
  std::error_code ec;
  if (dir_exists(dir)) {
    for (auto& e : fs::directory_iterator(fs::u8path(dir), ec)) {
      if (!e.is_regular_file(ec)) continue;
      std::string name = e.path().filename().string();
      std::string low = to_lower(name);
      bool jpg = low.size() > 4 && (low.substr(low.size() - 4) == ".jpg" ||
                                    low.substr(low.size() - 5) == ".jpeg");
      if (jpg || meta_files.count(low)) {
        fs::remove(e.path(), ec);
        if (!ec) ++removed;
      }
    }
  }
  if (collector) collector->reset();
  return removed;
}

LearnResult learn_from_samples(const Config& cfg, PersonDetector& det,
                               std::function<void(int, int)> progress,
                               std::function<bool()> cancel) {
  LearnResult res;
  double iw = cfg.sample_truth_window();
  auto items = read_samples(cfg.sample_dir, iw);
  std::vector<SampleItem> usable;
  for (auto& it : items)
    if (it.label == "positive" || it.label == "negative") usable.push_back(it);
  res.total = (int)items.size();
  if (usable.empty()) {
    res.reason = "没有可用于学习的留样（positive/negative）";
    return res;
  }
  const std::vector<double> conf_candidates = {0.20, 0.25, 0.30, 0.35, 0.40, 0.45, 0.50, 0.55, 0.60};
  const std::vector<int> nb_candidates = {1, 2, 3, 4};
  double cur_conf = cfg.yolo_conf();
  int cur_nb = cfg.min_neighbors();
  std::set<double> conf_set(conf_candidates.begin(), conf_candidates.end());
  conf_set.insert(std::round(cur_conf * 100.0) / 100.0);
  std::set<int> nb_set(nb_candidates.begin(), nb_candidates.end());
  nb_set.insert(cur_nb);
  std::vector<double> conf_grid(conf_set.begin(), conf_set.end());
  std::vector<int> nb_grid(nb_set.begin(), nb_set.end());
  std::vector<std::pair<double, int>> combos;
  for (double c : conf_grid) for (int n : nb_grid) combos.emplace_back(c, n);

  std::map<std::pair<double, int>, std::pair<int, int>> hits;  // {pos, neg}
  for (auto& c : combos) hits[c] = {0, 0};

  std::set<std::string> legacy_flags;
  for (auto& k : {"FACE", "PROFILE", "UPPER", "BODY"})
    if (det.enabled(k)) legacy_flags.insert(k);
  bool yolo_on = det.enabled("YOLO");

  for (size_t idx = 0; idx < usable.size(); ++idx) {
    if (cancel && cancel()) { res.reason = "已取消学习"; return res; }
    cv::Mat frame = cv::imread(usable[idx].path);
    if (frame.empty()) continue;
    if (frame.cols != 640 || frame.rows != 480) cv::resize(frame, frame, cv::Size(640, 480));
    cv::Mat gray;
    cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
    cv::equalizeHist(gray, gray);
    std::vector<float> cand, confs;
    if (yolo_on) det.yolo_candidates(frame, 0.15f, cand, confs);
    std::map<int, std::vector<Box>> leg_by_nb;
    for (int nb : nb_grid) leg_by_nb[nb] = det.legacy_boxes(frame, gray, nb, legacy_flags);

    for (auto& [yc, nb] : combos) {
      std::unordered_map<std::string, int> counts;
      for (auto& k : legacy_flags) counts[k] = 0;
      counts["YOLO"] = 0;
      if (yolo_on && !confs.empty()) {
        std::vector<cv::Rect> boxes;
        std::vector<float> kept_conf;
        for (size_t i = 0; i < confs.size(); ++i) {
          if (confs[i] < yc) continue;
          boxes.emplace_back((int)std::lround(cand[i * 4]), (int)std::lround(cand[i * 4 + 1]),
                             (int)std::lround(cand[i * 4 + 2]), (int)std::lround(cand[i * 4 + 3]));
          kept_conf.push_back(confs[i]);
        }
        if (!boxes.empty()) {
          std::vector<int> ids;
          cv::dnn::NMSBoxes(boxes, kept_conf, (float)yc, 0.45f, ids);
          counts["YOLO"] = (int)ids.size();
        }
      }
      for (auto& b : leg_by_nb[nb]) counts[b.key]++;
      auto jr = det.judge(counts, false);
      if (jr.person) {
        if (usable[idx].label == "positive") hits[{yc, nb}].first++;
        else hits[{yc, nb}].second++;
      }
    }
    if (progress) progress((int)idx + 1, (int)usable.size());
  }
  int pos = 0, neg = 0;
  for (auto& it : usable) {
    if (it.label == "positive") ++pos; else ++neg;
  }
  auto score = [&](const std::pair<double, int>& c) {
    auto [hp, hn] = hits[c];
    double recall = hp / (double)std::max(1, pos);
    double fp_rate = neg ? hn / (double)neg : 0.0;
    double conservative = neg ? 0.0 : 0.02 * std::max(0.0, (cur_conf - c.first) / 0.05);
    double change = std::abs(c.first - cur_conf) * 0.01 + std::abs(c.second - cur_nb) * 0.002;
    return recall - 0.6 * fp_rate - conservative - change;
  };
  auto best = *std::max_element(combos.begin(), combos.end(), [&](auto& a, auto& b) {
    return score(a) < score(b);
  });
  res.ok = true;
  res.positive = pos;
  res.negative = neg;
  res.current_yolo_conf = std::round(cur_conf * 100.0) / 100.0;
  res.current_min_neighbors = cur_nb;
  res.current_recall = hits[{std::round(cur_conf * 100.0) / 100.0, cur_nb}].first / (double)std::max(1, pos);
  res.current_fp = hits[{std::round(cur_conf * 100.0) / 100.0, cur_nb}].second;
  res.best_yolo_conf = best.first;
  res.best_min_neighbors = best.second;
  res.best_recall = hits[best].first / (double)std::max(1, pos);
  res.best_fp = hits[best].second;
  return res;
}

}  // namespace pl
