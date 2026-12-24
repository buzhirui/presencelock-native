// PresenceLock 2.1.5 · Native — 配置结构与访问器声明：摄像头信息、default/配置路径、样本目录校验与程序规则求值接口
// 文件：config.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"

namespace pl {

struct CameraInfo {
  int index;
  std::string name;
  bool hello_supported = false;
  std::string ir_name;
  std::string group_id;
  std::string index_string() const { return std::to_string(index); }
};

struct Config {
  json data;
  std::string path;
  std::string app_dir;
  std::string sample_dir;
  std::string log_path;

  static Config load();
  bool save();
  void merge(const json& patch);

  bool enabled() const;
  bool inspect() const;
  bool use_ir() const;
  bool samples() const;
  bool efficiency_mode() const;
  bool full_speed() const;
  std::string game_mode() const;  // auto / always / off
  bool autostart() const;
  bool autostart_delay() const;
  bool auto_learn() const;
  bool auto_update() const;
  int update_check_hours() const;
  double update_last_check() const;
  std::string update_proxy() const;
  double timeout() const;
  double interval() const;
  double yolo_conf() const;
  double dim_seconds() const;
  double input_window() const;
  double sample_truth_window() const;
  int min_neighbors() const;
  int startup_delay() const;
  int auto_learn_every() const;
  std::string camera() const;
  std::string compute_device() const;
  std::vector<std::string> installed_models() const;
  std::string model_preset() const;
  std::string face_model() const;
  std::string model_path_for(const std::string& dev) const;
  bool detector_enabled(const std::string& key) const;
};

std::string app_dir();
std::string config_path();
std::string default_sample_dir();
bool is_external_or_removable(const std::string& path);
bool sample_dir_usable(const std::string& path);

std::vector<std::pair<int, std::string>> list_camera_devices();
std::optional<int> resolve_camera(const std::string& spec,
                                  const std::vector<std::pair<int, std::string>>& devices);

bool is_workstation_locked();
bool foreground_process(std::wstring& path, std::wstring& exe);

// 游戏模式程序命中结果：action=keep 排除内置识别；pause 按 scope 分别生效
struct RuleMatch {
  std::string action;       // "pause" / "keep" / ""
  bool pause_camera = false;  // 停推理并释放摄像头
  bool pause_timer = false;   // 冻结锁屏计时
};
RuleMatch evaluate_process_rules(const std::string& path,
                                 const std::string& exe,
                                 const json& rules);
std::string match_custom_process_rule(const std::string& path,
                                      const std::string& exe,
                                      const json& rules);
bool is_game_foreground(const json& rules);
bool is_builtin_game_process(const std::string& path, const std::string& exe);
void set_wts_session_locked(bool locked);
bool wts_session_locked();
double seconds_since_input();
void lock_workstation();
void set_efficiency_mode(bool enable, bool include_parent = true);
std::string gpu_preference_name(int pref);
bool apply_gpu_preference(int pref);
std::vector<std::string> list_physical_gpus();
int pref_from_device(const std::string& dev);

// 注册表自启（HKCU Run）
bool read_autostart();
void set_autostart(bool enable);

// 单实例锁
struct SingleInstance {
  HANDLE mutex_ = nullptr;
  bool acquired_ = false;
  explicit SingleInstance(const wchar_t* name);
  ~SingleInstance();
};

}  // namespace pl
