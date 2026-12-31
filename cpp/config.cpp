// PresenceLock 2.1.29 · Native — 配置实现：config.json 读写与默认值、显卡/摄像头枚举、游戏进程识别与程序清单规则匹配
// 文件：config.cpp（由 build_native.py / MSVC x64 编译）

#include "config.h"
#include "gpu.h"
#include "models.h"
#include "update.h"
#include <cwctype>
#include <dshow.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>
#include <tlhelp32.h>
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

namespace pl {

namespace {
// 默认配置：首次运行引导完成前的初始值；模型清单以程序适配版本为准
json default_config() {
  return json{
      {"camera", "3"},
      {"timeout", 30.0},
      {"interval", nullptr},
      {"yolo_conf", 0.5},
      {"min_neighbors", 3},
      {"detectors", {{"YOLO", true}, {"FACE", true}, {"PROFILE", true},
                     {"UPPER", true}, {"BODY", false}, {"POSE", false}}},
      {"model_preset", "balanced"},
      {"face_model", "yunet"},
      {"inspect", false},
      {"no_preview", false},
      {"dry_run", false},
      {"debug", false},
      {"input_window", 2.0},
      {"sample_truth_window", 2.0},
      {"samples", true},
      {"sample_dir", ""},
      {"enabled", true},
      {"autostart", false},
      {"autostart_delay", false},
      {"startup_delay", 0},
      {"use_ir", false},
      {"auto_learn", false},
      {"auto_learn_every", 10},
      {"efficiency_mode", true},
      {"gpu_pref", 0},
      {"compute_device", "auto"},
      {"core_model", "yolov8n"},
      // 各推理设备分别记忆的核心人体模型：切换设备时自动沿用该设备上次选择的核心
      {"device_core_models", {{"dgpu", "yolov8s"}, {"igpu", "yolov8n"}, {"cpu", "yolov8n"}}},
      {"installed_models", json::array()},
      {"model_paths", json::object()},
      // 首次运行引导与更新差异追踪（模型版本以程序适配清单为准）
      {"onboarding_done", false},
      {"last_seen_version", ""},
      {"model_catalog_version", ""},
      {"model_versions", json::object()},
      {"dim_seconds", 3.0},
      {"full_speed", false},
      {"game_mode", "auto"},
      {"process_rules", json::array()},
      {"auto_update", true},
      {"update_check_hours", 12},
      {"update_last_check", 0.0},
      {"update_proxy", ""},
      {"update_source", "auto"},
      {"update_repo", UPDATE_REPO},
      {"update_gitee_repo", UPDATE_GITEE_REPO},
      {"update_check_url", ""},
      {"update_api_base", ""},
  };
}

// 安全读取配置字段：缺失、null 或类型不符时返回默认值
double num(const json& j, const char* k, double def) {
  if (!j.contains(k) || j[k].is_null()) return def;
  try { return j[k].get<double>(); } catch (...) { return def; }
}
int integer(const json& j, const char* k, int def) {
  if (!j.contains(k) || j[k].is_null()) return def;
  try { return j[k].get<int>(); } catch (...) { return def; }
}
bool boolean(const json& j, const char* k, bool def) {
  if (!j.contains(k) || j[k].is_null()) return def;
  try { return j[k].get<bool>(); } catch (...) { return def; }
}
std::string text(const json& j, const char* k, const std::string& def = "") {
  if (!j.contains(k) || j[k].is_null()) return def;
  try { return j[k].get<std::string>(); } catch (...) { return def; }
}

// 探测目录是否可写：创建目录并写入临时探针文件后删除
bool directory_writable(const std::string& dir) {
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  if (ec) return false;
  auto probe = join_path(dir, ".pl_write_test");
  std::ofstream f(fs::u8path(probe), std::ios::binary);
  if (!f) return false;
  f << "ok";
  f.close();
  fs::remove(fs::u8path(probe), ec);
  return true;
}

// 返回路径所在盘符根路径（如 E:\）
std::string root_of(const std::string& p) {
  std::wstring w = to_wide(p);
  wchar_t buf[MAX_PATH]{};
  if (GetVolumePathNameW(w.c_str(), buf, MAX_PATH)) return to_utf8(buf);
  return {};
}

}  // namespace

// 返回主程序所在目录（缓存一次）
std::string app_dir() {
  static std::string dir = [] {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf);
    auto pos = p.find_last_of(L"\\/");
    return to_utf8(pos == std::wstring::npos ? L"." : p.substr(0, pos));
  }();
  return dir;
}

// 定位 config.json：优先安装目录内 resources/backend，兼容旧版根目录位置
std::string config_path() {
  auto p = join_path(app_dir(), "resources\\backend\\config.json");
  if (file_exists(p)) return p;
  auto alt = join_path(app_dir(), "config.json");
  if (file_exists(alt)) return alt;
  auto dir = dirname_of(p);
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  return p;
}

// 判断路径是否位于移动介质或 U 盘，避免把留样写到会被拔掉的盘上
bool is_external_or_removable(const std::string& path) {
  auto root = root_of(path);
  if (root.size() < 2 || root[1] != ':') return true;
  int drive = toupper((unsigned char)root[0]) - 'A';
  UINT type = GetDriveTypeW(to_wide(root).c_str());
  if (type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_NO_ROOT_DIR) return true;
  // USB / 移动硬盘即使被识别为 DRIVE_FIXED，也通过 Storage 属性查询判断总线
  HANDLE h = CreateFileW(to_wide(root + "\\").c_str(), 0,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  struct STORAGE_PROPERTY_QUERY {
    DWORD PropertyId;
    DWORD QueryType;
    BYTE AdditionalParameters[1];
  } query{};
  query.PropertyId = 7;  // StorageDeviceProperty
  query.QueryType = 0;   // PropertyStandardQuery
  struct STORAGE_DEVICE_DESCRIPTOR {
    DWORD Version; DWORD Size; BYTE DeviceType; BYTE DeviceTypeModifier;
    BOOLEAN RemovableMedia; BOOLEAN CommandQueueing;
    DWORD VendorIdOffset; DWORD ProductIdOffset; DWORD ProductRevisionOffset;
    DWORD SerialNumberOffset; BYTE BusType; DWORD RawPropertiesLength;
    BYTE RawDeviceProperties[1];
  } desc{};
  DWORD got = 0;
  BOOL ok = DeviceIoControl(h, 0x002E4000 /*IOCTL_STORAGE_QUERY_PROPERTY*/,
                            &query, sizeof(query), &desc, sizeof(desc), &got, nullptr);
  CloseHandle(h);
  if (!ok) return false;
  // BusType: 7=USB, 11=SATA, 12=SVN, 17=NVMe, 0=Unknown
  return desc.BusType == 7;
}

// 按固定磁盘候选顺序选择留样目录，优先 E:/D: 下的 presence_lock_samples
std::string default_sample_dir() {
  char* env = nullptr;
  _dupenv_s(&env, nullptr, "USERPROFILE");
  std::string home = env ? env : "C:\\Users\\admin";
  if (env) free(env);
  std::vector<std::string> candidates = {
      "E:/presence_lock_samples",
      "D:/presence_lock_samples",
      join_path(home, "presence_lock_samples"),
  };
  for (auto& c : candidates) {
    if (!is_external_or_removable(c) && directory_writable(c)) return c;
  }
  return join_path(home, "presence_lock_samples");
}

// 校验用户配置的留样目录是否位于固定磁盘且可写
bool sample_dir_usable(const std::string& p) {
  if (p.empty()) return false;
  if (is_external_or_removable(p)) return false;
  return directory_writable(p);
}

// 读取摄像头设备编号（字符串形式）
std::string Config::camera() const { return text(data, "camera", "3"); }
// 读取推理设备偏好（dgpu/igpu/cpu/auto），与核心模型选择相互独立
std::string Config::compute_device() const {
  auto d = to_lower(text(data, "compute_device", "auto"));
  if (d == "dgpu" || d == "igpu" || d == "cpu" || d == "auto") return d;
  return "auto";
}
// 读取当前启用的核心模型规格键（yolov8s / yolov8n）
std::string Config::core_model() const {
  auto k = to_lower(text(data, "core_model", "yolov8n"));
  return (k == "yolov8s" || k == "yolov8n") ? k : "yolov8n";
}

// 读取检测组合预设名
std::string Config::model_preset() const {
  return to_lower(text(data, "model_preset", "balanced"));
}

// 读取人脸模型选择（yunet/scrfd）
std::string Config::face_model() const {
  auto f = to_lower(text(data, "face_model", "yunet"));
  return (f == "scrfd") ? "scrfd" : "yunet";
}
// 读取存在检测总开关
bool Config::enabled() const { return boolean(data, "enabled", true); }
// 读取观察模式开关
bool Config::inspect() const { return boolean(data, "inspect", false); }
// 读取红外辅助通道开关
bool Config::use_ir() const { return boolean(data, "use_ir", false); }
// 读取漏检留样开关
bool Config::samples() const { return boolean(data, "samples", true); }
// 读取效率模式开关
bool Config::efficiency_mode() const { return boolean(data, "efficiency_mode", true); }
// 读取全速模式开关
bool Config::full_speed() const { return boolean(data, "full_speed", false); }
// 读取游戏模式三态（auto/always/off）
std::string Config::game_mode() const {
  auto m = to_lower(text(data, "game_mode", "auto"));
  if (m == "always" || m == "off") return m;
  return "auto";
}
// 读取开机自启开关
bool Config::autostart() const { return boolean(data, "autostart", false); }
// 读取开机延迟启动开关
bool Config::autostart_delay() const { return boolean(data, "autostart_delay", false); }
// 读取自动学习开关
bool Config::auto_learn() const { return boolean(data, "auto_learn", false); }
// 读取自动更新开关
bool Config::auto_update() const { return boolean(data, "auto_update", true); }
// 读取自动更新检查间隔小时数
int Config::update_check_hours() const {
  return std::max(1, std::min(72, integer(data, "update_check_hours", 12)));
}
// 返回上次检查更新的时间戳
double Config::update_last_check() const { return num(data, "update_last_check", 0.0); }
// 读取更新代理地址
std::string Config::update_proxy() const { return trim(text(data, "update_proxy", "")); }
// 读取无人自动锁屏超时秒数
double Config::timeout() const { return std::max(1.0, num(data, "timeout", 30.0)); }
// 读取检测轮询间隔秒数
double Config::interval() const {
  if (!data.contains("interval") || data["interval"].is_null()) return 1.0;
  return std::max(0.0, num(data, "interval", 1.0));
}
// 读取 YOLO 置信度阈值
double Config::yolo_conf() const { return std::max(0.1, std::min(0.95, num(data, "yolo_conf", 0.5))); }
// 读取锁屏前亮度提醒提前秒数
double Config::dim_seconds() const { return std::max(1.0, std::min(15.0, num(data, "dim_seconds", 3.0))); }
// 读取键鼠输入宽限窗口秒数
double Config::input_window() const { return std::max(0.0, num(data, "input_window", 2.0)); }
// 采样当前输入活跃窗口
double Config::sample_truth_window() const {
  return std::max(0.0, num(data, "sample_truth_window", input_window()));
}
// 读取连续判定所需的最小命中次数
int Config::min_neighbors() const { return std::max(1, std::min(8, integer(data, "min_neighbors", 3))); }
// 启动 延迟
int Config::startup_delay() const { return std::max(0, std::min(300, integer(data, "startup_delay", 0))); }
// 读取自动学习触发间隔
int Config::auto_learn_every() const { return std::max(1, integer(data, "auto_learn_every", 10)); }
// 判断某个检测通道是否启用
bool Config::detector_enabled(const std::string& key) const {
  if (!data.contains("detectors") || !data["detectors"].is_object()) return false;
  return boolean(data["detectors"], key.c_str(), false);
}

// 读取已安装模型档位列表
std::vector<std::string> Config::installed_models() const {
  std::vector<std::string> out;
  if (!data.contains("installed_models") || !data["installed_models"].is_array()) return out;
  for (auto& v : data["installed_models"]) {
    if (v.is_string()) out.push_back(v.get<std::string>());
  }
  return out;
}

// 按模型键查找本地模型文件路径（与推理设备解耦）
std::string Config::model_path_for(const std::string& key) const {
  // 兼容旧调用传入 compute_device：统一映射到当前启用的核心模型
  std::string k = key;
  if (k.empty() || k == "auto" || k == "dgpu" || k == "igpu" || k == "cpu")
    k = core_model();
  const ModelSpec* spec = find_model_spec(k);
  std::vector<std::string> candidates;
  if (data.contains("model_paths") && data["model_paths"].is_object()) {
    const auto& mp = data["model_paths"];
    auto push_bound = [&](const std::string& name) {
      if (mp.contains(name) && mp[name].is_string()) {
        std::string v = mp[name].get<std::string>();
        if (!v.empty()) {
          std::replace(v.begin(), v.end(), '/', '\\');
          candidates.push_back(v);
        }
      }
    };
    push_bound(k);
    if (k != core_model()) push_bound(core_model());
  }
  // 配置未绑定或文件缺失时，退到该模型规格的默认相对路径
  if (spec) candidates.push_back(std::string("models\\") + spec->file);
  if (k != core_model()) candidates.push_back(std::string("models\\") + (core_model() == "yolov8s" ? "yolov8s.onnx" : "yolov8n.onnx"));

  std::vector<std::string> bases = {
      join_path(pl::app_dir(), "resources\\backend"),
      pl::app_dir(),
  };
  auto try_rel = [&](const std::string& r) -> std::string {
    if (r.empty()) return {};
    if (r.size() > 1 && r[1] == ':') return file_exists(r) ? r : "";
    for (auto& base : bases) {
      auto full = join_path(base, r);
      if (file_exists(full)) return full;
    }
    return {};
  };
  for (const auto& rel : candidates) {
    auto found = try_rel(rel);
    if (!found.empty()) return found;
  }
  return join_path(bases[0], candidates.empty() ? "models\\yolov8n.onnx" : candidates.front());
}

// 加载 ONNX 模型并初始化会话
Config Config::load() {
  Config c;
  c.path = config_path();
  c.data = default_config();
  bool migrated = false;
  if (file_exists(c.path)) {
    try {
      std::ifstream f(fs::u8path(c.path));
      json raw;
      f >> raw;
      if (raw.is_object()) {
        for (auto it = raw.begin(); it != raw.end(); ++it) {
          if (it.key() == "detectors" && it.value().is_object()) {
            for (auto d = it.value().begin(); d != it.value().end(); ++d) {
              if (c.data["detectors"].contains(d.key()) && d.value().is_boolean())
                c.data["detectors"][d.key()] = d.value().get<bool>();
            }
          } else if (c.data.contains(it.key())) {
            c.data[it.key()] = it.value();
          }
        }
        // 旧版配置迁移：已有已选模型但无首次引导标记的老用户，视为已完成首次引导，
        // 仅展示新版本须知，避免重复走首次安装引导
        if (!raw.contains("onboarding_done") && raw.contains("installed_models") &&
            raw["installed_models"].is_array() && !raw["installed_models"].empty()) {
          c.data["onboarding_done"] = true;
          if (!raw.contains("last_seen_version")) c.data["last_seen_version"] = "2.1.20";
        }
        // 旧版 gpu_pref 迁移
        if (!raw.contains("compute_device") && raw.contains("gpu_pref")) {
          int pref = integer(raw, "gpu_pref", 0);
          if (pref == 1) c.data["compute_device"] = "igpu";
          else if (pref == 2) c.data["compute_device"] = "dgpu";
        }
        std::string cd = to_lower(text(c.data, "compute_device", "auto"));
        if (cd != "auto" && cd != "dgpu" && cd != "igpu" && cd != "cpu") {
          int pref = integer(raw, "gpu_pref", 0);
          c.data["compute_device"] = pref == 1 ? "igpu" : (pref == 2 ? "dgpu" : "auto");
        }
        // 模型键迁移：旧版按设备命名的 dgpu/cpu/igpu 档位映射到按权重规格命名，
        // 与 compute_device 解耦；compute_device 保留用户原选择，仅做硬件可用性收敛。
        auto migrate_key = [](const std::string& k) -> std::string {
          if (k == "dgpu") return "yolov8s";
          if (k == "cpu" || k == "igpu") return "yolov8n";
          return k;
        };
        if (c.data.contains("installed_models") && c.data["installed_models"].is_array()) {
          json next = json::array();
          for (const auto& v : c.data["installed_models"]) {
            if (!v.is_string()) continue;
            std::string mk = migrate_key(v.get<std::string>());
            if (mk != v.get<std::string>()) migrated = true;
            if (std::find(next.begin(), next.end(), json(mk)) == next.end())
              next.push_back(mk);
          }
          c.data["installed_models"] = next;
        }
        for (const char* obj_key : {"model_paths", "model_versions"}) {
          if (!c.data.contains(obj_key) || !c.data[obj_key].is_object()) continue;
          json next = json::object();
          for (auto it = c.data[obj_key].begin(); it != c.data[obj_key].end(); ++it) {
            std::string mk = migrate_key(it.key());
            if (mk != it.key()) migrated = true;
            if (!next.contains(mk)) next[mk] = it.value();
          }
          c.data[obj_key] = next;
        }
        std::string cm = raw.contains("core_model")
                             ? to_lower(text(c.data, "core_model", ""))
                             : "";
        auto installed = c.installed_models();
        bool has_s = std::find(installed.begin(), installed.end(), "yolov8s") != installed.end();
        bool has_n = std::find(installed.begin(), installed.end(), "yolov8n") != installed.end();
        if (cm != "yolov8s" && cm != "yolov8n") {
          cm = (c.compute_device() == "dgpu" && has_s) || (has_s && !has_n)
                   ? "yolov8s" : "yolov8n";
          c.data["core_model"] = cm;
          migrated = true;
        }
        // 模型管理只管启用/停用（可同时启用多个核心模型），实际推理用哪个核心由控制台决定；
        // 这里只保证 core_model 合法，并与当前设备记忆的核心保持一致
        if (!c.data.contains("device_core_models") || !c.data["device_core_models"].is_object()) {
          c.data["device_core_models"] = default_config()["device_core_models"];
          migrated = true;
        }
        std::string dev = c.compute_device();
        // 旧配置首次建立映射：把当前实际核心记到当前设备名下，避免切换设备时被默认映射改写
        if (!raw.contains("device_core_models") && (dev == "dgpu" || dev == "igpu" || dev == "cpu") &&
            (cm == "yolov8s" || cm == "yolov8n")) {
          c.data["device_core_models"][dev] = cm;
          migrated = true;
        }
        if ((dev == "dgpu" || dev == "igpu" || dev == "cpu") &&
            c.data["device_core_models"].contains(dev) &&
            c.data["device_core_models"][dev].is_string()) {
          std::string mapped = to_lower(c.data["device_core_models"][dev].get<std::string>());
          bool usable = mapped == "yolov8s" || mapped == "yolov8n";
          if (usable && mapped != cm && raw.contains("device_core_models")) {
            c.data["core_model"] = mapped;
            migrated = true;
          }
        }
      }
    } catch (...) {
      log_warn("读取 config.json 失败，改用默认配置");
    }
  }
  auto sd = trim(text(c.data, "sample_dir", ""));
  if (!sample_dir_usable(sd)) {
    c.data["sample_dir"] = default_sample_dir();
    migrated = true;
  }
  if (migrated) c.save();
  c.sample_dir = text(c.data, "sample_dir");
  std::error_code ec;
  fs::create_directories(fs::u8path(c.sample_dir), ec);
  c.log_path = join_path(c.sample_dir, "presence_lock.log");
  return c;
}

// 把当前配置序列化写入 config.json
bool Config::save() {
  try {
    auto tmp = path + ".tmp";
    {
      std::ofstream f(fs::u8path(tmp), std::ios::binary);
      f << data.dump(2);
    }
    std::error_code ec;
    fs::rename(fs::u8path(tmp), fs::u8path(path), ec);
    if (ec) {
      fs::remove(fs::u8path(path), ec);
      fs::rename(fs::u8path(tmp), fs::u8path(path), ec);
    }
    return true;
  } catch (...) {
    return false;
  }
}

// 合并重叠候选框（NMS）
void Config::merge(const json& patch) {
  if (!patch.is_object()) return;
  for (auto it = patch.begin(); it != patch.end(); ++it) {
    if (it.key() == "detectors" && it.value().is_object() && data["detectors"].is_object()) {
      for (auto d = it.value().begin(); d != it.value().end(); ++d)
        if (data["detectors"].contains(d.key())) data["detectors"][d.key()] = d.value();
    } else if (data.contains(it.key())) {
      data[it.key()] = it.value();
    }
  }
}

// ---------------------------------------------------------------- 摄像头枚举
std::vector<std::pair<int, std::string>> list_camera_devices() {
  std::vector<std::pair<int, std::string>> out;
  ICreateDevEnum* dev_enum = nullptr;
  if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dev_enum)))) return out;
  IEnumMoniker* enumerator = nullptr;
  if (FAILED(dev_enum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &enumerator, 0)) ||
      !enumerator) { dev_enum->Release(); return out; }
  IMoniker* moniker = nullptr;
  int index = 0;
  while (enumerator->Next(1, &moniker, nullptr) == S_OK) {
    IPropertyBag* bag = nullptr;
    if (SUCCEEDED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag)))) {
      VARIANT var{};
      VariantInit(&var);
      if (SUCCEEDED(bag->Read(L"FriendlyName", &var, nullptr)) &&
          var.vt == VT_BSTR && var.bstrVal) {
        out.emplace_back(index, to_utf8(var.bstrVal));
        ++index;
      }
      VariantClear(&var);
      bag->Release();
    }
    moniker->Release();
    moniker = nullptr;
  }
  enumerator->Release();
  dev_enum->Release();
  return out;
}

std::optional<int> resolve_camera(const std::string& spec,
                                  const std::vector<std::pair<int, std::string>>& devices) {
  auto s = trim(spec);
  if (!s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return isdigit((unsigned char)c); })) {
    int n = std::stoi(s);
    // 旧配置里的摄像头编号可能已随设备变化而失效：回退到第一个可用设备
    if (!devices.empty() && std::none_of(devices.begin(), devices.end(),
                                         [n](const auto& d) { return d.first == n; }))
      return devices.front().first;
    return n;
  }
  auto low = to_lower(s);
  for (auto& [idx, name] : devices)
    if (low == to_lower(name)) return idx;
  for (auto& [idx, name] : devices)
    if (!low.empty() && to_lower(name).find(low) != std::string::npos) return idx;
  return std::nullopt;
}

namespace {
std::atomic<bool> g_wts_session_locked{false};
}  // namespace

void set_wts_session_locked(bool locked) {
  g_wts_session_locked.store(locked);
}

bool wts_session_locked() {
  return g_wts_session_locked.load();
}

bool is_workstation_locked() {
  HDESK h = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!h) return true;
  wchar_t buf[256]{};
  DWORD need = 0;
  BOOL ok = GetUserObjectInformationW(h, UOI_NAME, buf, sizeof(buf), &need);
  CloseDesktop(h);
  if (!ok) return true;
  return to_lower(to_utf8(buf)) != "default";
}

// 取当前前台进程完整路径与 exe 名（均转为小写）
bool foreground_process(std::wstring& path, std::wstring& exe) {
  HWND fg = GetForegroundWindow();
  if (!fg || fg == GetDesktopWindow() || !IsWindowVisible(fg)) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(fg, &pid);
  if (!pid) return false;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return false;
  wchar_t buf[1024]{};
  DWORD sz = 1024;
  BOOL ok = QueryFullProcessImageNameW(h, 0, buf, &sz);
  CloseHandle(h);
  if (!ok || sz == 0) return false;
  path.assign(buf, sz);
  std::transform(path.begin(), path.end(), path.begin(),
                 [](wchar_t c) { return (wchar_t)towlower(c); });
  size_t slash = path.find_last_of(L"\\/");
  exe = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
  return true;
}

namespace {

char lower_ascii(char c) {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

// 大小写不敏感的 * / ? 通配符匹配
bool wildcard_match_i(const std::string& text, const std::string& pattern) {
  size_t ti = 0, pi = 0, star = std::string::npos, match = 0;
  while (ti < text.size()) {
    if (pi < pattern.size() &&
        (pattern[pi] == '?' || lower_ascii(pattern[pi]) == lower_ascii(text[ti]))) {
      ++ti; ++pi;
    } else if (pi < pattern.size() && pattern[pi] == '*') {
      star = pi++;
      match = ti;
    } else if (star != std::string::npos) {
      pi = star + 1;
      ti = ++match;
    } else {
      return false;
    }
  }
  while (pi < pattern.size() && pattern[pi] == '*') ++pi;
  return pi == pattern.size();
}

}  // namespace

// 把路径与 exe 名称规整为小写、统一反斜杠，便于与规则匹配
std::pair<std::string, std::string> normalize_proc_pair(const std::string& path,
                                                        const std::string& exe) {
  std::string p = to_lower(path), e = to_lower(exe);
  std::replace(p.begin(), p.end(), '/', '\\');
  return {p, e};
}

// match 支持 exe 名精确匹配、路径片段、以 \ 结尾的目录前缀、以及 * / ? 通配符
bool match_rule_text(const std::string& p, const std::string& e, const std::string& raw) {
  std::string m = to_lower(raw);
  std::replace(m.begin(), m.end(), '/', '\\');
  size_t b = m.find_first_not_of(" \t\r\n");
  size_t t = m.find_last_not_of(" \t\r\n");
  if (b == std::string::npos) return false;
  m = m.substr(b, t - b + 1);
  if (m.empty()) return false;
  if (m.find('*') != std::string::npos || m.find('?') != std::string::npos) {
    if (m.find('\\') != std::string::npos) return wildcard_match_i(p, m);
    return wildcard_match_i(e, m) || wildcard_match_i(p, m);
  }
  if (m.find('\\') != std::string::npos) {
    if (m.back() == '\\') return p.rfind(m, 0) == 0;
    return p.find(m) != std::string::npos;
  }
  return e == m;
}

// 判断前台窗口是否独占全屏：无标题栏/边框且覆盖所在显示器整个区域
// 最大化窗口带标题栏且只覆盖工作区，不会被误判为全屏
bool is_foreground_fullscreen() {
  HWND fg = GetForegroundWindow();
  if (!fg || fg == GetDesktopWindow() || !IsWindowVisible(fg)) return false;
  LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
  if (style & (WS_CAPTION | WS_THICKFRAME | WS_DLGFRAME)) return false;
  RECT wr{};
  if (!GetWindowRect(fg, &wr)) return false;
  HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(mon, &mi)) return false;
  const RECT& mr = mi.rcMonitor;
  constexpr int kTolerance = 8;
  return wr.left <= mr.left + kTolerance && wr.top <= mr.top + kTolerance &&
         wr.right >= mr.right - kTolerance && wr.bottom >= mr.bottom - kTolerance;
}

// 枚举当前运行的进程（路径与 exe 名，统一小写），1 秒内复用缓存
void list_running_processes(std::vector<std::pair<std::string, std::string>>& out) {
  static std::vector<std::pair<std::string, std::string>> cache;
  static double cache_at = 0.0;
  double now = monotonic_sec();
  if (now - cache_at < 1.0) { out = cache; return; }
  cache_at = now;
  cache.clear();
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) { out = cache; return; }
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  if (Process32FirstW(snap, &pe)) {
    do {
      std::wstring exe(pe.szExeFile);
      if (exe.empty()) continue;
      std::wstring path = exe;
      HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
      if (h) {
        wchar_t buf[1024]{};
        DWORD sz = 1024;
        if (QueryFullProcessImageNameW(h, 0, buf, &sz) && sz > 0) path.assign(buf, sz);
        CloseHandle(h);
      }
      cache.push_back(normalize_proc_pair(to_utf8(path), to_utf8(exe)));
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  out = cache;
}

// 规则清单中是否存在「只要在运行就触发」的规则，用于按需枚举进程
bool has_running_trigger(const json& rules) {
  if (!rules.is_array()) return false;
  for (const auto& r : rules) {
    if (r.is_object() && to_lower(r.value("trigger", "focus")) == "running") return true;
  }
  return false;
}

// 规则清单中是否存在「必须全屏才触发」的规则，用于按需检测全屏状态
bool has_fullscreen_trigger(const json& rules) {
  if (!rules.is_array()) return false;
  for (const auto& r : rules) {
    if (r.is_object() && to_lower(r.value("trigger", "focus")) == "fullscreen") return true;
  }
  return false;
}

// 用户自定义游戏模式程序：action=pause 暂停指定范围；action=keep 保持检测（排除内置误判）
// trigger 决定命中条件：focus 只要前台焦点（缺省兼容旧规则）、fullscreen 必须全屏、running 只要在运行
// scope 仅对 pause 有意义：camera=停推理并释放摄像头，timer=冻结锁屏计时；缺省视为两者全选
RuleMatch evaluate_process_rules(const RuleContext& ctx, const json& rules) {
  RuleMatch out;
  if (!rules.is_array()) return out;
  const auto fg = normalize_proc_pair(ctx.fg_path, ctx.fg_exe);
  auto trigger_ok = [&](const json& r) -> bool {
    std::string trig = to_lower(r.value("trigger", "focus"));
    const std::string raw = r.value("match", "");
    if (trig == "running") {
      for (const auto& proc : ctx.running) {
        if (match_rule_text(proc.first, proc.second, raw)) return true;
      }
      return false;
    }
    if (!ctx.has_foreground) return false;
    if (trig == "fullscreen" && !ctx.fg_fullscreen) return false;
    return match_rule_text(fg.first, fg.second, raw);
  };
  auto scope_of = [](const json& r) -> std::pair<bool, bool> {
    if (!r.contains("scope") || !r["scope"].is_array()) return {true, true};
    bool cam = false, timer = false;
    for (const auto& s : r["scope"]) {
      if (!s.is_string()) continue;
      std::string v = to_lower(s.get<std::string>());
      if (v == "camera" || v == "infer" || v == "摄像头与推理") cam = true;
      if (v == "timer" || v == "lock" || v == "锁屏计时") timer = true;
    }
    if (!cam && !timer) return {true, true};
    return {cam, timer};
  };

  for (const auto& r : rules) {
    if (!r.is_object()) continue;
    if (r.value("action", "") == "keep" && trigger_ok(r)) {
      out.action = "keep";
      return out;
    }
  }
  for (const auto& r : rules) {
    if (!r.is_object()) continue;
    // 界面已简化为「程序清单」：缺省 action 即视为暂停检测；旧规则 action=pause 继续兼容
    if (r.value("action", "pause") == "keep") continue;
    if (trigger_ok(r)) {
      auto sc = scope_of(r);
      out.action = "pause";
      out.pause_camera |= sc.first;
      out.pause_timer |= sc.second;
    }
  }
  return out;
}

// 兼容仅前台焦点的旧调用（规则缺省 trigger=focus 时行为保持一致）
RuleMatch evaluate_process_rules(const std::string& path,
                                 const std::string& exe,
                                 const json& rules) {
  RuleContext ctx;
  if (!path.empty() || !exe.empty()) {
    ctx.has_foreground = true;
    ctx.fg_path = path;
    ctx.fg_exe = exe;
  }
  return evaluate_process_rules(ctx, rules);
}

std::string match_custom_process_rule(const std::string& path,
                                      const std::string& exe,
                                      const json& rules) {
  return evaluate_process_rules(path, exe, rules).action;
}

// 判断前台是否应进入游戏模式：用户游戏模式程序优先，再回退保守的内置识别
bool is_game_foreground(const json& rules) {
  std::wstring wp, we;
  if (!foreground_process(wp, we)) return false;
  std::string p = to_utf8(wp), e = to_utf8(we);
  RuleContext ctx;
  ctx.has_foreground = true;
  ctx.fg_path = p;
  ctx.fg_exe = e;
  ctx.fg_fullscreen = is_foreground_fullscreen();
  if (has_running_trigger(rules)) list_running_processes(ctx.running);
  RuleMatch rm = evaluate_process_rules(ctx, rules);
  if (rm.action == "keep") {
    static std::string last_keep;
    if (e != last_keep) {
      last_keep = e;
      log_info("游戏模式程序：保持检测（排除内置识别）" + e);
    }
    return false;
  }
  if (rm.action == "pause") {
    static std::string last_pause;
    if (e != last_pause) {
      last_pause = e;
      log_info("游戏模式程序：命中暂停规则 " + e +
               "（摄像头=" + (rm.pause_camera ? "停" : "开") +
               "，锁屏计时=" + (rm.pause_timer ? "冻结" : "正常") + "）");
    }
    return rm.pause_camera || rm.pause_timer;
  }

  return is_builtin_game_process(p, e);
}

// 保守的内置游戏识别（用户规则未命中时兜底）
bool is_builtin_game_process(const std::string& path, const std::string& exe) {
  std::wstring wp = to_wide(path), we = to_wide(exe);
  std::transform(wp.begin(), wp.end(), wp.begin(),
                 [](wchar_t c) { return (wchar_t)towlower(c); });
  std::transform(we.begin(), we.end(), we.begin(),
                 [](wchar_t c) { return (wchar_t)towlower(c); });
  static const wchar_t* kPlatformMarkers[] = {
      L"\\steam\\steamapps\\common\\", L"\\epic games\\", L"\\gog games\\",
      L"\\xboxgames\\", L"\\wegame\\", L"\\tencent games\\",
      L"\\battle.net\\", L"\\riot games\\", L"\\ubisoft\\", L"\\games\\",
  };
  static const wchar_t* kGameExes[] = {
      L"cs2.exe", L"csgo.exe", L"dota2.exe", L"leagueoflegends.exe",
      L"valorant-win64-shipping.exe", L"genshinimpact.exe", L"yuanshen.exe",
      L"starrail.exe", L"honkaiimpact3rd.exe", L"wow.exe", L"worldofwarcraft.exe",
      L"eldenring.exe", L"cyberpunk2077.exe", L"pubg.exe", L"apex_legends.exe",
      L"fortnite.exe", L"overwatch.exe", L"overwatch2.exe", L"gta5.exe",
      L"rdr2.exe", L"witcher3.exe", L"skyrimse.exe", L"fallout4.exe",
      L"blackdesertonline.exe", L"dnf.exe", L"crossfire.exe", L"cf.exe",
      L"palworld.exe", L"helldivers2.exe",
  };
  bool hit = false;
  for (const auto* mk : kPlatformMarkers) {
    if (wp.find(mk) != std::wstring::npos) { hit = true; break; }
  }
  if (!hit) {
    for (const auto* ge : kGameExes) {
      if (we == ge) { hit = true; break; }
    }
  }
  if (hit) {
    static std::wstring last_game;
    if (we != last_game) {
      last_game = we;
      log_info("识别到游戏进程：" + to_utf8(we));
    }
  }
  return hit;
}

double seconds_since_input() {
  LASTINPUTINFO info{};
  info.cbSize = sizeof(info);
  if (!GetLastInputInfo(&info)) return 9999.0;
  return ((uint32_t)GetTickCount() - info.dwTime) / 1000.0;
}

void lock_workstation() {
  log_info("连续无人超时，正在锁屏 ...");
  LockWorkStation();
}

// 为本进程开启/退出 Windows 效率模式（EcoQoS + 空闲优先级）。
// 只作用于本进程：父进程通常是资源管理器或安装器，不能把效率模式施加到它上面。
void set_efficiency_mode(bool enable, bool include_parent) {
  (void)include_parent;  // 保留参数兼容旧调用，实际仅对本进程生效
  struct STATE { ULONG Version; ULONG ControlMask; ULONG StateMask; };
  HANDLE self = GetCurrentProcess();
  STATE st{1, 0x1, enable ? (ULONG)0x1 : 0};  // Version=1，ControlMask/StateMask=ExecutionSpeed
  BOOL ok1 = SetProcessInformation(self, (PROCESS_INFORMATION_CLASS)4, &st, sizeof(st));
  BOOL ok2 = SetPriorityClass(self, enable ? IDLE_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
  log_info(std::string("Windows 效率模式已") + (enable ? "开启" : "退出") +
           "（EcoQoS=" + (ok1 ? "是" : "否") +
           ", 空闲优先级=" + (ok2 ? "是" : "否") + "）");
}

int pref_from_device(const std::string& dev) {
  if (dev == "igpu") return 1;
  if (dev == "dgpu") return 2;
  return 0;
}
std::string gpu_preference_name(int pref) {
  if (pref == 1) return "集显（省电）";
  if (pref == 2) return "独显（高性能）";
  return "系统自动";
}
// 物理显卡名称列表：统一取自 gpu.cpp 的 DXGI 枚举，避免 SetupDi 与 DML 绑定看到的显卡不一致
std::vector<std::string> list_physical_gpus() {
  std::vector<std::string> out;
  for (const auto& a : list_gpu_adapters()) out.push_back(a.name);
  return out;
}

// 判断显卡名称是否属于独立显卡：逐厂商区分核显与独显，避免 AMD Radeon 核显被误判成独显
// 无独显设备不应看到 YOLOv8s（dgpu）选项与推荐
bool is_discrete_gpu(const std::string& name) {
  std::string low = to_lower(name);
  if (low.find("microsoft") != std::string::npos ||
      low.find("basic render") != std::string::npos ||
      low.find("swiftshader") != std::string::npos) return false;
  // Intel：仅带独立型号后缀的 Arc（A770/A750/B580 等）算独显，其余 UHD/HD/Iris/Arc 核显均不算
  if (low.find("intel") != std::string::npos) {
    static const char* kIntelArcDiscrete[] = {
        "a770", "a750", "a580", "a380", "a310", "b580", "b570"};
    if (low.find("arc") == std::string::npos) return false;
    for (const char* m : kIntelArcDiscrete) {
      if (low.find(m) != std::string::npos) return true;
    }
    return false;
  }
  // NVIDIA 消费级/专业卡均为独显
  if (low.find("nvidia") != std::string::npos ||
      low.find("geforce") != std::string::npos ||
      low.find("quadro") != std::string::npos ||
      low.find("rtx") != std::string::npos) return true;
  // AMD：Radeon Graphics / Vega / 数字+M 后缀为核显；RX / R9 / R7 / Pro 型号为独显
  if (low.find("radeon") != std::string::npos ||
      low.find("amd") != std::string::npos) {
    if (low.find("vega") != std::string::npos) return false;
    if (low.find("graphics") != std::string::npos) {
      return low.find("rx ") != std::string::npos ||
             low.find("r9 ") != std::string::npos ||
             low.find("r7 ") != std::string::npos ||
             low.find("pro ") != std::string::npos;
    }
    return true;
  }
  // 其余未知适配器保守视为非独显，避免向无独显设备推荐高精度模型
  return false;
}

static const wchar_t* kRunValue = L"com.presencelock.app";
bool read_autostart() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                    0, KEY_READ, &key) != ERROR_SUCCESS) return false;
  wchar_t buf[1024]{};
  DWORD sz = sizeof(buf);
  LONG r = RegQueryValueExW(key, kRunValue, nullptr, nullptr, (PBYTE)buf, &sz);
  RegCloseKey(key);
  return r == ERROR_SUCCESS && wcsstr(buf, L"PresenceLock.exe") != nullptr;
}
void set_autostart(bool enable) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
  if (enable) {
    auto exe = join_path(app_dir(), "PresenceLock.exe");
    std::wstring val = L"\"" + to_wide(exe) + L"\" --tray";
    RegSetValueExW(key, kRunValue, 0, REG_SZ, (const BYTE*)val.c_str(),
                   (DWORD)((val.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteValueW(key, kRunValue);
    RegDeleteValueW(key, L"PresenceLock");  // 兼容旧键名
  }
  RegCloseKey(key);
}

// 构造 SingleInstance：Windows 单实例互斥体，防止重复启动
SingleInstance::SingleInstance(const wchar_t* name) {
  mutex_ = CreateMutexW(nullptr, TRUE, name);
  acquired_ = mutex_ && GetLastError() != ERROR_ALREADY_EXISTS;
}
// 释放 SingleInstance 持有的资源
SingleInstance::~SingleInstance() {
  if (acquired_ && mutex_) ReleaseMutex(mutex_);
  if (mutex_) CloseHandle(mutex_);
}

}  // namespace pl
