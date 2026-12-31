// PresenceLock 2.1.29 · Native — 配置结构与访问器声明：摄像头信息、default/配置路径、样本目录校验与程序规则求值接口
// 文件：config.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"

namespace pl {

// CameraInfo：摄像头设备信息（设备号、名称）
struct CameraInfo {
  int index;
  std::string name;
  bool hello_supported = false;
  std::string ir_name;
  std::string group_id;
  // 索引 字符串
  std::string index_string() const { return std::to_string(index); }
};

// Config：配置结构：封装 config.json 的字段读写与默认值
struct Config {
  json data;
  std::string path;
  std::string app_dir;
  std::string sample_dir;
  std::string log_path;

  // 加载 ONNX 模型并初始化会话
  static Config load();
  // 把当前配置序列化写入 config.json
  bool save();
  // 合并重叠候选框（NMS）
  void merge(const json& patch);

  // 读取存在检测总开关
  bool enabled() const;
  // 读取观察模式开关
  bool inspect() const;
  // 读取红外辅助通道开关
  bool use_ir() const;
  // 读取漏检留样开关
  bool samples() const;
  // 读取效率模式开关
  bool efficiency_mode() const;
  // 读取全速模式开关
  bool full_speed() const;
  // 读取游戏模式三态（auto/always/off）
  std::string game_mode() const;  // auto / always / off
  // 读取开机自启开关
  bool autostart() const;
  // 读取开机延迟启动开关
  bool autostart_delay() const;
  // 读取自动学习开关
  bool auto_learn() const;
  // 读取自动更新开关
  bool auto_update() const;
  // 读取自动更新检查间隔小时数
  int update_check_hours() const;
  // 返回上次检查更新的时间戳
  double update_last_check() const;
  // 读取更新代理地址
  std::string update_proxy() const;
  // 读取无人自动锁屏超时秒数
  double timeout() const;
  // 读取检测轮询间隔秒数
  double interval() const;
  // 读取 YOLO 置信度阈值
  double yolo_conf() const;
  // 读取锁屏前亮度提醒提前秒数
  double dim_seconds() const;
  // 读取键鼠输入宽限窗口秒数
  double input_window() const;
  // 采样当前输入活跃窗口
  double sample_truth_window() const;
  // 读取连续判定所需的最小命中次数
  int min_neighbors() const;
  // 启动 延迟
  int startup_delay() const;
  // 读取自动学习触发间隔
  int auto_learn_every() const;
  // 读取摄像头设备编号（字符串形式）
  std::string camera() const;
  // 读取推理设备偏好（dgpu/igpu/cpu/auto），与核心模型选择相互独立
  std::string compute_device() const;
  // 读取当前启用的核心模型规格键（yolov8s / yolov8n）
  std::string core_model() const;
  // 读取已安装模型档位列表
  std::vector<std::string> installed_models() const;
  // 读取检测组合预设名
  std::string model_preset() const;
  // 读取人脸模型选择（yunet/scrfd）
  std::string face_model() const;
  // 按模型键查找本地模型文件路径（键为 yolov8s/yolov8n/scrfd/pose）
  std::string model_path_for(const std::string& key) const;
  // 判断某个检测通道是否启用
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
// 规则求值的运行上下文：前台焦点、是否独占全屏、以及当前运行中的进程列表
// 触发条件 trigger=focus（缺省，只要焦点）/ fullscreen（必须全屏）/ running（只要在运行）
struct RuleContext {
  bool has_foreground = false;
  std::string fg_path;
  std::string fg_exe;
  bool fg_fullscreen = false;
  std::vector<std::pair<std::string, std::string>> running;  // {path, exe}，已小写并统一为反斜杠
};
RuleMatch evaluate_process_rules(const RuleContext& ctx, const json& rules);
RuleMatch evaluate_process_rules(const std::string& path,
                                 const std::string& exe,
                                 const json& rules);
std::string match_custom_process_rule(const std::string& path,
                                      const std::string& exe,
                                      const json& rules);
// 判断前台窗口是否独占全屏（无标题栏/边框且覆盖整个显示器）
bool is_foreground_fullscreen();
// 枚举当前运行的进程（带 1 秒缓存，避免监控循环频繁枚举）
void list_running_processes(std::vector<std::pair<std::string, std::string>>& out);
// 规则清单中是否存在「只要在运行就触发」的规则
bool has_running_trigger(const json& rules);
// 规则清单中是否存在「必须全屏才触发」的规则
bool has_fullscreen_trigger(const json& rules);
bool is_game_foreground(const json& rules);
bool is_builtin_game_process(const std::string& path, const std::string& exe);
void set_wts_session_locked(bool locked);
bool wts_session_locked();
double seconds_since_input();
void lock_workstation();
// 为本进程开启/退出 Windows 效率模式（非调试模式时启用）；仅作用于本进程，避免影响父进程
void set_efficiency_mode(bool enable, bool include_parent = false);
std::string gpu_preference_name(int pref);
std::vector<std::string> list_physical_gpus();
// 判断显卡名称是否属于独立显卡（NVIDIA / AMD / 非 Intel/Microsoft 的独显）
bool is_discrete_gpu(const std::string& name);
int pref_from_device(const std::string& dev);

// 注册表自启（HKCU Run）
bool read_autostart();
void set_autostart(bool enable);

// 单实例锁
struct SingleInstance {
  HANDLE mutex_ = nullptr;
  bool acquired_ = false;
  // Windows 单实例互斥体，防止重复启动
  explicit SingleInstance(const wchar_t* name);
  ~SingleInstance();
};

}  // namespace pl
