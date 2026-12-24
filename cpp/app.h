// PresenceLock 2.1.5 · Native — 主应用类 App 与前端状态结构 MonitorState 的声明，统筹监控、配置、更新与桥接接口
// 文件：app.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"
#include "detector.h"
#include "dimmer.h"
#include "ir.h"
#include "samples.h"
#include "update.h"

namespace pl {

struct MonitorState {
  bool enabled = false;
  bool debug = false;
  bool inspect = false;
  bool game_mode = false;
  int camera = -1;
  bool full_speed = false;
  double interval = 1.0;
  double timeout = 30.0;
  bool stable = false;
  bool person = false;
  double remaining = 0.0;
  double elapsed = 0.0;
  std::unordered_map<std::string, int> counts;
  std::string gate;
  json config = json::object();
  double yolo_max_conf = 0.0;
  double fps = 0.0;
  double detect_ms = 0.0;
  std::string camera_error;
  bool dimming = false;
  std::string dim_method;
  bool ir_active = false;
  bool ir_hit = false;
  bool ir_illuminated = false;
  int sample_count = 0;
  json sample_stats = json::object();
  std::string compute_device = "auto";
  std::string backend = "";
  std::string model_path;
  std::string config_path;
  std::string log_path;
  std::string sample_dir;
  std::vector<CameraInfo> cameras;
  std::vector<std::string> gpus;
  std::string version;
  std::vector<std::string> installed_models;
  json learn_result = json::object();
  json update = json::object();
};

class Ui;

class App {
 public:
  App();
  ~App();
  int run(bool tray_only, bool startup_delay);

  // UI 调用
  void set_enabled(bool v);
  void set_debug(bool v);
  void set_inspect(bool v);
  void set_config(json patch);
  void open_camera();
  void open_ir();
  void open_dir(const std::string& which);
  void start_learn();
  void apply_recommendation(double conf, int nb);
  void label_sample(const std::string& raw, const std::string& label);
  void clear_samples();
  void refresh_samples();
  void restart();
  void quit();
  void update_camera_list();
  void check_update(bool manual);
  bool apply_update();
  json update_status() const;

  MonitorState state_snapshot() const;
  std::string state_json() const;

 private:
  void monitor_loop();
  void init_camera();
  void sync_ir();
  void release_cameras();
  bool build_detector();
  void apply_config_patch(const json& patch);
  void learn_thread();
  void update_thread(bool manual);
  void post_state(const MonitorState& s);

  Config cfg_;
  std::unique_ptr<PersonDetector> detector_;
  std::unique_ptr<ScreenDimmer> dimmer_;
  std::unique_ptr<IRCapture> ir_capture_;
  std::unique_ptr<SampleCollector> collector_;
  std::unique_ptr<Ui> ui_;
  cv::VideoCapture cap_;
  int cam_index_ = -1;
  std::vector<std::pair<int, std::string>> devices_;
  std::string ir_group_id_;
  bool ir_active_ = false;
  std::atomic<bool> stop_{false};
  std::atomic<bool> enabled_{true};
  std::atomic<bool> inspect_{false};
  std::atomic<bool> debug_{false};
  std::atomic<bool> game_mode_{false};
  std::atomic<bool> learning_{false};
  std::atomic<bool> startup_delay_{false};
  mutable std::mutex cfg_mu_;
  mutable std::mutex state_mu_;
  MonitorState state_;
  int samples_since_learn_ = 0;
  std::string last_error_;
  json learn_result_;
  std::string app_version_ = "2.1.5 · Native";
  json update_info_ = {{"status", "idle"}, {"tag", ""}, {"message", ""}, {"ready", false}};
  std::string update_setup_path_;
  std::string update_tag_;
  std::atomic<bool> update_busy_{false};
  mutable std::mutex update_mu_;
  HWND hwnd_ = nullptr;
  friend class Ui;
};

}  // namespace pl
