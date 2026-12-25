// PresenceLock 2.1.26 · Native — WebView2 宿主与托盘界面类 Ui 声明、window.pl 桥接接口
// 文件：ui.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "app.h"
#include <wrl.h>
#include "WebView2.h"

namespace pl {

// WebView2 宿主：直接加载 Electron 原版 index.html / style.css / renderer.js，
// 只实现 window.pl 桥接，界面与 Electron 版保持字面一致。
class Ui {
 public:
  // WebView2 宿主与托盘界面类，负责本地资源映射与双向消息桥接
  explicit Ui(App* app);
  ~Ui();
  // 创建 WinRT 设备枚举/采集对象
  bool create(HINSTANCE inst, int show_cmd);
  // 运行 Win32 消息循环
  void run_message_loop();
  // 释放 WinRT 对象与异步任务
  void destroy();
  HWND hwnd() const { return hwnd_; }
  // 把最新状态应用到界面控件
  void apply_state(const MonitorState& s);
  // 设置 画面
  void set_frame(const cv::Mat& frame_bgr, const std::vector<Box>& boxes, bool debug);
  // 向前端推送学习进度
  void set_learning_progress(int done, int total);
  // 显示关于信息或打开相关内容
  void show_about();
  // 重新枚举本机摄像头设备
  void refresh_camera_list(const MonitorState& s);
  // 刷新留样列表并推送给前端
  void refresh_sample_list(const MonitorState& s);
  // 向前端推送首次运行引导 / 更新须知 / 模型下载进度消息
  void push_setup(const json& msg);

 private:
  // 主窗口过程：处理托盘、WebView2 帧投递与系统消息
  static LRESULT CALLBACK wndproc(HWND, UINT, WPARAM, LPARAM);
  // 处理 Win32 窗口消息或异步完成通知
  LRESULT handle(HWND, UINT, WPARAM, LPARAM);
  // 初始化 WebView2 环境、宿主与本地资源映射
  void init_webview();
  // 向 WebView2 页面投递 JSON 消息
  void post_json(const json& msg);
  // 向前端推送初始设备信息（摄像头、显卡、版本）
  void send_hello(const MonitorState& s);
  // 解析 WebView2 发来的 JSON 消息并分发
  void on_web_message(const std::wstring& text);
  // 处理来自前端的 window.pl.send 命令
  void on_cmd(const json& cmd);
  // 处理来自前端的异步 invoke 请求并回复结果
  void on_invoke(int id, const std::string& method, const json& arg);
  // 回复一次前端 invoke 调用
  void reply(int id, const json& result);
  // 向前端推送当前系统主题
  void push_theme();
  // 桥接就绪后补发缓存的引导/更新须知消息
  void flush_setup_queue();
  // 弹出托盘右键菜单
  void show_tray_menu();
  // 显示并激活主窗口
  void show_window();
  // 采样最近运行的前台程序
  void sample_recent_processes();
  // 向任务栏通知区域注册托盘图标
  void add_tray_icon();
  // 读取并推送异步学习结果
  void check_learn_result();
  json review_payload(const std::string& action, const std::string& sample,
                      const std::string& label, const std::string& view) const;
  // 返回界面资源目录
  std::wstring ui_dir() const;
  // 返回 WebView2 用户数据目录
  std::wstring user_data_dir() const;

  App* app_ = nullptr;
  HINSTANCE inst_ = nullptr;
  HWND hwnd_ = nullptr;
  int show_cmd_ = SW_SHOW;
  NOTIFYICONDATAW tray_{};
  bool tray_added_ = false;
  UINT taskbar_created_msg_ = 0;
  bool dark_ = false;
  bool webview_ready_ = false;

  Microsoft::WRL::ComPtr<ICoreWebView2Environment> env_;
  Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
  Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
  EventRegistrationToken msg_token_{};

  std::mutex send_mu_;
  bool hello_sent_ = false;
  std::vector<json> setup_queue_;
  std::string last_config_sig_;
  std::string last_cameras_sig_;  // 摄像头列表变化时增量推送，避免界面停留在「未枚举到摄像头」
  json last_learn_result_ = json::object();
  std::string last_learn_sig_;
  double last_frame_ts_ = 0.0;
  MonitorState state_;
  // 最近一个非本程序/非 Shell 的前台进程，供主界面「记住当前程序」使用
  std::string last_fg_exe_, last_fg_path_;
  // 本会话采样的最近运行程序，供「游戏模式程序」弹窗列表使用
  struct RecentProc {
    std::string exe, path, name;
    double last_seen = 0.0;
  };
  std::vector<RecentProc> recent_procs_;
  double last_proc_sample_ = 0.0;
};

}  // namespace pl
