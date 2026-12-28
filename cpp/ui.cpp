// PresenceLock 2.1.26 · Native — WebView2 宿主实现：本地 HTTPS 资源映射、window.pl 双向消息桥接、托盘菜单与窗口消息循环
// 文件：ui.cpp（由 build_native.py / MSVC x64 编译）

#include "ui.h"
#include "gpu.h"
#include "samples.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <functional>
#include <sstream>
#include <commdlg.h>
#include <uxtheme.h>
#include <wtsapi32.h>
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace pl {

namespace {

constexpr int WM_APP_STATE = WM_APP + 1;
constexpr int WM_APP_FRAME = WM_APP + 2;  // 帧更新走 UI 线程投递，避免跨线程直接操作 WebView2
constexpr int WM_TRAY = WM_APP + 3;
constexpr int ID_TRAY_OPEN = 2001, ID_TRAY_ENABLE = 2002, ID_TRAY_QUIT = 2003,
              ID_TRAY_GAME = 2004;

bool is_shell_or_self(const std::string& exe) {
  static const char* kSkip[] = {
      "explorer.exe", "searchhost.exe", "shellexperiencehost.exe",
      "startmenuexperiencehost.exe", "presencelock.exe",
      "msedgewebview2.exe", "searchindexer.exe", "taskmgr.exe",
  };
  for (const char* s : kSkip) if (exe == s) return true;
  return false;
}

// 取最近一个用户正在使用的外部程序（切换回本程序设置规则时仍指向它）
bool recent_foreign_process(const std::string& last_exe,
                            const std::string& last_path,
                            std::string& exe, std::string& path) {
  if (!last_exe.empty()) { exe = last_exe; path = last_path; return true; }
  std::wstring wp, we;
  if (foreground_process(wp, we)) {
    exe = to_utf8(we);
    path = to_utf8(wp);
    return !is_shell_or_self(exe);
  }
  return false;
}

bool is_background_noise(const std::string& exe) {
  static const char* kSkip[] = {
      "svchost.exe", "dllhost.exe", "runtimebroker.exe", "searchindexer.exe",
      "conhost.exe", "csrss.exe", "winlogon.exe", "dwm.exe", "fontdrvhost.exe",
      "sihost.exe", "ctfmon.exe", "textinputhost.exe", "audiodg.exe",
      "spoolsv.exe", "lsass.exe", "services.exe", "wininit.exe", "smss.exe",
      "applicationframehost.exe", "systemsettings.exe",
  };
  for (const char* s : kSkip) if (exe == s) return true;
  return false;
}

HICON load_app_icon(HINSTANCE inst) {
  // 1) 内嵌图标资源（ID=1）；2) 安装目录 app_icon.ico；3) 系统默认图标
  HICON h = LoadIconW(inst, MAKEINTRESOURCEW(1));
  if (h) return h;
  wchar_t exe[MAX_PATH]{};
  DWORD n = GetModuleFileNameW(inst, exe, MAX_PATH);
  if (n > 0 && n < MAX_PATH) {
    std::wstring path(exe);
    auto pos = path.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
      path = path.substr(0, pos) + L"\\app_icon.ico";
      h = reinterpret_cast<HICON>(LoadImageW(nullptr, path.c_str(), IMAGE_ICON,
                                             16, 16, LR_LOADFROMFILE));
      if (h) return h;
    }
  }
  return LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
}

std::string base64_encode(const unsigned char* data, size_t len) {
  static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((len + 2) / 3 * 4);
  size_t i = 0;
  for (; i + 2 < len; i += 3) {
    unsigned v = (unsigned(data[i]) << 16) | (unsigned(data[i + 1]) << 8) | unsigned(data[i + 2]);
    out += tbl[(v >> 18) & 63];
    out += tbl[(v >> 12) & 63];
    out += tbl[(v >> 6) & 63];
    out += tbl[v & 63];
  }
  if (i < len) {
    unsigned v = unsigned(data[i]) << 16;
    if (i + 1 < len) v |= unsigned(data[i + 1]) << 8;
    out += tbl[(v >> 18) & 63];
    out += tbl[(v >> 12) & 63];
    out += (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
    out += '=';
  }
  return out;
}

bool is_dark_theme() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER,
                    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                    0, KEY_READ, &key) != ERROR_SUCCESS) return false;
  DWORD val = 1, size = sizeof(val);
  bool dark = false;
  if (RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr,
                       reinterpret_cast<LPBYTE>(&val), &size) == ERROR_SUCCESS) {
    dark = (val == 0);
  }
  RegCloseKey(key);
  return dark;
}

bool reg_autostart() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                    0, KEY_READ, &key) != ERROR_SUCCESS) return false;
  DWORD type = 0, size = 0;
  bool ok = (RegQueryValueExW(key, L"PresenceLock", nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
             type == REG_SZ && size > 1);
  RegCloseKey(key);
  return ok;
}

bool reg_set_autostart(bool enable) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                    0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
  bool ok = false;
  if (enable) {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(path) + L"\" --tray";
    ok = (RegSetValueExW(key, L"PresenceLock", 0, REG_SZ,
                         reinterpret_cast<const BYTE*>(cmd.c_str()),
                         DWORD((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
  } else {
    ok = (RegDeleteValueW(key, L"PresenceLock") == ERROR_SUCCESS);
  }
  RegCloseKey(key);
  return ok;
}

const wchar_t* kBridgeScript = LR"JS(
(function () {
  if (window.pl && window.__plBridgeReady) {
    try { window.chrome.webview.postMessage(JSON.stringify({ channel: 'cmd', data: { cmd: '__bridge_ready' } })); } catch (e) {}
    if (window.__plBridgeInit) window.__plBridgeInit();
    return;
  }
  var dataCbs = [], themeCbs = [], pending = {}, seq = 1;
  function post(o) {
    function attempt() {
      try {
        if (window.chrome && window.chrome.webview) {
          window.chrome.webview.postMessage(JSON.stringify(o));
          return true;
        }
      } catch (e) {}
      return false;
    }
    if (!attempt()) setTimeout(attempt, 50);
  }
  function call(method, arg) {
    var id = seq++;
    return new Promise(function (resolve, reject) {
      pending[id] = { resolve: resolve, reject: reject };
      post({ channel: 'invoke', id: id, method: method, arg: arg });
    });
  }
  window.pl = {
    send: function (cmd) { post({ channel: 'cmd', data: cmd }); },
    onData: function (cb) { dataCbs.push(cb); },
    onTheme: function (cb) { themeCbs.push(cb); },
    info: function () { return call('info'); },
    setAutostart: function (v) { return call('setAutostart', v); },
    openDir: function (t) { return call('openDir', t); },
    openUrl: function (u) { return call('openUrl', u); },
    confirm: function (o) { return call('confirm', o); },
    askKeepSamples: function (o) { return call('askKeepSamples', o); },
    restartDialog: function (o) { return call('restartDialog', o); },
    restart: function () { return call('restart'); },
    quit: function () { return call('quit'); },
    foregroundProcess: function () { return call('foregroundProcess'); },
    pickExe: function () { return call('pickExe'); },
    recentProcesses: function () { return call('recentProcesses'); },
    modelManager: function () { return call('modelManager'); },
    saveModels: function (o) { return call('saveModels', o); },
    checkUpdate: function () { return call('checkUpdate'); },
    applyUpdate: function () { return call('applyUpdate'); }
  };
  function onHostMessage(raw) {
    var d = raw;
    if (typeof d === 'string') { try { d = JSON.parse(d); } catch (x) { return; } }
    if (!d || typeof d !== 'object') return;
    if (d.channel === 'data') {
      dataCbs.forEach(function (cb) { try { cb(d.data); } catch (x) {} });
    } else if (d.channel === 'theme') {
      themeCbs.forEach(function (cb) { try { cb(d.data); } catch (x) {} });
    } else if (d.channel === 'reply') {
      var p = pending[d.id];
      if (!p) return;
      delete pending[d.id];
      if (d.error) p.reject(new Error(d.error));
      else p.resolve(d.result);
    }
  }
  // WebView2 宿主 -> 页面走 chrome.webview 的 message 事件，不是 DOM window.message
  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener('message', function (e) { onHostMessage(e.data); });
  }
  window.addEventListener('message', function (e) { onHostMessage(e.data); });
  window.__plBridgeReady = true;
  post({ channel: 'cmd', data: { cmd: '__bridge_ready' } });
  if (window.__plBridgeInit) window.__plBridgeInit();
})();
)JS";

// 读取本地图片并缩放编码为 JPEG base64，使用字节流解码以兼容中文/空格路径
std::string read_image_thumb(const std::string& path, int max_width, std::string* err) {
  std::ifstream f(fs::u8path(path), std::ios::binary);
  if (!f) {
    if (err) *err = "图片文件不存在或无法读取";
    return {};
  }
  std::vector<char> bytes((std::istreambuf_iterator<char>(f)),
                          std::istreambuf_iterator<char>());
  if (bytes.empty()) {
    if (err) *err = "图片文件为空";
    return {};
  }
  cv::Mat img = cv::imdecode(
      cv::Mat(1, static_cast<int>(bytes.size()), CV_8UC1, bytes.data()),
      cv::IMREAD_COLOR);
  if (img.empty()) {
    if (err) *err = "图片解码失败";
    return {};
  }
  if (img.cols > max_width && img.cols > 0) {
    cv::Mat small;
    cv::resize(img, small, cv::Size(max_width, int(img.rows * max_width * 1.0 / img.cols)));
    img = small;
  }
  std::vector<uchar> buf;
  cv::imencode(".jpg", img, buf, {cv::IMWRITE_JPEG_QUALITY, 85});
  return base64_encode(buf.data(), buf.size());
}

}  // namespace

// 构造 Ui：WebView2 宿主与托盘界面类，负责本地资源映射与双向消息桥接
Ui::Ui(App* app) : app_(app) {}

// 释放 Ui 持有的资源
Ui::~Ui() { destroy(); }

// 返回界面资源目录
std::wstring Ui::ui_dir() const {
  return to_wide(join_path(app_dir(), "resources\\ui"));
}

// 返回 WebView2 用户数据目录
std::wstring Ui::user_data_dir() const {
  const char* local = std::getenv("LOCALAPPDATA");
  std::string base = local ? local : app_dir();
  return to_wide(join_path(join_path(base, "PresenceLock"), "WebView2"));
}

// 创建 WinRT 设备枚举/采集对象
bool Ui::create(HINSTANCE inst, int show_cmd) {
  inst_ = inst;
  show_cmd_ = show_cmd;
  dark_ = is_dark_theme();

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = wndproc;
  wc.hInstance = inst;
  wc.lpszClassName = L"PLNativeMain";
  wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  wc.hIcon = load_app_icon(inst);
  RegisterClassExW(&wc);

  hwnd_ = CreateWindowExW(0, L"PLNativeMain", L"PresenceLock",
                          WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                          980, 740, nullptr, nullptr, inst, this);
  if (!hwnd_) return false;

  // 订阅 WTS 会话锁定/解锁事件（锁屏时权威信号，避免仅靠桌面名误判）
  if (!WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION))
    log_warn("WTS 会话通知注册失败，改用输入桌面检测锁屏");

  // 托盘图标（与 Electron 版一致：关闭窗口隐藏到托盘，监控继续）
  taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");
  tray_.cbSize = sizeof(tray_);
  tray_.hWnd = hwnd_;
  tray_.uID = 1;
  tray_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  tray_.uCallbackMessage = WM_TRAY;
  tray_.hIcon = load_app_icon(inst);
  wcscpy_s(tray_.szTip, L"PresenceLock");
  add_tray_icon();

  init_webview();
  if (show_cmd != SW_HIDE) ShowWindow(hwnd_, show_cmd);
  UpdateWindow(hwnd_);
  return true;
}

// 初始化 WebView2 环境、宿主与本地资源映射
void Ui::init_webview() {
  std::wstring data_dir = user_data_dir();
  fs::create_directories(fs::u8path(to_utf8(data_dir)));
  HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, data_dir.c_str(), nullptr,
      Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [this](HRESULT h, ICoreWebView2Environment* e) -> HRESULT {
            if (FAILED(h) || !e) {
              log_warn("WebView2 环境创建失败 hr=" + std::to_string((long)h));
              MessageBoxW(hwnd_,
                          L"未能初始化 WebView2 运行时。请安装 Microsoft Edge WebView2 Evergreen Runtime 后重试。",
                          L"PresenceLock", MB_OK | MB_ICONERROR);
              return S_OK;
            }
            env_ = e;
            env_->CreateCoreWebView2Controller(
                hwnd_,
                Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                    [this](HRESULT ch, ICoreWebView2Controller* c) -> HRESULT {
                      if (FAILED(ch) || !c) {
                        log_warn("WebView2 控制器创建失败 hr=" + std::to_string((long)ch));
                        return S_OK;
                      }
                      controller_ = c;
                      ICoreWebView2* wv = nullptr;
                      if (FAILED(controller_->get_CoreWebView2(&wv)) || !wv) return S_OK;
                      webview_ = wv;
                      wv->Release();

                      controller_->put_IsVisible(TRUE);
                      Microsoft::WRL::ComPtr<ICoreWebView2Settings> settings;
                      if (SUCCEEDED(webview_->get_Settings(&settings)) && settings)
                        settings->put_IsWebMessageEnabled(TRUE);
                      webview_->add_NavigationCompleted(
                          Microsoft::WRL::Callback<ICoreWebView2NavigationCompletedEventHandler>(
                              [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* a) -> HRESULT {
                                BOOL ok = FALSE;
                                COREWEBVIEW2_WEB_ERROR_STATUS st = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
                                if (a) { a->get_IsSuccess(&ok); a->get_WebErrorStatus(&st); }
                                if (!ok) {
                                  log_warn("WebView2 页面导航失败 err=" + std::to_string((int)st));
                                  return S_OK;
                                }
                                log_info("WebView2 页面导航完成");
                                // 兜底：若文档创建时注入失败，这里再注入一次（脚本幂等）
                                webview_->ExecuteScript(
                                    kBridgeScript,
                                    Microsoft::WRL::Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                                        [](HRESULT hr, LPCWSTR) -> HRESULT {
                                          if (FAILED(hr))
                                            log_warn("WebView2 兜底注入执行失败 hr=" + std::to_string((long)hr));
                                          return S_OK;
                                        }).Get());
                                webview_ready_ = true;
                                push_theme();
                                // 导航完成后补发 hello，确保设备列表送达前端
                                hello_sent_ = false;
                                apply_state(state_);
                                return S_OK;
                              }).Get(), nullptr);
                      webview_->add_WebMessageReceived(
                          Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                              [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args)
                                  -> HRESULT {
                                LPWSTR text = nullptr;
                                HRESULT gr = args->TryGetWebMessageAsString(&text);
                                if (SUCCEEDED(gr) && text) {
                                  on_web_message(text);
                                  CoTaskMemFree(text);
                                } else {
                                  log_warn("WebView2 收到 WebMessage 但读取失败 hr=" + std::to_string((long)gr));
                                }
                                return S_OK;
                              }).Get(),
                          &msg_token_);

                      Microsoft::WRL::ComPtr<ICoreWebView2_3> wv3;
                      if (SUCCEEDED(webview_.As(&wv3))) {
                        wv3->SetVirtualHostNameToFolderMapping(
                            L"presencelock.local", ui_dir().c_str(),
                            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                      }
                      RECT rc{};
                      GetClientRect(hwnd_, &rc);
                      controller_->put_Bounds(rc);
                      // 等桥接脚本注册完成后再导航，保证 window.pl 先于页面脚本就绪
                      webview_->AddScriptToExecuteOnDocumentCreated(
                          kBridgeScript,
                          Microsoft::WRL::Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
                              [this](HRESULT hr, PCWSTR) -> HRESULT {
                                if (FAILED(hr))
                                  log_warn("WebView2 桥接脚本注入失败 hr=" + std::to_string((long)hr) + "，改用导航后兜底注入");
                                else
                                  log_info("WebView2 桥接脚本已注册");
                                webview_->Navigate(L"https://presencelock.local/index.html");
                                return S_OK;
                              }).Get());
                      return S_OK;
                    }).Get());
            return S_OK;
          }).Get());
  if (FAILED(hr)) {
    log_warn("CreateCoreWebView2EnvironmentWithOptions 失败 hr=" + std::to_string((long)hr));
    MessageBoxW(hwnd_, L"无法启动 WebView2，请检查是否安装 Evergreen Runtime。",
                L"PresenceLock", MB_OK | MB_ICONERROR);
  }
}

// 向 WebView2 页面投递 JSON 消息
void Ui::post_json(const json& msg) {
  if (!webview_ || !webview_ready_) return;
  json envelope = {{"channel", "data"}, {"data", msg}};
  std::wstring js = to_wide(envelope.dump(-1, ' ', false, json::error_handler_t::replace));
  HRESULT hr = webview_->PostWebMessageAsJson(js.c_str());
  if (FAILED(hr)) log_warn("PostWebMessageAsJson(data) 失败 hr=" + std::to_string((long)hr));
}

// 向前端推送当前系统主题
void Ui::push_theme() {
  if (!webview_ || !webview_ready_) return;
  json env = {{"channel", "theme"}, {"data", {{"dark", dark_}}}};
  HRESULT hr = webview_->PostWebMessageAsJson(to_wide(env.dump()).c_str());
  if (FAILED(hr)) log_warn("PostWebMessageAsJson(theme) 失败 hr=" + std::to_string((long)hr));
}

// 向前端推送初始设备信息（摄像头、显卡、版本）
// 序列化摄像头列表供前端下拉框使用
static json cameras_json(const std::vector<CameraInfo>& list) {
  json out = json::array();
  for (const auto& c : list) {
    out.push_back({{"index", c.index}, {"name", c.name},
                   {"hello_supported", c.hello_supported}});
  }
  return out;
}

void Ui::send_hello(const MonitorState& s) {
  json cameras = cameras_json(s.cameras);
  json gpus = json::array();
  for (const auto& a : list_gpu_adapters()) {
    gpus.push_back({{"name", a.name}, {"discrete", a.discrete}});
  }
  last_cameras_sig_ = cameras.dump();
  log_info("WebView2 推送 hello: cameras=" + std::to_string(cameras.size()) +
           " gpus=" + std::to_string(gpus.size()));
  post_json({{"type", "hello"},
             {"config", s.config},
             {"enabled", s.enabled},
             {"inspect", s.inspect},
             {"log_path", s.log_path},
             {"sample_dir", s.sample_dir},
             {"compute_backend", s.backend.empty() ? "ONNX Runtime" : s.backend},
             {"cameras", cameras},
             {"gpus", gpus}});
}

// 向前端推送首次运行引导 / 更新须知 / 模型下载进度消息（未就绪时先缓存）
void Ui::push_setup(const json& msg) {
  {
    std::lock_guard<std::mutex> lk(send_mu_);
    setup_queue_.push_back(msg);
  }
  flush_setup_queue();
}

// WebView2 就绪后按序推送缓存的引导/更新须知消息，避免启动竞态丢消息
void Ui::flush_setup_queue() {
  if (!webview_ready_) return;
  std::vector<json> pending;
  {
    std::lock_guard<std::mutex> lk(send_mu_);
    pending.swap(setup_queue_);
  }
  for (const auto& m : pending) post_json(m);
}

// 把最新状态应用到界面控件
void Ui::apply_state(const MonitorState& s) {
  state_ = s;
  // 记录最近一个用户使用的外部程序，供主界面「记住当前程序」使用
  {
    std::wstring wp, we;
    if (foreground_process(wp, we)) {
      std::string e = to_utf8(we);
      if (!is_shell_or_self(e)) {
        last_fg_exe_ = e;
        last_fg_path_ = to_utf8(wp);
      }
    }
  }
  if (!webview_ || !webview_ready_) return;

  if (!hello_sent_) {
    send_hello(s);
    hello_sent_ = true;
    last_config_sig_ = s.config.dump(-1, ' ', false, json::error_handler_t::replace);
  } else {
    std::string sig = s.config.dump(-1, ' ', false, json::error_handler_t::replace);
    if (sig != last_config_sig_) {
      last_config_sig_ = sig;
      post_json({{"type", "config"}, {"config", s.config},
                 {"enabled", s.enabled}, {"inspect", s.inspect}, {"debug", s.debug}});
    }
  }

  // 摄像头列表在 hello 之后才就绪时（例如首次引导完成后），增量推送刷新下拉框
  json cameras = cameras_json(s.cameras);
  std::string cam_sig = cameras.dump();
  if (hello_sent_ && cam_sig != last_cameras_sig_) {
    last_cameras_sig_ = cam_sig;
    log_info("摄像头列表已刷新：" + std::to_string(cameras.size()) + " 个设备");
    post_json({{"type", "cameras"}, {"cameras", cameras}});
  }

  post_json({{"type", "state"},
             {"data", {
                 {"enabled", s.enabled},
                 {"debug", s.debug},
                 {"inspect", s.inspect},
                 {"game_mode", s.game_mode},
                 {"stable", s.stable},
                 {"dimming", s.dimming},
                 {"camera", s.camera},
                 {"interval", s.interval},
                 {"timeout", s.timeout},
                 {"remaining", s.remaining},
                 {"elapsed", s.elapsed},
                 {"counts", s.counts},
                 {"gate", s.gate},
                 {"yolo_max_conf", s.yolo_max_conf},
                 {"fps", s.fps},
                 {"detect_ms", s.detect_ms},
                 {"camera_error", s.camera_error},
                 {"ir_active", s.ir_active},
                 {"ir_hit", s.ir_hit},
                 {"sample_stats", s.sample_stats},
                 {"update", s.update},
             }}});
  check_learn_result();
}

// 读取并推送异步学习结果
void Ui::check_learn_result() {
  if (state_.learn_result.is_null() || state_.learn_result.empty()) return;
  std::string sig = state_.learn_result.dump();
  if (sig == last_learn_sig_) return;
  last_learn_sig_ = sig;
  post_json({{"type", "learn"}, {"result", state_.learn_result}});
}

// 设置 画面
void Ui::set_frame(const cv::Mat& frame_bgr, const std::vector<Box>& boxes, bool debug) {
  if (!webview_ || !webview_ready_ || frame_bgr.empty()) return;
  double now = monotonic_sec();
  if (now - last_frame_ts_ < 0.075) return;
  last_frame_ts_ = now;

  cv::Mat vis = frame_bgr;
  if (debug && !boxes.empty()) {
    vis = frame_bgr.clone();
    auto color_of = [](const std::string& key) -> cv::Scalar {
      // BGR 配色，与旧版一致
      if (key == "YOLO") return {113, 204, 46};
      if (key == "FACE") return {52, 152, 219};
      if (key == "PROFILE") return {241, 196, 15};
      if (key == "UPPER") return {15, 196, 241};
      if (key == "BODY") return {160, 71, 211};
      return {0, 255, 0};
    };
    std::vector<Box> ordered = boxes;
    // 大框先画、小框后画，避免小框标签被覆盖
    std::stable_sort(ordered.begin(), ordered.end(), [](const Box& a, const Box& b) {
      return static_cast<long long>(a.w) * a.h > static_cast<long long>(b.w) * b.h;
    });
    for (const auto& b : ordered) {
      if (b.w <= 0 || b.h <= 0) continue;
      int x1 = std::max(0, b.x), y1 = std::max(0, b.y);
      int x2 = std::min(vis.cols - 1, b.x + b.w), y2 = std::min(vis.rows - 1, b.y + b.h);
      if (x2 <= x1 || y2 <= y1) continue;
      cv::Scalar c = color_of(b.key);
      cv::rectangle(vis, cv::Point(x1, y1), cv::Point(x2, y2), c, 2);
      const int label_h = 18;
      int ty = std::max(0, y1 - label_h);
      int tag_w = std::min(vis.cols - x1, 12 * static_cast<int>(b.key.size()) + 8);
      cv::rectangle(vis, cv::Point(x1, ty), cv::Point(x1 + tag_w, ty + label_h), c, -1);
      cv::putText(vis, b.key, cv::Point(x1 + 4, ty + 13), cv::FONT_HERSHEY_SIMPLEX,
                  0.42, cv::Scalar(20, 20, 20), 1, cv::LINE_AA);
    }
  }

  std::vector<uchar> buf;
  try {
    cv::imencode(".jpg", vis, buf, {cv::IMWRITE_JPEG_QUALITY, 78});
  } catch (...) {
    return;
  }
  std::string b64 = base64_encode(buf.data(), buf.size());
  json msg = {{"channel", "data"},
              {"data", {{"type", "frame"}, {"data", b64}}}};
  // WebView2 接口必须从创建它的 UI 线程调用；监控线程直接 PostWebMessageAsJson 会被丢弃
  auto* js = new std::wstring(
      to_wide(msg.dump(-1, ' ', false, json::error_handler_t::replace)));
  if (!hwnd_ || !IsWindow(hwnd_) ||
      !PostMessageW(hwnd_, WM_APP_FRAME, reinterpret_cast<WPARAM>(js), 0))
    delete js;
}

// 向前端推送学习进度
void Ui::set_learning_progress(int done, int total) {
  post_json({{"type", "learn_progress"}, {"done", done}, {"total", total}});
}

// 显示关于信息或打开相关内容
void Ui::show_about() {}
// 重新枚举本机摄像头设备
void Ui::refresh_camera_list(const MonitorState&) {}
// 刷新留样列表并推送给前端
void Ui::refresh_sample_list(const MonitorState&) {}

// 组装留样复核所需的 JSON 数据（list 列表、thumb 原图/检测框图、label 标注）
json Ui::review_payload(const std::string& action, const std::string& sample,
                        const std::string& label, const std::string& view) const {
  json out = {{"type", "review"}};
  double iw = state_.config.value("sample_truth_window",
                                  state_.config.value("input_window", 2.0));
  if (action == "label") {
    app_->label_sample(sample, label);
    return out;
  }
  if (action == "thumb") {
    std::string base = basename_of(sample);
    // 按 view 选择原图或带检测框的标注图，兼容中文/空格路径
    std::string fname = base;
    if (view == "annot") {
      fname = (base.size() > 4 && base.substr(base.size() - 4) == ".jpg")
                  ? base.substr(0, base.size() - 4) + "_annot.jpg"
                  : base + "_annot.jpg";
    }
    std::string err;
    out["thumb"] = read_image_thumb(join_path(state_.sample_dir, fname), 480, &err);
    out["raw"] = base;
    out["view"] = view == "annot" ? "annot" : "raw";
    if (!err.empty()) out["thumb_error"] = err;
    // 附带该条留样的采集元数据与当前复核标签，便于逐张核对
    for (const auto& it : read_samples(state_.sample_dir, iw)) {
      if (it.raw == base) {
        out["meta"] = it.meta;
        out["sample_label"] = it.label;
        break;
      }
    }
    return out;
  }
  // list：按 samples.jsonl 读取真实留样条目，与统计和学习共用同一份数据与标签
  json items = json::array();
  for (const auto& it : read_samples(state_.sample_dir, iw)) {
    items.push_back({
        {"raw", it.raw},
        {"time", it.meta.value("time", it.raw)},
        {"gate", it.meta.value("gate", "")},
        {"label", it.label},
        {"annot", it.meta.value("annotated", "")},
    });
  }
  out["items"] = items;
  return out;
}

// 回复一次前端 invoke 调用
void Ui::reply(int id, const json& result) {
  if (!webview_ || !webview_ready_) return;
  json msg = {{"channel", "reply"}, {"id", id}, {"result", result}};
  HRESULT hr = webview_->PostWebMessageAsJson(
      to_wide(msg.dump(-1, ' ', false, json::error_handler_t::replace)).c_str());
  if (FAILED(hr)) log_warn("PostWebMessageAsJson(reply) 失败 hr=" + std::to_string((long)hr));
}

// 处理来自前端的异步 invoke 请求并回复结果
void Ui::on_invoke(int id, const std::string& method, const json& arg) {
  try {
  (void)arg;
  if (method == "info") {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    reply(id, {{"version", state_.version},
               {"flavor", "WebView2"},
               {"isDev", false},
               {"logPath", state_.log_path},
               {"isAutostart", reg_autostart()},
               {"exePath", to_utf8(std::wstring(exe))},
               {"sampleDir", state_.sample_dir},
               {"dark", dark_}});
  } else if (method == "setAutostart") {
    bool want = arg.is_boolean() ? arg.get<bool>()
              : (arg.is_object() ? arg.value("value", false) : false);
    bool ok = reg_set_autostart(want);
    reply(id, {{"ok", ok}, {"openAtLogin", reg_autostart()}});
  } else if (method == "openDir") {
    app_->open_dir(arg.is_string() ? arg.get<std::string>() : "samples");
    reply(id, {{"ok", true}});
  } else if (method == "openUrl") {
    // 仅允许打开 http/https 链接，避免被前端误用启动本地命令
    std::string url = arg.is_string() ? arg.get<std::string>() : arg.value("url", "");
    bool ok = false;
    if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) {
      HINSTANCE r = ShellExecuteW(hwnd_, L"open", to_wide(url).c_str(),
                                  nullptr, nullptr, SW_SHOWNORMAL);
      ok = reinterpret_cast<INT_PTR>(r) > 32;
    }
    reply(id, {{"ok", ok}});
  } else if (method == "modelManager") {
    reply(id, app_->model_manager_data());
  } else if (method == "saveModels") {
    json models = arg.is_object() && arg.contains("models") && arg["models"].is_array()
                      ? arg["models"] : json::array();
    reply(id, app_->save_model_selection(models));
  } else if (method == "foregroundProcess") {
    std::string exe, path;
    bool ok = recent_foreign_process(last_fg_exe_, last_fg_path_, exe, path);
    reply(id, {{"ok", ok}, {"exe", exe}, {"path", path}});
  } else if (method == "pickExe") {
    wchar_t file[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"可执行程序 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    bool ok = GetOpenFileNameW(&ofn) != FALSE;
    reply(id, {{"ok", ok}, {"path", ok ? to_utf8(std::wstring(file)) : ""}});
  } else if (method == "recentProcesses") {
    sample_recent_processes();
    json arr = json::array();
    for (size_t i = 0; i < recent_procs_.size() && i < 24; ++i) {
      const auto& p = recent_procs_[i];
      arr.push_back({{"exe", p.exe}, {"path", p.path}, {"name", p.name},
                     {"lastSeen", p.last_seen}});
    }
    reply(id, {{"ok", true}, {"processes", arr}});
  } else if (method == "confirm") {
    int total = arg.value("total", 0);
    std::wstring msg = L"确定清除全部 " + std::to_wstring(total) +
        L" 组留样吗？\n\n将删除样本目录中的留样图片、samples.jsonl 与复核标注 reviews.json；"
        L"日志与配置不受影响。此操作不可撤销。";
    int r = MessageBoxW(hwnd_, msg.c_str(), L"清除留样", MB_OKCANCEL | MB_ICONWARNING);
    reply(id, r == IDOK);
  } else if (method == "askKeepSamples") {
    int total = arg.value("total", 0);
    std::wstring msg = L"已应用推荐参数并写回 config.json，共 " + std::to_wstring(total) +
        L" 组留样。\n\n是否保留这些留样？\n\n"
        L"「是」：保留留样与复核标注，方便后续继续学习；\n"
        L"「否」：清除留样图片、samples.jsonl 与 reviews.json（日志与配置不受影响，不可撤销）。";
    int r = MessageBoxW(hwnd_, msg.c_str(), L"应用推荐参数", MB_YESNO | MB_ICONQUESTION);
    reply(id, r == IDYES);
  } else if (method == "restartDialog") {
    // 必需重启场景：仅提供「确定」按钮，由前端紧接着调用 restart()
    std::wstring msg = to_wide(arg.value("message",
        "需要重启程序才能应用新的模型配置。点击下方按钮立即重启，重启期间存在检测会短暂暂停。"));
    std::wstring title = to_wide(arg.value("title", "需要重启以应用模型配置"));
    MessageBoxW(hwnd_, msg.c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION);
    reply(id, true);
  } else if (method == "restart") {
    reply(id, {{"ok", true}});
    app_->restart();
  } else if (method == "checkUpdate") {  // 关于页手动触发一次更新检查
    reply(id, {{"ok", true}});
    app_->check_update(true);
  } else if (method == "applyUpdate") {
    reply(id, {{"ok", true}});
    app_->apply_update();
  } else if (method == "quit") {
    reply(id, {{"ok", true}});
    app_->quit();
  } else {
    reply(id, {{"ok", false}});
  }
  } catch (const std::exception& e) {
    log_warn("WebView2 invoke 异常: " + std::string(e.what()));
    reply(id, {{"ok", false}});
  }
}

// 处理来自前端的 window.pl.send 命令
void Ui::on_cmd(const json& cmd) {
  try {
  if (!cmd.is_object() || !cmd.contains("cmd")) return;
  std::string c = cmd["cmd"].get<std::string>();
  if (c == "__bridge_ready") {
    log_info("WebView2 前端桥接已就绪");
    flush_setup_queue();
    return;
  }
  if (c == "__ui_ready") {  // 前端脚本加载完毕，此时推送 hello 与初始状态
    log_info("WebView2 页面初始化完成，等待导航完成后推送 hello");
    flush_setup_queue();
    return;
  }
  if (c == "set_enabled") {
    app_->set_enabled(cmd.value("value", false));
  } else if (c == "set_debug") {
    app_->set_debug(cmd.value("value", false));
  } else if (c == "set_inspect") {
    app_->set_inspect(cmd.value("value", false));
  } else if (c == "set_config") {
    if (cmd.contains("patch") && cmd["patch"].is_object()) app_->set_config(cmd["patch"]);
  } else if (c == "learn") {
    app_->start_learn();
  } else if (c == "apply") {
    app_->apply_recommendation(cmd.value("yolo_conf", 0.5), cmd.value("min_neighbors", 3));
  } else if (c == "review") {
    post_json(review_payload(cmd.value("action", "list"),
                             cmd.value("sample", ""), cmd.value("label", ""),
                             cmd.value("view", "raw")));
  } else if (c == "finishOnboarding") {
    app_->finish_onboarding(cmd.contains("models") ? cmd["models"] : json::array());
  } else if (c == "ackWhatsNew") {
    app_->ack_whats_new();
  } else if (c == "showWhatsNew") {
    app_->show_whats_new();
  } else if (c == "sample_stats") {
    post_json({{"type", "state"}, {"data", {
        {"enabled", state_.enabled}, {"debug", state_.debug},
        {"inspect", state_.inspect}, {"sample_stats", sample_stats(state_.sample_dir, state_.config.value("input_window", 2.0))},
    }}});
  } else if (c == "clear_samples") {
    int removed = 0;
    std::error_code ec;
    if (fs::exists(fs::u8path(state_.sample_dir), ec)) {
      for (const auto& e : fs::directory_iterator(fs::u8path(state_.sample_dir), ec)) {
        if (!ec) ++removed;
      }
    }
    app_->clear_samples();
    post_json({{"type", "cleared"}, {"ok", true}, {"removed", removed}});
  } else {
    log_warn("WebView2 未知命令: " + c);
  }
  } catch (const std::exception& e) {
    log_warn("WebView2 cmd 异常: " + std::string(e.what()));
  }
}

// 解析 WebView2 发来的 JSON 消息并分发
void Ui::on_web_message(const std::wstring& text) {
  std::string raw = to_utf8(text);
  log_info("WebView2 收到前端消息: " + raw.substr(0, 200));
  json msg = json::parse(raw, nullptr, false);
  if (msg.is_discarded() || !msg.is_object()) return;
  std::string ch = msg.value("channel", "");
  if (ch == "cmd") {
    on_cmd(msg["data"]);
  } else if (ch == "invoke") {
    on_invoke(msg.value("id", 0), msg.value("method", ""),
              msg.contains("arg") ? msg["arg"] : json());
  }
}

// 采样最近运行的前台程序
void Ui::sample_recent_processes() {
  double now = monotonic_sec();
  if (now - last_proc_sample_ < 1.0 && !recent_procs_.empty()) return;
  last_proc_sample_ = now;

  std::function<void(const std::string&, const std::string&)> add =
      [&](const std::string& path, const std::string& exe) {
        if (exe.empty() || is_shell_or_self(exe) || is_background_noise(exe)) return;
        std::string low = to_lower(exe);
        for (auto& p : recent_procs_) {
          if (to_lower(p.exe) == low) {
            p.last_seen = now;
            if (path.size() >= p.path.size()) p.path = path;
            return;
          }
        }
        std::string name = exe;
        auto dot = name.rfind('.');
        if (dot != std::string::npos) name = name.substr(0, dot);
        recent_procs_.push_back({exe, path, name, now});
      };

  std::wstring wp, we;
  if (foreground_process(wp, we)) add(to_utf8(wp), to_utf8(we));

  EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
    if (!IsWindowVisible(hwnd)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return TRUE;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return TRUE;
    wchar_t buf[1024]{};
    DWORD sz = 1024;
    if (QueryFullProcessImageNameW(h, 0, buf, &sz) && sz > 0) {
      std::string path = to_utf8(std::wstring(buf, sz));
      size_t slash = path.find_last_of("\\/");
      std::string exe = slash == std::string::npos ? path : path.substr(slash + 1);
      (*reinterpret_cast<std::function<void(const std::string&, const std::string&)>*>(lp))(path, exe);
    }
    CloseHandle(h);
    return TRUE;
  }, reinterpret_cast<LPARAM>(&add));

  std::sort(recent_procs_.begin(), recent_procs_.end(),
            [](const RecentProc& a, const RecentProc& b) { return a.last_seen > b.last_seen; });
  if (recent_procs_.size() > 40) recent_procs_.resize(40);
}

// 弹出托盘右键菜单
void Ui::show_tray_menu() {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, L"打开主界面");
  auto snap = app_->state_snapshot();
  AppendMenuW(menu, MF_STRING, ID_TRAY_ENABLE,
              snap.enabled ? L"关闭存在检测" : L"开启存在检测");
  bool game_forced = snap.config.value("game_mode", "auto") == "always";
  AppendMenuW(menu, MF_STRING, ID_TRAY_GAME,
              game_forced ? L"关闭游戏模式" : L"开启游戏模式");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, ID_TRAY_QUIT, L"退出");
  POINT pt{};
  GetCursorPos(&pt);
  SetForegroundWindow(hwnd_);
  int sel = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                           pt.x, pt.y, 0, hwnd_, nullptr);
  DestroyMenu(menu);
  if (sel == ID_TRAY_OPEN) {
    show_window();
  } else if (sel == ID_TRAY_ENABLE) {
    bool en = !app_->state_snapshot().enabled;
    app_->set_enabled(en);
    post_json({{"type", "enabled"}, {"value", en}});
  } else if (sel == ID_TRAY_GAME) {
    std::string next = game_forced ? "auto" : "always";
    app_->set_config({{"game_mode", next}});
    post_json({{"type", "config"}, {"config", app_->state_snapshot().config},
               {"enabled", app_->state_snapshot().enabled},
               {"inspect", app_->state_snapshot().inspect},
               {"debug", app_->state_snapshot().debug}});
  } else if (sel == ID_TRAY_QUIT) {
    app_->quit();
  }
}

// 显示并激活主窗口
void Ui::show_window() {
  ShowWindow(hwnd_, SW_RESTORE);
  SetForegroundWindow(hwnd_);
}

// 向任务栏通知区域注册托盘图标
void Ui::add_tray_icon() {
  if (!tray_.hIcon) tray_.hIcon = load_app_icon(inst_);
  BOOL ok = Shell_NotifyIconW(NIM_ADD, &tray_);
  if (!ok) {
    // 资源管理器尚未完全就绪时，先删除残留再添加一次
    Shell_NotifyIconW(NIM_DELETE, &tray_);
    ok = Shell_NotifyIconW(NIM_ADD, &tray_);
  }
  tray_added_ = (ok != FALSE);
  if (tray_added_) log_info("托盘图标已注册");
  else log_warn("托盘图标注册失败 err=" + std::to_string(GetLastError()));
}

// 主窗口过程：处理托盘、WebView2 帧投递与系统消息
LRESULT CALLBACK Ui::wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Ui* self = reinterpret_cast<Ui*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = reinterpret_cast<Ui*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
  }
  if (self) return self->handle(hwnd, msg, wp, lp);
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// 处理 Win32 窗口消息或异步完成通知
LRESULT Ui::handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  // 资源管理器重启后重建托盘图标
  if (taskbar_created_msg_ && msg == taskbar_created_msg_) {
    add_tray_icon();
    return 0;
  }
  switch (msg) {
    case WM_CREATE: {
      RECT rc{};
      GetWindowRect(hwnd, &rc);
      LONG w = std::max<LONG>(860, rc.right - rc.left);
      LONG h = std::max<LONG>(620, rc.bottom - rc.top);
      MONITORINFO mi{};
      mi.cbSize = sizeof(mi);
      if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
        w = std::min(w, mi.rcWork.right - mi.rcWork.left);
        h = std::min(h, mi.rcWork.bottom - mi.rcWork.top);
      }
      SetWindowPos(hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER);
      return 0;
    }
    case WM_SIZE:
      if (controller_) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        controller_->put_Bounds(rc);
      }
      return 0;
    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
      mmi->ptMinTrackSize = {860, 620};
      return 0;
    }
    case WM_APP_STATE: {
      auto* p = reinterpret_cast<MonitorState*>(wp);
      if (p) {
        apply_state(*p);
        delete p;
      }
      sample_recent_processes();
      return 0;
    }
    case WM_APP_FRAME: {
      auto* js = reinterpret_cast<std::wstring*>(wp);
      if (js) {
        if (webview_) {
          HRESULT hr = webview_->PostWebMessageAsJson(js->c_str());
          if (FAILED(hr))
            log_warn("WebView2 推送画面帧失败 hr=" + std::to_string((long)hr));
        }
        delete js;
      }
      return 0;
    }
    case WM_TRAY:
      if (LOWORD(lp) == WM_RBUTTONUP) show_tray_menu();
      else if (LOWORD(lp) == WM_LBUTTONDBLCLK) show_window();
      return 0;
    case WM_WTSSESSION_CHANGE:
      if (wp == WTS_SESSION_LOCK) {
        set_wts_session_locked(true);
        log_info("收到 WTS 会话锁定通知");
      } else if (wp == WTS_SESSION_UNLOCK) {
        set_wts_session_locked(false);
        log_info("收到 WTS 会话解锁通知");
      }
      return 0;
    case WM_CLOSE:
      app_->set_debug(false);
      post_json({{"type", "debug"}, {"value", false}});
      ShowWindow(hwnd, SW_HIDE);
      return 0;
    case WM_DESTROY:
      WTSUnRegisterSessionNotification(hwnd);
      if (tray_added_) {
        Shell_NotifyIconW(NIM_DELETE, &tray_);
        tray_added_ = false;
      }
      return 0;
    default:
      return DefWindowProcW(hwnd, msg, wp, lp);
  }
}

// 运行 Win32 消息循环
void Ui::run_message_loop() {
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

// 释放 WinRT 对象与异步任务
void Ui::destroy() {
  if (webview_ && !msg_token_.value) {
    webview_->remove_WebMessageReceived(msg_token_);
    msg_token_.value = 0;
  }
  if (controller_) {
    controller_->Close();
    controller_.Reset();
  }
  webview_.Reset();
  env_.Reset();
  if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
  hwnd_ = nullptr;
}

}  // namespace pl
