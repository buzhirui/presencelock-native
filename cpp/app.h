// PresenceLock 2.1.13 · Native — 主应用类 App 与前端状态结构 MonitorState 的声明，统筹监控、配置、更新与桥接接口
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

// MonitorState：推送给前端的完整监控状态结构（倒计时、检测框、版本与更新状态）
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

// Ui：WebView2 宿主与托盘界面类，负责本地资源映射与双向消息桥接
class Ui;

// App：主应用类：统筹监控、配置、更新与前端桥接
class App {
 public:
  App();
  ~App();
  // 启动应用：初始化 UI、托盘与监控线程，进入 Win32 消息循环
  int run(bool tray_only, bool startup_delay);

  // UI 调用
  void set_enabled(bool v);
  // 开关调试信息输出
  void set_debug(bool v);
  // 开关观察模式（仅观察不触发锁屏）
  void set_inspect(bool v);
  // 替换当前配置对象并触发重载
  void set_config(json patch);
  // 打开指定摄像头设备
  void open_camera();
  // 打开 ir
  void open_ir();
  // 在资源管理器中打开指定目录
  void open_dir(const std::string& which);
  // 启动一次样本学习任务
  void start_learn();
  // 应用学习产生的参数建议
  void apply_recommendation(double conf, int nb);
  // 为指定留样帧写入复核标签
  void label_sample(const std::string& raw, const std::string& label);
  // 清空留样目录并重置采集计数
  void clear_samples();
  // 刷新 samples
  void refresh_samples();
  // 重启当前应用程序
  void restart();
  // 清理摄像头与托盘图标后退出进程
  void quit();
  // 刷新摄像头列表并推送给前端
  void update_camera_list();
  // 按间隔触发后台自动更新检查
  void check_update(bool manual);
  // 下载并校验通过后，退出主程序并启动静默安装器
  bool apply_update();
  // 返回当前自动更新状态对象
  json update_status() const;

  // 生成推送给前端的完整状态快照（含倒计时、检测框、版本与更新状态）
  MonitorState state_snapshot() const;
  // 状态 json
  std::string state_json() const;

 private:
  // 监控主循环：读帧、推理、游戏模式判定、倒计时与自动锁屏
  void monitor_loop();
  // 打开配置指定的摄像头并设置采集参数
  void init_camera();
  // 按配置同步红外/Hello 摄像头通道
  void sync_ir();
  // 释放主摄像头与红外通道，供锁屏/停用/游戏模式让出硬件
  void release_cameras();
  // 按当前配置（预设、推理设备、模型）重建综合存在检测器
  bool build_detector();
  // 应用前端下发的配置补丁并持久化，必要时重建检测器
  void apply_config_patch(const json& patch);
  // 后台线程：对留样帧执行回放学习并统计结果
  void learn_thread();
  // 后台线程：检查 GitHub Releases、下载校验并准备静默安装
  void update_thread(bool manual);
  // 把状态快照投递到 UI 线程并推送给 WebView2 前端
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
  std::string app_version_ = "2.1.13 · Native";
  json update_info_ = {{"status", "idle"}, {"tag", ""}, {"message", ""}, {"ready", false}};
  std::string update_setup_path_;
  std::string update_tag_;
  std::atomic<bool> update_busy_{false};
  mutable std::mutex update_mu_;
  HWND hwnd_ = nullptr;
  std::thread startup_thread_;
  friend class Ui;
};

}  // namespace pl
