// PresenceLock 2.1.21 · Native — 主应用实现：监控主循环、锁屏判定与倒计时、摄像头/游戏模式/更新调度、配置补丁与状态推送
// 文件：app.cpp（由 build_native.py / MSVC x64 编译）

#include "app.h"
#include "ui.h"
#include "face.h"
#include "models.h"
#include "pose.h"
#include "yolo.h"

namespace pl {

namespace {
constexpr int WM_APP_STATE = WM_APP + 1;
std::string device_label(const std::string& dev) {
  if (dev == "dgpu") return "独显（高性能）";
  if (dev == "igpu") return "集显（省电）";
  if (dev == "cpu") return "CPU";
  return "自动";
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

  log_info("阶段：创建原生界面");
  ui_ = std::make_unique<Ui>(this);
  ui_->create(GetModuleHandleW(nullptr), tray_only ? SW_HIDE : SW_SHOW);
  hwnd_ = ui_->hwnd();
  log_info("阶段：首次推送状态");
  post_state(state_snapshot());

  // 模型按需下载、检测器与摄像头初始化、监控循环均在后台线程执行，保持界面立即可用
  startup_thread_ = std::thread([this] {
    log_info("阶段：检查检测模型");
    ensure_models(cfg_, cfg_.update_proxy(), [this] { return stop_.load(); });
    if (stop_.load()) return;
    log_info("阶段：加载检测器");
    build_detector();
    log_info("阶段：初始化摄像头");
    init_camera();
    log_info("阶段：摄像头完成");
    {
      int pref = pref_from_device(cfg_.compute_device());
      if (pref) apply_gpu_preference(pref);
    }
    log_info("YOLO 推理后端：" + (detector_ ? detector_->backend() : "不可用") +
             "（设备=" + cfg_.compute_device() + "）");
    log_info("人脸推理后端：" + FaceRuntime::instance().backend() +
             "（" + (FaceRuntime::instance().kind() == "scrfd" ? "SCRFD" : "YuNet") + "）");
    if (PoseRuntime::instance().ready())
      log_info("姿态推理后端：" + PoseRuntime::instance().backend() + "（YOLOv8n-pose）");
    if (cfg_.efficiency_mode() && !cfg_.full_speed()) set_efficiency_mode(true);
    log_info("PresenceLock 后端已启动（日志写入样本目录）");
    post_state(state_snapshot());
    log_info("阶段：启动监控线程");
    monitor_loop();
  });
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

// 按当前配置（预设、推理设备、模型）重建综合存在检测器
bool App::build_detector() {
  detector_ = std::make_unique<PersonDetector>(cfg_, debug_.load());
  log_info("YOLO 推理后端：" + detector_->backend() + "（设备=" + cfg_.compute_device() + "）");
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
    s.model_path = cfg_.model_path_for(cfg_.compute_device());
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
  s.gpus = list_physical_gpus();
  s.backend = detector_ ? detector_->backend() : "";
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

// 开关调试信息输出
void App::set_debug(bool v) {
  debug_ = v;
  if (detector_) detector_->set_debug(v);
  set_efficiency_mode(game_mode_.load() ||
                      (cfg_.efficiency_mode() && !v && !cfg_.full_speed()));
  post_state(state_snapshot());
}

// 开关观察模式（仅观察不触发锁屏）
void App::set_inspect(bool v) {
  inspect_ = v;
  std::lock_guard<std::mutex> lk(cfg_mu_);
  cfg_.data["inspect"] = v;
  cfg_.save();
  post_state(state_snapshot());
}

// 应用前端下发的配置补丁并持久化，必要时重建检测器
void App::apply_config_patch(const json& patch) {
  std::string old_camera, old_dev;
  bool old_ir = false, old_eff = false;
  double old_dim = 0;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    old_camera = cfg_.camera();
    old_dev = cfg_.compute_device();
    old_ir = cfg_.use_ir();
    old_eff = cfg_.efficiency_mode();
    old_dim = cfg_.dim_seconds();
    cfg_.merge(patch);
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
  if (patch.contains("detectors") || patch.contains("yolo_conf") || patch.contains("min_neighbors")) {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    if (detector_) detector_->configure(cfg_);
  }
  if (patch.contains("camera") && old_camera != cfg_.camera()) init_camera();
  if (patch.contains("use_ir") || patch.contains("enabled") || patch.contains("camera")) sync_ir();
  if (patch.contains("efficiency_mode") || patch.contains("full_speed") || patch.contains("game_mode"))
    set_efficiency_mode(game_mode_.load() ||
                        (cfg_.efficiency_mode() && !debug_ && !cfg_.full_speed()));
  if (patch.contains("dim_seconds") && dimmer_) {
    dimmer_->restore();
    dimmer_->seconds = cfg_.dim_seconds();
  }
  if (patch.contains("compute_device") && old_dev != cfg_.compute_device()) {
    {
      std::lock_guard<std::mutex> lk(cfg_mu_);
      apply_gpu_preference(pref_from_device(cfg_.compute_device()));
      build_detector();
    }
    log_info("推理设备已设为 " + device_label(cfg_.compute_device()) +
             "（" + (cfg_.compute_device() == "cpu" ? "CPU" : "需重启后切换物理显卡") + "）");
    if (ui_) {
      std::wstring msg = L"推理设备已切换为「" + to_wide(device_label(cfg_.compute_device())) + L"」\n\n"
          L"需要重启程序才能切换到对应的物理显卡。是否立即重启？";
      int r = MessageBoxW(hwnd_, msg.c_str(), L"重启以切换推理设备", MB_YESNO | MB_ICONQUESTION);
      if (r == IDYES) restart();
    }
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
  LearnResult res;
  if (!detector_) {
    res.reason = "检测器尚未就绪，请稍后重试";
  } else {
    res = learn_from_samples(cfg_, *detector_,
        [this](int d, int t) { if (ui_) ui_->set_learning_progress(d, t); },
        [this] { return stop_.load(); });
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

// 重启当前应用程序
void App::restart() {
  std::wstring exe = to_wide(join_path(app_dir(), "PresenceLock.exe"));
  ShellExecuteW(nullptr, L"open", exe.c_str(), L"", nullptr, SW_SHOWNORMAL);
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
      std::wstring wp, we;
      if (foreground_process(wp, we)) {
        std::string p = to_utf8(wp), e = to_utf8(we);
        RuleMatch rm = evaluate_process_rules(p, e, proc_rules);  // 用户维护的程序清单优先于内置游戏识别
        if (rm.action == "keep") {
          want_cam = false;
          want_timer = false;
        } else if (rm.action == "pause") {
          want_cam = rm.pause_camera;
          want_timer = rm.pause_timer;
        } else {
          bool builtin = is_builtin_game_process(p, e);
          want_cam = builtin;
          want_timer = builtin;
        }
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
        set_efficiency_mode(true);
        last_seen = gm_now;
        hit_times.clear();
        log_info(gm_cfg == "always"
                     ? "已手动开启游戏模式，暂停推理与摄像头，冻结锁屏计时"
                     : "游戏模式程序生效：暂停推理并释放摄像头");
      } else if (!cam_active && prev_cam) {
        last_seen = gm_now;
        hit_times.clear();
        set_efficiency_mode(cfg_.efficiency_mode() && !debug_ && !cfg_.full_speed());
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
      if (detector_) {
        auto r = detector_->detect(frame);
        boxes = r.boxes; counts = r.counts;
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
    if (detector_) jr = detector_->judge(counts, ir_active_);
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
  std::string setup, tag, models;
  {
    std::lock_guard<std::mutex> lk(update_mu_);
    setup = update_setup_path_;
    tag = update_tag_;
  }
  if (setup.empty() || !file_exists(setup)) {
    log_warn("没有可安装的更新包");
    return false;
  }
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    auto ms = cfg_.installed_models();
    for (size_t i = 0; i < ms.size(); ++i) {
      if (i) models += ",";
      models += ms[i];
    }
  }
  if (!launch_installer(setup, app_dir(), models)) return false;
  {
    std::lock_guard<std::mutex> lk(update_mu_);
    update_info_ = {{"status", "installing"}, {"tag", tag},
                    {"message", "正在安装更新…"}, {"ready", false}};
  }
  PostQuitMessage(0);
  return true;
}

}  // namespace pl
