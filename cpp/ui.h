// PresenceLock 2.1.5 · Native — WebView2 宿主与托盘界面类 Ui 声明、window.pl 桥接接口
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
  explicit Ui(App* app);
  ~Ui();
  bool create(HINSTANCE inst, int show_cmd);
  void run_message_loop();
  void destroy();
  HWND hwnd() const { return hwnd_; }
  void apply_state(const MonitorState& s);
  void set_frame(const cv::Mat& frame_bgr, const std::vector<Box>& boxes, bool debug);
  void set_learning_progress(int done, int total);
  void show_about();
  void refresh_camera_list(const MonitorState& s);
  void refresh_sample_list(const MonitorState& s);

 private:
  static LRESULT CALLBACK wndproc(HWND, UINT, WPARAM, LPARAM);
  LRESULT handle(HWND, UINT, WPARAM, LPARAM);
  void init_webview();
  void post_json(const json& msg);
  void send_hello(const MonitorState& s);
  void on_web_message(const std::wstring& text);
  void on_cmd(const json& cmd);
  void on_invoke(int id, const std::string& method, const json& arg);
  void reply(int id, const json& result);
  void push_theme();
  void show_tray_menu();
  void show_window();
  void sample_recent_processes();
  void add_tray_icon();
  void check_learn_result();
  json review_payload(const std::string& action, const std::string& sample,
                      const std::string& label) const;
  std::wstring ui_dir() const;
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
  std::string last_config_sig_;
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
