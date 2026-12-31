// PresenceLock 2.1.29 · Native — 主应用实现：监控主循环、锁屏判定与倒计时、摄像头/游戏模式/更新调度、配置补丁与状态推送
// 文件：app.cpp（由 build_native.py / MSVC x64 编译）

#include "app.h"
#include "ui.h"
#include "face.h"
#include "gpu.h"
#include "models.h"
#include "pose.h"
#include "yolo.h"

#include <unordered_set>

namespace pl {

namespace {
constexpr int WM_APP_STATE = WM_APP + 1;
std::string device_label(const std::string& dev) {
  if (dev == "dgpu") return "独显（高性能）";
  if (dev == "igpu") return "集显（省电）";
  if (dev == "cpu") return "CPU";
  return "自动";
}
// 把模型规格序列化为前端引导页所需字段
json spec_json(const ModelSpec& s) {
  return {{"key", s.key}, {"file", s.file}, {"size", s.size},
          {"version", s.version}, {"title", s.title}, {"desc", s.desc},
          {"category", s.category}, {"visible", s.visible}};
}
// 从前端传来的模型键数组提取有效键
std::vector<std::string> keys_from_json(const json& arr) {
  std::vector<std::string> out;
  if (!arr.is_array()) return out;
  for (const auto& v : arr) {
    if (v.is_string() && find_model_spec(v.get<std::string>())) {
      out.push_back(v.get<std::string>());
    }
  }
  return out;
}
// 从 "2.1.29 · Native" 中取出纯版本号
std::string version_core(const std::string& v) {
  size_t p = v.find_first_not_of("vV");
  if (p == std::string::npos) return "";
  size_t e = v.find_first_of(" ·-", p);
  return v.substr(p, e == std::string::npos ? std::string::npos : e - p);
}
// 判断本机是否具备独立显卡（与 select_gpu 共用同一份 DXGI 枚举与分类规则）
bool has_discrete_gpu() {
  for (const auto& a : list_gpu_adapters()) {
    if (a.discrete) return true;
  }
  return false;
}
// 按固定顺序规整模型键集合（按模型规格，与推理设备无关）
std::vector<std::string> order_model_keys(const std::vector<std::string>& keys) {
  std::vector<std::string> ordered;
  for (const char* k : {"yolov8s", "yolov8n", "scrfd", "pose"}) {
    if (std::find(keys.begin(), keys.end(), k) != keys.end()) ordered.push_back(k);
  }
  return ordered;
}
// 是否为核心人体模型键
bool is_core_key(const std::string& k) { return k == "yolov8s" || k == "yolov8n"; }
// 是否包含核心人体模型
bool has_core_model(const std::vector<std::string>& keys) {
  return std::any_of(keys.begin(), keys.end(),
                     [](const std::string& k) { return is_core_key(k); });
}
// 写入程序适配的模型路径与版本绑定；路径按模型规格键存储，不再按设备键存储
void write_model_bindings(Config& cfg, const std::vector<std::string>& ordered) {
  cfg.data["model_paths"] = json::object();
  cfg.data["model_versions"] = json::object();
  for (const auto& k : ordered) {
    const ModelSpec* s = find_model_spec(k);
    if (!s) continue;
    cfg.data["model_paths"][k] = std::string("models/") + s->file;
    cfg.data["model_versions"][k] = s->version;
  }
}
// 按人脸与姿态通道推导检测组合预设；既无 SCRFD 也无姿态时对应「仅核心」轻量组合
std::string preset_from_selection(bool scrfd, bool pose) {
  return scrfd && pose ? "high_recall"
       : scrfd ? "face_enhanced"
       : pose ? "pose_guard" : "core_only";
}
// 过滤未知模型键并去重；不自动补核心模型，核心必须由用户明确选择；
// 模型可用性只由清单决定，硬件门禁仅作用于推理设备，不隐藏 yolov8s
std::vector<std::string> filter_supported_keys(const std::vector<std::string>& keys) {
  std::vector<std::string> out;
  for (const auto& k : keys) {
    if (!find_model_spec(k)) continue;
    if (std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
  }
  return order_model_keys(out);
}
}  // namespace

// 构造 App：主应用类：统筹监控、配置、更新与前端桥接
App::App() {
  cfg_ = Config::load();
  Logger::instance().init(cfg_.sample_dir);
}
// 释放 App 持有的资源
App::~App() {
  stop_ = true;
  release_cameras();  // 让出摄像头与红外设备，避免锁屏后仍被占用
  if (dimmer_) dimmer_->restore();
}

// 启动应用：初始化 UI、托盘与监控线程，进入 Win32 消息循环
int App::run(bool tray_only, bool startup_delay) {
  startup_delay_ = startup_delay || tray_only;
  enabled_ = cfg_.enabled();
  inspect_ = cfg_.inspect();
  debug_ = false;
  collector_ = std::make_unique<SampleCollector>(cfg_.sample_dir);
  dimmer_ = std::make_unique<ScreenDimmer>(cfg_.dim_seconds());

  sync_efficiency_mode();       // 非调试模式启动即进入 Windows 效率模式
  normalize_hardware_config();  // 无独显设备剔除 dgpu 绑定与设备选择，保留用户规则与留样
  log_info("阶段：创建原生界面");
  ui_ = std::make_unique<Ui>(this);
  ui_->create(GetModuleHandleW(nullptr), tray_only ? SW_HIDE : SW_SHOW);
  hwnd_ = ui_->hwnd();
  log_info("阶段：首次推送状态");
  post_state(state_snapshot());

  // 首次安装：进入应用内引导，扫描本机信息、推荐模型并由用户选择下载
  // 更新后：比对版本说明与程序适配模型清单，单步展示新功能与变化
  bool first_run = !cfg_.data.value("onboarding_done", false);
  if (first_run) {
    log_info("阶段：首次运行引导");
    start_onboarding();
  } else {
    sync_model_catalog();  // 程序适配版本升级时更新绑定路径，由 ensure_models 自动替换
    startup_thread_ = std::thread([this] { start_detection(); });
    std::string cur = version_core(app_version_);
    std::string seen = cfg_.data.value("last_seen_version", std::string(""));
    std::string cat = cfg_.data.value("model_catalog_version", std::string(""));
    if (seen.empty() || compare_version(cur, seen) > 0 || cat != model_catalog_version()) {
      start_update_notice();
    }
  }
  if (cfg_.auto_update()) {
    std::thread([this] {
      std::this_thread::sleep_for(std::chrono::seconds(6));
      if (!stop_.load()) check_update(false);
    }).detach();
  }
  ui_->run_message_loop();
  stop_ = true;
  if (startup_thread_.joinable()) startup_thread_.join();
  release_cameras();
  if (dimmer_) dimmer_->restore();
  return 0;
}

// 比较两个 x.y.z 版本号，a>b 返回正数，a<b 返回负数，相等返回 0
int App::compare_version(const std::string& a, const std::string& b) {
  auto parts = [](const std::string& v) {
    std::vector<int> out;
    std::string cur;
    for (char ch : v) {
      if (ch >= '0' && ch <= '9') cur.push_back(ch);
      else if (!cur.empty()) { out.push_back(std::atoi(cur.c_str())); cur.clear(); }
    }
    if (!cur.empty()) out.push_back(std::atoi(cur.c_str()));
    while (out.size() < 3) out.push_back(0);
    return out;
  };
  auto pa = parts(a), pb = parts(b);
  for (size_t i = 0; i < 3; ++i) {
    if (pa[i] != pb[i]) return pa[i] > pb[i] ? 1 : -1;
  }
  return 0;
}

// 读取随程序打包的版本变更说明
json App::read_changelog() const {
  std::string path = join_path(app_dir(), "resources\\ui\\changelog.json");
  std::ifstream f(fs::u8path(path), std::ios::binary);
  if (!f) return json::object();
  std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  json j = json::parse(text, nullptr, false);
  return j.is_discarded() ? json::object() : j;
}

// 将程序适配的模型清单写入配置（路径与版本），不覆盖用户已选模型集合与预设
void App::sync_model_catalog() {
  std::lock_guard<std::mutex> lk(cfg_mu_);
  json paths = cfg_.data.value("model_paths", json::object());
  json versions = cfg_.data.value("model_versions", json::object());
  if (!paths.is_object()) paths = json::object();
  if (!versions.is_object()) versions = json::object();
  for (const auto& key : cfg_.installed_models()) {
    const ModelSpec* spec = find_model_spec(key);
    if (!spec) continue;
    paths[key] = std::string("models/") + spec->file;
    versions[key] = spec->version;
  }
  std::string cat = model_catalog_version();
  if (paths != cfg_.data.value("model_paths", json::object()) ||
      versions != cfg_.data.value("model_versions", json::object()) ||
      cat != cfg_.data.value("model_catalog_version", std::string(""))) {
    cfg_.data["model_paths"] = paths;
    cfg_.data["model_versions"] = versions;
    cfg_.data["model_catalog_version"] = cat;
    cfg_.save();
  }
}

// 读取当前版本变更说明中声明的全新模型键；未声明则表示本版无新增模型
std::vector<std::string> App::new_model_keys() const {
  json all = read_changelog();
  std::string cur = version_core(app_version_);
  std::vector<std::string> out;
  if (!all.is_object() || !all.contains("versions") || !all["versions"].is_array()) return out;
  for (const auto& e : all["versions"]) {
    if (e.value("version", "") != cur) continue;
    if (e.contains("new_models") && e["new_models"].is_array()) {
      for (const auto& v : e["new_models"]) {
        if (!v.is_string()) continue;
        std::string key = v.get<std::string>();
        const ModelSpec* s = find_model_spec(key);
        if (s && s->visible && std::find(out.begin(), out.end(), key) == out.end())
          out.push_back(key);
      }
    }
    break;
  }
  return out;
}

// 推送单条模型下载进度
void App::push_setup_progress(const std::string& key, int done, int total, bool ok) {
  if (ui_) {
    ui_->push_setup({{"type", "setup_progress"}, {"key", key},
                     {"done", done}, {"total", total}, {"ok", ok}});
  }
}

// 后台下载指定模型并推送进度，完成后回调
void App::download_and_start(const std::vector<std::string>& keys,
                             std::function<void()> on_complete) {
  std::thread([this, keys, on_complete] {
    Config snapshot;
    { std::lock_guard<std::mutex> lk(cfg_mu_); snapshot = cfg_; }
    int done = 0, total = static_cast<int>(keys.size());
    bool ok = download_models(snapshot, keys, snapshot.update_proxy(),
        [&](const std::string& key, bool one_ok) {
          push_setup_progress(key, ++done, total, one_ok);
        },
        [this] { return stop_.load(); });
    if (stop_.load()) return;
    log_info("引导模型下载结束：" + std::string(ok ? "全部成功" : "存在失败，可稍后重试"));
    if (on_complete) on_complete();
  }).detach();
}

// 后台线程：检查模型、加载检测器、初始化摄像头并启动监控循环
void App::start_detection() {
  Config snapshot;
  { std::lock_guard<std::mutex> lk(cfg_mu_); snapshot = cfg_; }
  log_info("阶段：检查检测模型");
  ensure_models(snapshot, snapshot.update_proxy(), [this] { return stop_.load(); });
  if (stop_.load()) return;
  // 先做统一 GPU 决策再建检测器；不写 Windows GPU 偏好注册表，绑定由 bind_dml() 显式完成
  GpuSelection gpu_sel = select_gpu(snapshot.compute_device());
  log_info("阶段：加载检测器（" + gpu_sel.label + "）");
  build_detector();
  log_info("阶段：初始化摄像头");
  init_camera();
  log_info("阶段：摄像头完成");
  std::string backend, device;
  {
    std::lock_guard<std::mutex> dlk(detector_mu_);
    backend = detector_ ? detector_->backend() : "不可用";
  }
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    device = cfg_.compute_device();
  }
  const ModelSpec* core = find_model_spec(cfg_.core_model());
  log_info("YOLO 推理后端：" + backend + "（设备=" + device +
           "，核心模型=" + (core ? core->file : cfg_.core_model()) + "）");
  log_info("人脸推理后端：" + FaceRuntime::instance().backend() +
           "（" + (FaceRuntime::instance().kind() == "scrfd" ? "SCRFD" : "YuNet") + "）");
  if (PoseRuntime::instance().ready())
    log_info("姿态推理后端：" + PoseRuntime::instance().backend() + "（YOLOv8n-pose）");
  sync_efficiency_mode();
  log_info("PresenceLock 后端已启动（日志写入样本目录）");
  post_state(state_snapshot());
  log_info("阶段：启动监控线程");
  monitor_loop();
}

// 硬件门禁：仅收敛物理设备上不可用的推理设备，不改动用户已选模型与核心模型
void App::normalize_hardware_config() {
  std::lock_guard<std::mutex> lk(cfg_mu_);
  std::string dev = cfg_.compute_device();
  if (device_available(dev)) return;
  std::string next = device_available("igpu") ? "igpu" : "cpu";
  cfg_.data["compute_device"] = next;
  cfg_.data["gpu_pref"] = pref_from_device(next);
  cfg_.save();
  log_info("本机未检测到请求推理设备，已收敛为 " + device_label(next) +
           "（用户已选模型保持不变）");
}

// 首次运行引导：扫描 GPU/摄像头并推送全部模型清单与推荐方案（推荐受硬件影响，选择不受限）
void App::start_onboarding() {
  json gpus = json::array();
  bool has_dgpu = has_discrete_gpu();
  for (const auto& a : list_gpu_adapters()) {
    gpus.push_back({ {"name", a.name}, {"discrete", a.discrete} });
  }
  json cameras = json::array();
  devices_ = list_camera_devices();  // 引导阶段即回填设备列表，避免完成后短暂显示「未枚举到摄像头」
  for (const auto& c : devices_) {
    cameras.push_back({{"index", c.first}, {"name", c.second}});
  }
  auto rec = recommend_model_keys(has_dgpu);
  std::unordered_set<std::string> rec_set(rec.begin(), rec.end());
  json models = json::array();
  for (const auto& s : model_specs()) {
    if (!s.visible) continue;
    json j = spec_json(s);
    j["recommended"] = rec_set.count(s.key) > 0;
    models.push_back(j);
  }
  if (ui_) {
    ui_->push_setup({{"type", "onboarding"},
                     {"gpus", gpus}, {"cameras", cameras},
                     {"models", models}, {"has_dgpu", has_dgpu},
                     {"recommended", recommend_model_keys(has_dgpu)},
                     {"catalog_version", model_catalog_version()},
                     {"version", version_core(app_version_)}});
  }
}

// 完成首次运行引导：保存所选模型、下载并启动检测
void App::finish_onboarding(const json& selected) {
  auto ordered = filter_supported_keys(keys_from_json(selected));
  if (!has_core_model(ordered)) {
    log_warn("首次引导：至少需要启用一个核心人体模型，已忽略本次保存");
    return;
  }
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cfg_.data["installed_models"] = ordered;
    write_model_bindings(cfg_, ordered);
    // 初始化当前核心：优先当前设备记忆的核心，其次硬件推荐，最后取首个已启用核心；
    // 之后可在控制台随时切换并分别记忆到各推理设备
    auto enabled = [&](const std::string& k) {
      return std::find(ordered.begin(), ordered.end(), k) != ordered.end();
    };
    std::string dev = cfg_.compute_device();
    std::string picked;
    if ((dev == "dgpu" || dev == "igpu" || dev == "cpu") &&
        cfg_.data.contains("device_core_models") && cfg_.data["device_core_models"].is_object() &&
        cfg_.data["device_core_models"].contains(dev) &&
        cfg_.data["device_core_models"][dev].is_string()) {
      std::string m = to_lower(cfg_.data["device_core_models"][dev].get<std::string>());
      if (is_core_key(m) && enabled(m)) picked = m;
    }
    if (picked.empty()) {
      auto rec = recommend_model_keys(has_discrete_gpu());
      for (const auto& k : rec) {
        if (is_core_key(k) && enabled(k)) { picked = k; break; }
      }
    }
    if (picked.empty()) {
      for (const auto& k : ordered) {
        if (is_core_key(k)) { picked = k; break; }
      }
    }
    cfg_.data["core_model"] = picked;
    if ((dev == "dgpu" || dev == "igpu" || dev == "cpu") &&
        cfg_.data.contains("device_core_models") && cfg_.data["device_core_models"].is_object()) {
      cfg_.data["device_core_models"][dev] = picked;
    }
    cfg_.data["gpu_pref"] = pref_from_device(cfg_.compute_device());
    bool scrfd = std::find(ordered.begin(), ordered.end(), "scrfd") != ordered.end();
    bool pose = std::find(ordered.begin(), ordered.end(), "pose") != ordered.end();
    bool face = scrfd || pose;  // 仅核心组合不启用人脸/姿态辅助通道
    cfg_.data["face_model"] = scrfd ? "scrfd" : "yunet";
    cfg_.data["use_ir"] = false;
    cfg_.data["detectors"]["FACE"] = face;
    cfg_.data["detectors"]["PROFILE"] = face;
    cfg_.data["detectors"]["UPPER"] = face;
    cfg_.data["detectors"]["POSE"] = pose;
    cfg_.data["model_preset"] = preset_from_selection(scrfd, pose);
    cfg_.data["model_catalog_version"] = model_catalog_version();
    cfg_.data["onboarding_done"] = true;
    cfg_.data["last_seen_version"] = version_core(app_version_);
    cfg_.save();
  }
  devices_ = list_camera_devices();
  post_state(state_snapshot());
  if (ui_) ui_->push_setup({{"type", "setup_done"}, {"step", "onboarding"}});
  download_and_start(ordered, [this] {
    startup_thread_ = std::thread([this] { start_detection(); });
  });
}

// 更新后单步提示：展示从上次版本到当前版本的新功能与功能变化
void App::start_update_notice() {
  std::string seen = cfg_.data.value("last_seen_version", std::string(""));
  std::string cur = version_core(app_version_);
  json entries = json::array();
  json all = read_changelog();
  if (all.is_object() && all.contains("versions") && all["versions"].is_array()) {
    for (const auto& e : all["versions"]) {
      std::string v = e.value("version", "");
      if (seen.empty() || compare_version(v, seen) > 0) entries.push_back(e);
      if (compare_version(v, cur) >= 0) break;
    }
  }
  if (entries.empty()) {
    entries.push_back({{"version", cur},
                       {"highlights", json::array({"本次更新修复了若干问题并优化了使用体验"})},
                       {"changes", json::array()}});
  }
  std::unordered_set<std::string> have;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    auto installed = cfg_.installed_models();
    have.insert(installed.begin(), installed.end());
  }
  json new_names = json::array();
  for (const auto& key : new_model_keys()) {
    const ModelSpec* s = find_model_spec(key);
    if (s && !have.count(key)) new_names.push_back(s->title);
  }
  last_whats_new_ = {{"type", "whats_new"}, {"from", seen}, {"to", cur},
                     {"entries", entries}, {"new_models", new_names}};
  if (ui_) {
    ui_->push_setup(last_whats_new_);
  }
}

// 从「关于」页重新查看最近一次版本说明
void App::show_whats_new() {
  if (last_whats_new_.empty()) {
    std::string cur = version_core(app_version_);
    json entries = json::array();
    json all = read_changelog();
    if (all.is_object() && all.contains("versions") && all["versions"].is_array()) {
      for (const auto& e : all["versions"]) {
        entries.push_back(e);
        if (compare_version(e.value("version", ""), cur) >= 0) break;
      }
    }
    last_whats_new_ = {{"type", "whats_new"}, {"from", ""}, {"to", cur},
                       {"entries", entries}};
  }
  if (ui_) ui_->push_setup(last_whats_new_);
}

// 用户确认新功能说明：记录已读版本并结束提示（新模型在「模型管理」中查看与选择）
void App::ack_whats_new() {
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cfg_.data["last_seen_version"] = version_core(app_version_);
    cfg_.data["model_catalog_version"] = model_catalog_version();
    cfg_.save();
  }
  if (ui_) ui_->push_setup({{"type", "setup_done"}, {"step", "whats_new"}});
}

// 模型管理：返回本机可选模型规格与当前选择/下载状态（无独显不展示 YOLOv8s）
json App::model_manager_data() const {
  std::vector<std::string> installed;
  std::unordered_set<std::string> have;
  std::string device;
  std::lock_guard<std::mutex> lk(cfg_mu_);
  installed = cfg_.installed_models();
  have.insert(installed.begin(), installed.end());
  device = cfg_.compute_device();
  bool has_dgpu = has_discrete_gpu();
  auto rec = recommend_model_keys(has_dgpu);
  std::unordered_set<std::string> rec_set(rec.begin(), rec.end());
  std::unordered_set<std::string> new_set;
  json new_names = json::array();
  for (const auto& key : new_model_keys()) {
    if (have.count(key)) continue;
    new_set.insert(key);
    const ModelSpec* s = find_model_spec(key);
    if (s) new_names.push_back(s->title);
  }
  json models = json::array();
  for (const auto& s : model_specs()) {
    if (!s.visible) continue;
    json j = spec_json(s);
    j["selected"] = have.count(s.key) > 0;
    j["downloaded"] = model_ready(cfg_, s.key);
    j["recommended"] = rec_set.count(s.key) > 0;
    j["is_new"] = new_set.count(s.key) > 0;
    models.push_back(j);
  }
  return {{"ok", true}, {"models", models}, {"installed", installed},
          {"compute_device", device}, {"core_model", cfg_.core_model()},
          {"has_dgpu", has_dgpu},
          {"catalog_version", model_catalog_version()},
          {"new_models", new_names}};
}

// 模型管理：只负责启用/下载或停用模型（核心模型可多选）；实际推理核心、推理设备与检测组合在控制台选择
json App::save_model_selection(const json& selected) {
  auto ordered = filter_supported_keys(keys_from_json(selected));
  if (!has_core_model(ordered)) {
    log_warn("模型管理：至少需要启用一个核心人体模型，已忽略本次保存");
    return {{"ok", false}, {"reason", "至少启用一个核心人体模型（YOLOv8n 或 YOLOv8s）"}};
  }
  std::vector<std::string> to_download;
  std::string core, device, preset;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    core = cfg_.core_model();
    device = cfg_.compute_device();
    // 正在使用的核心模型不能被停用：模型管理只管启用/停用，切换核心由控制台负责
    if (std::find(ordered.begin(), ordered.end(), core) == ordered.end()) {
      std::string reason = "当前推理使用的核心模型「" + core +
          "」不能停用，请先在控制台切换核心模型，再回来停用。";
      log_warn("模型管理：" + reason);
      return {{"ok", false}, {"reason", reason}};
    }
    cfg_.data["installed_models"] = ordered;
    write_model_bindings(cfg_, ordered);
    for (const auto& k : ordered) {
      if (!model_ready(cfg_, k)) to_download.push_back(k);
    }
    cfg_.data["gpu_pref"] = pref_from_device(device);
    bool scrfd = std::find(ordered.begin(), ordered.end(), "scrfd") != ordered.end();
    bool pose = std::find(ordered.begin(), ordered.end(), "pose") != ordered.end();
    bool face = scrfd || pose;  // 「仅核心」组合停用全部人脸辅助通道
    cfg_.data["face_model"] = scrfd ? "scrfd" : "yunet";
    cfg_.data["detectors"]["FACE"] = face;
    cfg_.data["detectors"]["PROFILE"] = face;
    cfg_.data["detectors"]["UPPER"] = face;
    cfg_.data["detectors"]["POSE"] = pose;
    preset = preset_from_selection(scrfd, pose);
    cfg_.data["model_preset"] = preset;
    cfg_.data["model_catalog_version"] = model_catalog_version();
    cfg_.save();
  }
  json dl = json::array();
  for (const auto& k : to_download) dl.push_back(k);
  log_info("模型管理：已启用 " + std::to_string(ordered.size()) + " 个模型，当前核心=" +
           core + "（由控制台选择），设备=" + device_label(device) + "，组合=" + preset +
           "（模型启停动态生效，核心模型切换需在控制台操作）");
  if (ui_) ui_->push_setup({{"type", "setup_done"}, {"step", "model_manager"}});
  json res = {{"ok", true}, {"needs_restart", false},
              {"installed", ordered}, {"compute_device", device},
              {"core_model", core}, {"model_preset", preset}, {"to_download", dl}};
  // 动态重载检测器：取消的辅助模型立即停用，新增且已缓存的模型立即启用；
  // 若含未下载模型则后台下载完成后再重载一次，无需重启
  auto reload = [this] {
    {
      std::lock_guard<std::mutex> lk(cfg_mu_);
      std::lock_guard<std::mutex> dlk(detector_mu_);
      if (detector_) detector_->configure(cfg_);
    }
    post_state(state_snapshot());
  };
  if (to_download.empty()) reload();
  else download_and_start(to_download, reload);
  return res;
}

// 按当前配置（预设、推理设备、模型）重建综合存在检测器
bool App::build_detector() {
  std::lock_guard<std::mutex> dlk(detector_mu_);
  detector_ = std::make_unique<PersonDetector>(cfg_, debug_.load());
  const ModelSpec* core = find_model_spec(cfg_.core_model());
  log_info("YOLO 推理后端：" + detector_->backend() + "（设备=" + cfg_.compute_device() +
           "，核心模型=" + (core ? core->file : cfg_.core_model()) + "）");
  return YoloRuntime::instance().ready();
}

// 打开配置指定的摄像头并设置采集参数
void App::init_camera() {
  devices_ = list_camera_devices();
  auto idx = resolve_camera(cfg_.camera(), devices_);
  if (cap_.isOpened()) cap_.release();
  if (!idx) {
    cam_index_ = -1;
    log_warn("未找到指定摄像头，请在设置中选择设备");
    return;
  }
  cam_index_ = *idx;
  cap_.open(cam_index_, cv::CAP_DSHOW);
  if (cap_.isOpened()) {
    cap_.set(cv::CAP_PROP_FRAME_WIDTH, VIDEO_W);
    cap_.set(cv::CAP_PROP_FRAME_HEIGHT, VIDEO_H);
    log_info("摄像头 #" + std::to_string(cam_index_) + " 已就绪");
  } else {
    log_warn("摄像头 #" + std::to_string(cam_index_) + " 打开失败，稍后重试");
  }
  sync_ir();
  update_camera_list();
}

// 按配置同步红外/Hello 摄像头通道
void App::sync_ir() {
  bool want = cfg_.use_ir() && enabled_;
  if (!want) {
    if (ir_capture_) { ir_capture_->close(); ir_capture_.reset(); }
    ir_group_id_.clear();
    ir_active_ = false;
    return;
  }
  std::string name;
  for (auto& [i, n] : devices_) if (i == cam_index_) { name = n; break; }
  auto hello = hello_camera_map();
  auto it = hello.find(to_lower(name));
  if (it == hello.end() || it->second.group_id.empty()) {
    if (ir_capture_) { ir_capture_->close(); ir_capture_.reset(); }
    ir_active_ = false;
    return;
  }
  if (ir_capture_ && ir_group_id_ == it->second.group_id && ir_capture_->ok()) {
    ir_active_ = true;
    return;
  }
  if (ir_capture_) { ir_capture_->close(); ir_capture_.reset(); }
  ir_group_id_ = it->second.group_id;
  ir_capture_ = std::make_unique<IRCapture>();
  if (ir_capture_->start(ir_group_id_)) {
    ir_active_ = true;
    log_info("红外辅助检测已开启：" + it->second.ir_name);
  } else {
    ir_active_ = false;
    log_warn("红外辅助检测启动失败：" + ir_capture_->last_error());
  }
}

// 释放主摄像头与红外通道，供锁屏/停用/游戏模式让出硬件
void App::release_cameras() {
  if (cap_.isOpened()) cap_.release();
  if (ir_capture_) { ir_capture_->close(); ir_capture_.reset(); }
  ir_active_ = false;
}

// 刷新摄像头列表并推送给前端
void App::update_camera_list() {
  MonitorState s = state_snapshot();
  if (ui_) {
    // 在 UI 线程刷新列表：通过状态消息携带 cameras 字段
    post_state(s);
  }
}

// 生成推送给前端的完整状态快照（含倒计时、检测框、版本与更新状态）
MonitorState App::state_snapshot() const {
  MonitorState s;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    s.config = cfg_.data;
    s.enabled = enabled_;
    s.inspect = inspect_;
    s.debug = debug_;
    s.full_speed = cfg_.full_speed();
    s.interval = cfg_.full_speed() ? 0.0 : cfg_.interval();
    s.timeout = cfg_.timeout();
    s.compute_device = cfg_.compute_device();
    s.installed_models = cfg_.installed_models();
    s.model_path = cfg_.model_path_for(cfg_.core_model());
    s.config_path = cfg_.path;
    s.sample_dir = cfg_.sample_dir;
    s.log_path = cfg_.log_path;
    s.version = app_version_;
    s.learn_result = learn_result_;
    s.update = update_status();
  }
  {
    std::lock_guard<std::mutex> lk(state_mu_);
    s.camera = cam_index_;
    s.stable = state_.stable;
    s.person = state_.person;
    s.remaining = state_.remaining;
    s.elapsed = state_.elapsed;
    s.counts = state_.counts;
    s.gate = state_.gate;
    s.yolo_max_conf = state_.yolo_max_conf;
    s.fps = state_.fps;
    s.detect_ms = state_.detect_ms;
    s.camera_error = state_.camera_error;
    s.dimming = state_.dimming;
    s.dim_method = state_.dim_method;
    s.ir_active = ir_active_;
    s.ir_hit = state_.ir_hit;
    s.ir_illuminated = state_.ir_illuminated;
    s.sample_count = state_.sample_count;
    s.sample_stats = state_.sample_stats;
  }
  for (auto& [idx, name] : devices_) {
    CameraInfo ci{idx, name};
    auto hello = hello_camera_map();
    auto it = hello.find(to_lower(name));
    if (it != hello.end()) {
      ci.hello_supported = true;
      ci.ir_name = it->second.ir_name;
      ci.group_id = it->second.group_id;
    }
    s.cameras.push_back(ci);
  }
  {
    std::lock_guard<std::mutex> dlk(detector_mu_);
    s.backend = detector_ ? detector_->backend() : "";
  }
  s.game_mode = game_mode_.load();
  return s;
}

// 把状态快照投递到 UI 线程并推送给 WebView2 前端
void App::post_state(const MonitorState& s) {
  if (!hwnd_ || !IsWindow(hwnd_)) return;
  auto* p = new MonitorState(s);
  if (!PostMessageW(hwnd_, WM_APP_STATE, (WPARAM)p, 0)) delete p;
}

// 开关存在检测，停用时不读帧并释放摄像头
void App::set_enabled(bool v) {
  enabled_ = v;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cfg_.data["enabled"] = v;
    cfg_.save();
  }
  if (v && !cap_.isOpened()) init_camera();
  sync_ir();
  log_info(std::string("存在检测已") + (v ? "开启" : "关闭"));
  post_state(state_snapshot());
}

// 同步本进程 Windows 效率模式：非调试且未开启全速模式时始终启用；游戏模式强制启用
void App::sync_efficiency_mode() {
  bool full = false;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    full = cfg_.full_speed();
  }
  set_efficiency_mode(!debug_.load() && (!full || game_mode_.load()));
}

// 开关调试信息输出
void App::set_debug(bool v) {
  debug_ = v;
  {
    std::lock_guard<std::mutex> dlk(detector_mu_);
    if (detector_) detector_->set_debug(v);
  }
  sync_efficiency_mode();
  post_state(state_snapshot());
}

// 开关观察模式（仅观察不触发锁屏），运行时标志与配置在同一把锁内更新
void App::set_inspect(bool v) {
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    inspect_ = v;
    cfg_.data["inspect"] = v;
    cfg_.save();
  }
  post_state(state_snapshot());
}

// 应用前端下发的配置补丁并持久化，必要时重建检测器
void App::apply_config_patch(const json& patch) {
  std::string old_camera, old_dev, old_core;
  bool old_ir = false, old_eff = false;
  bool dev_changed = false, core_changed = false;
  double old_dim = 0;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    old_camera = cfg_.camera();
    old_dev = cfg_.compute_device();
    old_core = cfg_.core_model();
    old_ir = cfg_.use_ir();
    old_eff = cfg_.efficiency_mode();
    old_dim = cfg_.dim_seconds();
    cfg_.merge(patch);
    // 推理设备硬件门禁：仅拦物理设备不存在的选择，与已选模型无关
    if (patch.contains("compute_device")) {
      std::string want = to_lower(patch.value("compute_device", std::string("auto")));
      if (!device_available(want)) {
        log_warn("请求推理设备 " + want + " 在当前硬件不可用，已忽略");
        cfg_.data["compute_device"] = old_dev;
      } else {
        cfg_.data["gpu_pref"] = pref_from_device(want);
      }
    }
    auto enabled_model = [&](const std::string& k) {
      auto installed = cfg_.installed_models();
      return std::find(installed.begin(), installed.end(), k) != installed.end();
    };
    // 切换推理设备：自动沿用该设备记忆的核心模型（如独显=yolov8s、集显=yolov8n）
    if (patch.contains("compute_device") && cfg_.compute_device() != old_dev) {
      std::string dev = cfg_.compute_device();
      std::string mapped;
      if ((dev == "dgpu" || dev == "igpu" || dev == "cpu") &&
          cfg_.data.contains("device_core_models") && cfg_.data["device_core_models"].is_object() &&
          cfg_.data["device_core_models"].contains(dev) &&
          cfg_.data["device_core_models"][dev].is_string()) {
        mapped = to_lower(cfg_.data["device_core_models"][dev].get<std::string>());
      }
      if (is_core_key(mapped) && enabled_model(mapped)) {
        cfg_.data["core_model"] = mapped;
      } else if (!enabled_model(cfg_.core_model())) {
        // 当前核心未启用时，退回已启用核心（按启用列表顺序）
        for (const auto& k : cfg_.installed_models()) {
          if (is_core_key(k)) { cfg_.data["core_model"] = k; break; }
        }
      }
    }
    // 控制台切换核心模型：必须是已启用核心，并记入当前设备的映射
    if (patch.contains("core_model")) {
      std::string want = to_lower(patch.value("core_model", std::string("")));
      if (!is_core_key(want) || !enabled_model(want)) {
        log_warn("请求核心模型 " + want + " 未启用，已忽略（请先在模型管理中启用）");
        cfg_.data["core_model"] = old_core;
      } else {
        cfg_.data["core_model"] = want;
        std::string dev = cfg_.compute_device();
        if (dev == "dgpu" || dev == "igpu" || dev == "cpu") {
          if (!cfg_.data.contains("device_core_models") || !cfg_.data["device_core_models"].is_object())
            cfg_.data["device_core_models"] = json::object();
          cfg_.data["device_core_models"][dev] = want;
        }
      }
    }
    dev_changed = (old_dev != cfg_.compute_device());
    core_changed = (old_core != cfg_.core_model());
    // 观察模式同时保存在运行时原子标志中，避免通用配置补丁只改文件导致开关被状态回推打回
    if (patch.contains("inspect")) inspect_ = cfg_.inspect();
    // 摄像头不支持 Hello 时强制关闭 IR
    if (cfg_.use_ir()) {
      devices_ = list_camera_devices();
      bool supported = false;
      auto hello = hello_camera_map();
      for (auto& [i, n] : devices_) {
        if (std::to_string(i) == cfg_.camera() && hello.count(to_lower(n))) supported = true;
      }
      if (!supported) cfg_.data["use_ir"] = false;
    }
    cfg_.save();
  }
  if (patch.contains("detectors") || patch.contains("yolo_conf") || patch.contains("min_neighbors") ||
      patch.contains("face_model") || patch.contains("model_preset")) {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    std::lock_guard<std::mutex> dlk(detector_mu_);
    if (detector_) detector_->configure(cfg_);
  }
  if (patch.contains("camera") && old_camera != cfg_.camera()) init_camera();
  if (patch.contains("use_ir") || patch.contains("enabled") || patch.contains("camera")) sync_ir();
  if (patch.contains("efficiency_mode") || patch.contains("full_speed") || patch.contains("game_mode"))
    sync_efficiency_mode();
  if (patch.contains("dim_seconds") && dimmer_) {
    dimmer_->restore();
    dimmer_->seconds = cfg_.dim_seconds();
  }
  if (dev_changed) {
    // 强制重启弹窗由前端 s-gpu.onchange 统一弹出，避免前后端重复提示
    std::lock_guard<std::mutex> lk(cfg_mu_);
    log_info("推理设备已设为 " + device_label(cfg_.compute_device()) +
             "，核心模型=" + cfg_.core_model() +
             "，等待前端确认后重启以切换推理后端（显式绑定，不依赖系统 GPU 偏好）");
  }
  if (core_changed && patch.contains("core_model")) {
    // 核心模型切换必须重建 ONNX 会话，由前端弹窗后重启
    std::lock_guard<std::mutex> lk(cfg_mu_);
    log_info("核心模型已设为 " + cfg_.core_model() + "（设备 " +
             device_label(cfg_.compute_device()) +
             "），等待前端确认后重启以重新加载 ONNX 会话");
  }
  if (patch.contains("process_rules")) {
    size_t n = patch["process_rules"].is_array() ? patch["process_rules"].size() : 0;
    log_info("游戏模式程序已更新，共 " + std::to_string(n) + " 条");
  }
  log_info("配置已热更新并写入 config.json");
  post_state(state_snapshot());
}

// 替换当前配置对象并触发重载
void App::set_config(json patch) { apply_config_patch(patch); }

// 打开指定摄像头设备
void App::open_camera() { init_camera(); }

// 在资源管理器中打开指定目录
void App::open_dir(const std::string& which) {
  std::string dir = which == "log" ? dirname_of(cfg_.log_path) : cfg_.sample_dir;
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  ShellExecuteW(nullptr, L"open", to_wide(dir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// 启动一次样本学习任务
void App::start_learn() {
  if (learning_) return;
  learning_ = true;
  std::thread([this] { learn_thread(); }).detach();
}

// 后台线程：对留样帧执行回放学习并统计结果
void App::learn_thread() {
  // 每次学习分配独立序号，保证即使结果与上次完全相同也会推送给前端
  static std::atomic<int> learn_seq{0};
  Config snapshot;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    snapshot = cfg_;
  }
  LearnResult res;
  {
    std::lock_guard<std::mutex> dlk(detector_mu_);
    if (!detector_) {
      res.reason = "检测器尚未就绪，请稍后重试";
    } else {
      res = learn_from_samples(snapshot, *detector_,
          [this](int d, int t) { if (ui_) ui_->set_learning_progress(d, t); },
          [this] { return stop_.load(); });
    }
  }
  // 结果与前端 renderer.js 的 learn 分支字段一一对应
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    learn_result_ = {
        {"seq", ++learn_seq},
        {"ok", res.ok},
        {"reason", res.reason},
        {"total", res.total},
        {"usable", res.positive + res.negative},
        {"positive", res.positive},
        {"negative", res.negative},
        {"current", {
            {"yolo_conf", res.current_yolo_conf},
            {"min_neighbors", res.current_min_neighbors},
            {"recall", res.current_recall},
            {"false_positive", res.current_fp},
        }},
        {"recommend", {
            {"yolo_conf", res.best_yolo_conf},
            {"min_neighbors", res.best_min_neighbors},
            {"recall", res.best_recall},
            {"false_positive", res.best_fp},
        }},
    };
  }
  learning_ = false;
  if (res.ok) {
    log_learn("当前召回 " + std::to_string((int)(res.current_recall * 100)) + "% -> 推荐 YOLO " +
              std::to_string(res.best_yolo_conf) + "、Haar " + std::to_string(res.best_min_neighbors) +
              "，召回 " + std::to_string((int)(res.best_recall * 100)) + "%");
  } else {
    log_warn("学习失败：" + res.reason);
  }
  post_state(state_snapshot());
}

// 应用学习产生的参数建议
void App::apply_recommendation(double conf, int nb) {
  apply_config_patch({{"yolo_conf", conf}, {"min_neighbors", nb}});
}

// 为指定留样帧写入复核标签
void App::label_sample(const std::string& raw, const std::string& label) {
  set_review_label(cfg_.sample_dir, raw, label);
  post_state(state_snapshot());
}

// 清空留样目录并重置采集计数
void App::clear_samples() {
  int removed = pl::clear_samples(cfg_.sample_dir, collector_.get());
  log_info("已清除留样：" + std::to_string(removed) + " 个文件");
  post_state(state_snapshot());
}

// 刷新 samples
void App::refresh_samples() { post_state(state_snapshot()); }

// 重启当前应用程序：新实例带 --wait-pid 等待旧实例释放互斥量与 WebView2 配置后再启动
void App::restart() {
  std::wstring exe = to_wide(join_path(app_dir(), "PresenceLock.exe"));
  std::wstring args = L"--wait-pid=" + std::to_wstring(GetCurrentProcessId());
  ShellExecuteW(nullptr, L"open", exe.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
  quit();
}

// 清理摄像头与托盘图标后退出进程
void App::quit() { stop_ = true; PostQuitMessage(0); }

// 监控主循环：读帧、推理、游戏模式判定、倒计时与自动锁屏
void App::monitor_loop() {
  if (startup_delay_) {
    int delay = cfg_.startup_delay();
    if (delay > 0) std::this_thread::sleep_for(std::chrono::seconds(delay));
  }
  const double stable_window = 1.5;
  double last_seen = monotonic_sec();
  double last_person_change = last_seen;
  std::deque<double> hit_times;
  bool prev_stable = false;
  double next_detect = 0.0, next_push = 0.0, last_state_push = 0.0;
  cv::Mat cached_frame;
  std::unordered_map<std::string, int> counts;
  std::vector<Box> boxes;
  double fps = 0.0, detect_ms = 0.0, prev_frame_time = last_seen;
  int frame_no = 0, read_failures = 0;
  bool locked_state = false, dim_warned = false, grace_used = false;
  bool lock_candidate = false;
  int lock_streak = 0;
  bool game_mode = false;
  bool rule_cam = false, rule_cam_cand = false;
  bool rule_timer = false, rule_timer_cand = false;
  double cam_changed_at = monotonic_sec(), timer_changed_at = monotonic_sec();
  std::string camera_error;

  while (!stop_) {
    bool enabled = enabled_.load();
    bool inspect = inspect_.load();
    bool debug = debug_.load();
    // 锁屏判定：WTS 会话通知优先，输入桌面检测兜底；连续 3 次一致才切换，避免抖动反复开关摄像头
    bool ws_locked = wts_session_locked() || is_workstation_locked();  // 同时检查 WTS 会话与桌面状态，避免只凭单一信号误判锁屏
    if (ws_locked == lock_candidate) ++lock_streak;
    else { lock_candidate = ws_locked; lock_streak = 1; }
    if (lock_streak >= 3 && locked_state != lock_candidate) {
      locked_state = lock_candidate;
      if (locked_state) {
        release_cameras();
        if (dimmer_) dimmer_->restore();
        dim_warned = false;
        log_info("会话已锁定，暂停摄像头；解锁后自动恢复。");
      } else if (enabled) {
        init_camera();
        last_seen = monotonic_sec();
        hit_times.clear();
        log_info("会话已解锁，恢复监控。");
      }
    }
    // 游戏模式程序与游戏模式：按 scope 分别控制（摄像头与推理 / 锁屏计时）
    // gm_cfg=auto 时用户规则优先，再回退保守内置识别；always 手动强制；off 完全关闭
    std::string gm_cfg = cfg_.game_mode();
    json proc_rules;
    {
      std::lock_guard<std::mutex> lk(cfg_mu_);
      proc_rules = cfg_.data.value("process_rules", json::array());
    }
    bool want_cam = (gm_cfg == "always");
    bool want_timer = (gm_cfg == "always");
    if (gm_cfg == "auto") {
      RuleContext ctx;
      std::wstring wp, we;
      if (foreground_process(wp, we)) {
        ctx.has_foreground = true;
        ctx.fg_path = to_utf8(wp);
        ctx.fg_exe = to_utf8(we);
        if (has_fullscreen_trigger(proc_rules)) ctx.fg_fullscreen = is_foreground_fullscreen();
      }
      if (has_running_trigger(proc_rules)) list_running_processes(ctx.running);
      RuleMatch rm = evaluate_process_rules(ctx, proc_rules);  // 用户维护的程序清单优先于内置游戏识别
      if (rm.action == "keep") {
        want_cam = false;
        want_timer = false;
      } else if (rm.action == "pause") {
        want_cam = rm.pause_camera;
        want_timer = rm.pause_timer;
      } else {
        bool builtin = ctx.has_foreground && is_builtin_game_process(ctx.fg_path, ctx.fg_exe);
        want_cam = builtin;
        want_timer = builtin;
      }
    }
    double gm_now = monotonic_sec();
    if (want_cam != rule_cam_cand) { rule_cam_cand = want_cam; cam_changed_at = gm_now; }
    if (want_timer != rule_timer_cand) { rule_timer_cand = want_timer; timer_changed_at = gm_now; }
    bool cam_active = false, timer_active = false;
    if (gm_cfg == "always") {
      cam_active = timer_active = true;
    } else if (gm_cfg == "auto") {
      if (rule_cam_cand) cam_active = (gm_now - cam_changed_at) >= 1.0;
      else if (rule_cam) cam_active = (gm_now - cam_changed_at) < 2.0;
      if (rule_timer_cand) timer_active = (gm_now - timer_changed_at) >= 1.0;
      else if (rule_timer) timer_active = (gm_now - timer_changed_at) < 2.0;
    }
    game_mode = cam_active || timer_active;
    if (cam_active != rule_cam || timer_active != rule_timer) {
      bool prev_cam = rule_cam, prev_timer = rule_timer;
      rule_cam = cam_active;
      rule_timer = timer_active;
      game_mode_.store(cam_active);
      if (cam_active && !prev_cam) {
        release_cameras();
        if (dimmer_) dimmer_->restore();
        dim_warned = false;
        sync_efficiency_mode();  // 游戏模式强制让出资源
        last_seen = gm_now;
        hit_times.clear();
        log_info(gm_cfg == "always"
                     ? "已手动开启游戏模式，暂停推理与摄像头，冻结锁屏计时"
                     : "游戏模式程序生效：暂停推理并释放摄像头");
      } else if (!cam_active && prev_cam) {
        last_seen = gm_now;
        hit_times.clear();
        sync_efficiency_mode();
        if (enabled && !locked_state && !ws_locked) init_camera();
        log_info("游戏模式程序结束：恢复存在检测与摄像头");
      }
      if (timer_active && !prev_timer) {
        last_seen = gm_now;
        hit_times.clear();
        log_info("游戏模式程序生效：冻结锁屏计时");
      } else if (!timer_active && prev_timer) {
        last_seen = gm_now;
        hit_times.clear();
        log_info("游戏模式程序结束：恢复锁屏计时");
      }
      {
        std::lock_guard<std::mutex> lk(state_mu_);
        state_.game_mode = game_mode;
        state_.stable = false;
        state_.person = false;
        state_.counts.clear();
        state_.gate = cam_active && timer_active ? "GAME"
                    : cam_active ? "CAM OFF" : (timer_active ? "TIMER HOLD" : "");
        state_.remaining = cfg_.timeout();
        state_.elapsed = 0.0;
        state_.dimming = false;
        state_.camera_error.clear();
      }
      post_state(state_snapshot());
    }
    // 只要当前判定为锁定（含去抖确认期），立刻停止读帧/检测，不重新打开摄像头
    if (!enabled || locked_state || ws_locked) {  // 停用或锁屏时跳过读帧与推理，直接释放摄像头
      if (!enabled || ws_locked) {
        release_cameras();
        if (dimmer_) dimmer_->restore();
        dim_warned = false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      continue;
    }
    if (cam_active) {
      if (gm_now - last_state_push >= 0.5) {
        last_state_push = gm_now;
        post_state(state_snapshot());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      continue;
    }
    // 仅冻结锁屏计时：保持推理与画面，但持续重置无人倒计时
    if (timer_active) {
      last_seen = gm_now;
      hit_times.clear();
      if (dimmer_) dimmer_->restore();
      dim_warned = false;
      if (gm_now - last_state_push >= 0.5) {
        last_state_push = gm_now;
        post_state(state_snapshot());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      continue;
    }
    if (!cap_.isOpened()) {
      init_camera();
      if (!cap_.isOpened()) {
        camera_error = "未找到摄像头，请在设置中选择设备";
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        continue;
      }
      camera_error.clear();
      last_seen = monotonic_sec();
      hit_times.clear();
      next_detect = 0.0;
    }

    double now = monotonic_sec();
    bool fast = debug || cfg_.full_speed();
    double eff_interval = fast ? 0.0 : cfg_.interval();
    double push_gap = fast ? 0.08 : eff_interval;
    bool do_detect = eff_interval <= 0.0 || now >= next_detect;
    bool ir_hit = false;
    if (do_detect) {
      cv::Mat frame;
      if (!cap_.read(frame) || frame.empty()) {
        if (++read_failures >= 10) { init_camera(); read_failures = 0; }
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        continue;
      }
      read_failures = 0;
      if (frame.cols != VIDEO_W || frame.rows != VIDEO_H)
        cv::resize(frame, frame, cv::Size(VIDEO_W, VIDEO_H));
      double t0 = monotonic_sec();
      {
        std::lock_guard<std::mutex> dlk(detector_mu_);
        if (detector_) {
          auto r = detector_->detect(frame);
          boxes = r.boxes; counts = r.counts;
        }
      }
      detect_ms = (monotonic_sec() - t0) * 1000;
      if (ir_active_ && ir_capture_) {
        auto gray = ir_capture_->read_gray();
        ir_hit = !gray.empty() && PersonDetector::detect_ir_person(gray, cfg_.min_neighbors());
        counts["IR"] = ir_hit ? 1 : 0;
      } else {
        counts.erase("IR");
      }
      cached_frame = frame;
      next_detect = now + eff_interval;
      if (frame_no > 0) {
        double dt = now - prev_frame_time;
        if (dt > 0.005) {
          double inst = std::min(60.0, 1.0 / dt);
          fps = fps == 0.0 ? inst : fps * 0.85 + inst * 0.15;
        }
      }
      prev_frame_time = now;
      ++frame_no;
      camera_error.clear();
      if (now >= next_push && ui_) {
        next_push = now + push_gap;
        ui_->set_frame(frame, boxes, debug);
      }
    }
    JudgeResult jr;
    {
      std::lock_guard<std::mutex> dlk(detector_mu_);
      if (detector_) jr = detector_->judge(counts, ir_active_);
    }
    bool person = jr.person;
    std::string gate = jr.gate;
    if (do_detect && person) hit_times.push_back(now);
    while (!hit_times.empty() && now - hit_times.front() > stable_window) hit_times.pop_front();
    bool stable = !hit_times.empty();
    if (stable) last_seen = now;
    if (stable != prev_stable) {
      last_person_change = now;
      prev_stable = stable;
      log_state(short_time_str() + (stable ? " 检测到有人 -> 保持不锁屏 (" + gate + ")"
                                          : " 无人 -> 开始倒计时"));
    }
    double input_window = cfg_.input_window();
    double sample_window = cfg_.sample_truth_window();
    double idle = seconds_since_input();
    bool input_active = idle <= input_window;
    bool sample_input_active = idle <= sample_window;
    if (collector_ && do_detect && !stable && sample_input_active) {
      auto p = collector_->maybe_save(cached_frame, boxes, counts, {}, gate,
                                      cfg_.yolo_conf(), cfg_.min_neighbors(), idle, now);
      if (!p.empty()) {
        samples_since_learn_++;
        log_sample("有键鼠输入但判无人 -> 已留样: " + basename_of(p));
        if (cfg_.auto_learn() && samples_since_learn_ >= cfg_.auto_learn_every()) {
          samples_since_learn_ = 0;
          log_info("新增留样达到阈值，开始后台样本学习...");
          if (!learning_) start_learn();
        }
      }
    }
    double timeout = cfg_.timeout();
    double remaining = std::max(0.0, timeout - (now - last_seen));
    double dim_window = std::min(dimmer_ ? dimmer_->seconds : 3.0, timeout);
    if (remaining >= timeout - 0.5) grace_used = false;
    if (!stable && input_active && enabled && !inspect) {
      last_seen = now;
      remaining = timeout;
    } else if (!stable && enabled && !inspect && !grace_used &&
               dim_window < remaining && remaining <= std::min(dim_window + 1.0, timeout) &&
               ((counts.count("YOLO") && counts["YOLO"] > 0) || (ir_active_ && ir_hit))) {
      grace_used = true;
      log_info("暗屏前检测到疑似有人 (" + gate + ") -> 等待双模型确认，倒计时继续");
    }
    double elapsed = std::max(0.0, timeout - remaining);
    bool dimming = false;
    std::string dim_method;
    if (enabled && !inspect && elapsed > 0 && remaining > 0 && remaining <= dim_window) {
      dimming = true;
      if (!dim_warned && dimmer_) {
        dim_warned = true;
        if (dimmer_->dim())
          log_info("倒计时最后 " + std::to_string((int)dim_window) + " 秒，已调低屏幕亮度提醒即将锁屏");
        else
          log_info("倒计时最后 " + std::to_string((int)dim_window) + " 秒，硬件调暗不可用，改用遮罩提醒");
      }
      dim_method = dimmer_ && dimmer_->dimmed() ? dimmer_->method() : "overlay";
    } else {
      if (dimmer_ && dimmer_->restore()) log_info("屏幕亮度已恢复");
      dim_warned = false;
    }
    {
      MonitorState st;
      st.enabled = enabled; st.debug = debug; st.inspect = inspect;
      st.camera = cam_index_; st.full_speed = cfg_.full_speed();
      st.interval = eff_interval; st.timeout = timeout; st.stable = stable;
      st.person = person; st.remaining = remaining; st.elapsed = elapsed;
      st.counts = counts; st.gate = gate; st.fps = fps; st.detect_ms = detect_ms;
      st.camera_error = camera_error; st.dimming = dimming; st.dim_method = dim_method;
      st.ir_active = ir_active_; st.ir_hit = ir_hit;
      st.ir_illuminated = ir_capture_ && ir_capture_->illuminated();
      st.sample_count = collector_ ? collector_->count() : 0;
      st.sample_stats = sample_stats(cfg_.sample_dir, sample_window);
      st.yolo_max_conf = 0.0;
      {
        std::lock_guard<std::mutex> lk(state_mu_);
        state_ = st;
      }
      if (now - last_state_push >= 0.15) {
        last_state_push = now;
        post_state(state_snapshot());
      }
    }
    if (!inspect && remaining <= 0) {  // 观察模式只监测不锁屏；倒计时归零才真正锁定工作站
      release_cameras();
      if (dimmer_) dimmer_->restore();
      dim_warned = false;
      log_info("已释放摄像头与红外通道，准备锁屏");
      std::this_thread::sleep_for(std::chrono::milliseconds(400));
      lock_workstation();
      std::this_thread::sleep_for(std::chrono::seconds(4));
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(debug ? 15 : 50));
    }
  }
}

// 返回当前自动更新状态对象
json App::update_status() const {
  std::lock_guard<std::mutex> lk(update_mu_);
  return update_info_;
}

// 触发后台自动更新检查线程
void App::check_update(bool manual) {
  if (update_busy_.exchange(true)) return;
  std::thread(&App::update_thread, this, manual).detach();
}

// 后台线程：检查 GitHub Releases、下载校验并准备静默安装
void App::update_thread(bool manual) {
  struct BusyGuard {
    std::atomic<bool>& b;
    ~BusyGuard() { b = false; }
  } guard{update_busy_};
  auto set_status = [&](const std::string& st, const std::string& tag,
                        const std::string& msg, bool ready) {
    {
      std::lock_guard<std::mutex> lk(update_mu_);
      update_info_ = {{"status", st}, {"tag", tag}, {"message", msg}, {"ready", ready}};
    }
    post_state(state_snapshot());
  };
  std::string proxy, mode, gh_repo, gitee_repo, custom_check, custom_api;
  int hours = 12;
  double last = 0;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    proxy = cfg_.update_proxy();
    hours = cfg_.update_check_hours();
    last = cfg_.update_last_check();
    mode = cfg_.data.value("update_source", "auto");
    gh_repo = cfg_.data.value("update_repo", UPDATE_REPO);
    gitee_repo = cfg_.data.value("update_gitee_repo", UPDATE_GITEE_REPO);
    custom_check = cfg_.data.value("update_check_url", "");
    custom_api = cfg_.data.value("update_api_base", "");
  }
  double now = (double)time(nullptr);
  if (!manual && last > 0 && (now - last) < hours * 3600.0) {
    set_status("idle", "", "", false);
    return;
  }
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cfg_.data["update_last_check"] = now;
    cfg_.save();
  }
  // 按用户选择构造更新源列表：默认 GitHub 优先，失败自动切码云；自定义镜像优先于内置源
  std::vector<UpdateSource> sources;
  if (!custom_check.empty() || !custom_api.empty()) {
    sources.push_back(custom_source(custom_check, custom_api));
  }
  if (mode == "github") {
    sources.push_back(github_source(gh_repo));
  } else if (mode == "gitee") {
    sources.push_back(gitee_source(gitee_repo));
  } else {
    sources.push_back(github_source(gh_repo));
    sources.push_back(gitee_source(gitee_repo));
  }
  // 先探测各源的最新版本，取最高 tag；避免某个源滞后时误判「已是最新版本」
  std::string best_tag;
  for (const auto& src : sources) {
    set_status("checking", "", "正在检查更新（" + src.name + "）…", false);
    std::string tag = latest_release_tag(proxy, src);
    if (tag.empty()) {
      log_warn("更新源 " + src.name + " 不可用，尝试下一个源");
      continue;
    }
    if (best_tag.empty() || update_is_newer(tag, best_tag)) best_tag = tag;
  }
  if (best_tag.empty()) {
    set_status("error", "", "所有更新源均不可用", false);
    return;
  }
  if (!update_is_newer(best_tag)) {
    set_status("uptodate", best_tag, "已是最新版本", false);
    return;
  }
  std::string last_error;
  for (const auto& src : sources) {
    UpdateRelease rel;
    if (!fetch_release_info(best_tag, rel, proxy, src)) {
      last_error = src.name + " 无法获取 " + best_tag + " 更新包信息";
      log_warn("更新源 " + src.name + " 获取 " + best_tag + " 信息失败，尝试下一个源");
      continue;
    }
    set_status("downloading", best_tag, "正在从" + src.name + "下载 " + best_tag + "…", false);
    std::error_code ec;
    std::string dir = join_path(app_dir(), "updates");
    fs::create_directories(fs::u8path(dir), ec);
    std::string dest = join_path(dir, "PresenceLock_Setup_" + best_tag + ".exe");
    if (!download_and_verify(rel.setup_url, dest, rel.sha256, proxy)) {
      last_error = src.name + " 更新包下载或校验失败";
      log_warn("更新源 " + src.name + " 下载失败，尝试下一个源");
      continue;
    }
    {
      std::lock_guard<std::mutex> lk(update_mu_);
      update_setup_path_ = dest;
      update_tag_ = best_tag;
    }
    set_status("ready", best_tag, "新版本 " + best_tag + " 已从" + src.name + "下载并校验通过", true);
    log_info("从 " + src.name + " 发现新版本 " + best_tag + "，安装包已就绪：" + dest);
    std::wstring msg = L"发现 PresenceLock 新版本 " + to_wide(best_tag) +
        L"\n\n安装包已下载并通过 SHA-256 校验。\n是否立即安装并重启？";
    if (MessageBoxW(nullptr, msg.c_str(), L"PresenceLock 更新",
                    MB_YESNO | MB_ICONINFORMATION) == IDYES) {
      apply_update();
    }
    return;
  }
  set_status("error", best_tag, last_error, false);
}

// 校验通过后启动静默安装器并退出主程序
bool App::apply_update() {
  std::string setup, tag;
  {
    std::lock_guard<std::mutex> lk(update_mu_);
    setup = update_setup_path_;
    tag = update_tag_;
  }
  if (setup.empty() || !file_exists(setup)) {
    log_warn("没有可安装的更新包");
    return false;
  }
  // 自动更新保留用户模型配置；新增模型由新版本 changelog 声明并在「模型管理」提示
  if (!launch_installer(setup, app_dir())) return false;
  {
    std::lock_guard<std::mutex> lk(update_mu_);
    update_info_ = {{"status", "installing"}, {"tag", tag},
                    {"message", "正在安装更新…"}, {"ready", false}};
  }
  PostQuitMessage(0);
  return true;
}

}  // namespace pl
