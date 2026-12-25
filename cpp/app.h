// PresenceLock 2.1.26 · Native — 主应用类 App 与前端状态结构 MonitorState 的声明，统筹监控、配置、更新与桥接接口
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

  // 首次运行引导：推送本机扫描结果与模型推荐
  void start_onboarding();
  // 完成首次运行引导：写入所选模型、下载并启动检测
  void finish_onboarding(const json& selected);
  // 更新后：展示新功能与功能变化说明（新模型引导合并到「模型管理」）
  void start_update_notice();
  // 用户确认新功能说明后：记录已读版本并结束提示
  void ack_whats_new();
  // 从「关于」页重新查看最近一次版本说明
  void show_whats_new();
  // 按本机硬件剔除不可用的模型键，保证至少有一个核心人体模型
  void normalize_hardware_config();
  // 模型管理：返回全部可选模型与当前已选/已下载状态
  json model_manager_data() const;
  // 模型管理：保存重选模型、动态生效或判断必须重启，返回执行结果
  json save_model_selection(const json& selected);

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
  // 同步本进程的 Windows 效率模式（非调试且未全速时始终开启）
  void sync_efficiency_mode();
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
  // 后台线程：完成模型下载后加载检测器、初始化摄像头并启动监控循环
  void start_detection();
  // 后台下载指定模型并推送进度，完成后回调启动检测
  void download_and_start(const std::vector<std::string>& keys,
                          std::function<void()> on_complete);
  // 推送模型下载进度到前端
  void push_setup_progress(const std::string& key, int done, int total, bool ok);
  // 读取随程序打包的版本变更说明
  json read_changelog() const;
  // 比较 x.y.z 版本号大小
  static int compare_version(const std::string& a, const std::string& b);
  // 读取当前版本变更说明中声明的全新模型键（由 changelog.json 驱动）
  std::vector<std::string> new_model_keys() const;
  // 将程序适配的模型清单写入配置（路径与版本），不覆盖用户已选模型集合
  void sync_model_catalog();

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
  mutable std::mutex detector_mu_;  // 保护检测器热重载与监控线程推理并发
  mutable std::mutex state_mu_;
  MonitorState state_;
  int samples_since_learn_ = 0;
  std::string last_error_;
  json learn_result_;
  std::string app_version_ = "2.1.26 · Native";
  json update_info_ = {{"status", "idle"}, {"tag", ""}, {"message", ""}, {"ready", false}};
  std::string update_setup_path_;
  std::string update_tag_;
  std::atomic<bool> update_busy_{false};
  mutable std::mutex update_mu_;
  // 最近一次展示的版本说明
  json last_whats_new_ = json::object();
  HWND hwnd_ = nullptr;
  std::thread startup_thread_;
  friend class Ui;
};

}  // namespace pl
