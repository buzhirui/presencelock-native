// PresenceLock 2.1.15 · Native — 公共头文件：Win32 包含、日志器 Logger、检测框 Box、路径与字符串工具
// 文件：common.h（由 build_native.py / MSVC x64 编译）

#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>
#include <objbase.h>
#include <process.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/videoio.hpp>
#include <opencv2/objdetect.hpp>
#include <opencv2/dnn.hpp>

#include "../_deps/json/json.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace pl {

constexpr int VIDEO_W = 640;
constexpr int VIDEO_H = 480;
constexpr int YOLO_SIZE = 640;
constexpr int YOLO_PERSON_CLASS = 0;

// ---------------------------------------------------------------- UTF-8 / wide
inline std::wstring to_wide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
  return w;
}
inline std::string to_utf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}
inline std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return {};
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}
inline std::string to_lower(std::string s) {
  for (char& c : s) c = (char)tolower((unsigned char)c);
  return s;
}
inline std::string basename_of(const std::string& p) {
  size_t pos = p.find_last_of("/\\");
  return pos == std::string::npos ? p : p.substr(pos + 1);
}
inline std::string dirname_of(const std::string& p) {
  size_t pos = p.find_last_of("/\\");
  return pos == std::string::npos ? "." : p.substr(0, pos);
}
inline std::string join_path(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  if (b.empty()) return a;
  if (b[0] == '/' || (b.size() > 1 && b[1] == ':')) return b;
  char last = a.back();
  if (last == '/' || last == '\\') return a + b;
  return a + "\\" + b;
}
inline bool file_exists(const std::string& p) {
  std::error_code ec;
  return fs::is_regular_file(fs::u8path(p), ec);
}
inline bool dir_exists(const std::string& p) {
  std::error_code ec;
  return fs::is_directory(fs::u8path(p), ec);
}
inline double monotonic_sec() {
  static const double freq = [] {
    LARGE_INTEGER f{}; QueryPerformanceFrequency(&f);
    return (double)f.QuadPart;
  }();
  LARGE_INTEGER c{}; QueryPerformanceCounter(&c);
  return (double)c.QuadPart / freq;
}
inline std::string local_time_str() {
  char buf[32]{};
  time_t t = time(nullptr);
  struct tm tm{};
  localtime_s(&tm, &t);
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
  return buf;
}
inline std::string short_time_str() {
  return local_time_str().substr(11, 8);
}
inline std::string stamp_str() {
  char buf[64]{};
  time_t t = time(nullptr);
  struct tm tm{};
  localtime_s(&tm, &t);
  strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm);
  auto ms = (uint64_t)(monotonic_sec() * 1000.0) % 1000;
  char tail[8]{};
  snprintf(tail, sizeof(tail), "_%03llu", (unsigned long long)ms);
  return std::string(buf) + tail;
}

// ---------------------------------------------------------------- 日志
class Logger {
 public:
  static Logger& instance() {
    static Logger inst;
    return inst;
  }
  void init(const std::string& sample_dir) {
    std::lock_guard<std::mutex> lk(mu_);
    // 新开机清空旧日志；同一开机内覆盖安装不丢失
    static bool boot_cleared = false;
    if (!boot_cleared) {
      boot_cleared = true;
      if (!path_.empty()) {
        std::error_code ec;
        fs::remove(fs::u8path(path_), ec);
      }
    }
    path_ = join_path(sample_dir, "presence_lock.log");
    if (!path_.empty()) {
      std::error_code ec;
      fs::create_directories(fs::u8path(sample_dir), ec);
    }
    rotate_if_needed();
  }
  void set_path(const std::string& p) {
    std::lock_guard<std::mutex> lk(mu_);
    path_ = p;
  }
  std::string path() const {
    std::lock_guard<std::mutex> lk(mu_);
    return path_;
  }
  void log(const std::string& level, const std::string& msg) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string line = "[" + local_time_str() + "] [" + level + "] " + msg + "\n";
    if (!path_.empty()) {
      std::ofstream f(fs::u8path(path_), std::ios::app);
      if (f) f << line;
    }
    // 仅控制台调试时输出，不写 stdout 协议（本版单进程无协议）
    OutputDebugStringW(to_wide(line).c_str());
  }
  void info(const std::string& m) { log("INFO", m); }
  void state(const std::string& m) { log("STATE", m); }
  void warn(const std::string& m) { log("WARN", m); }
  void sample(const std::string& m) { log("SAMPLE", m); }
  void learn(const std::string& m) { log("LEARN", m); }

 private:
  void rotate_if_needed() {
    if (path_.empty() || !file_exists(path_)) return;
    std::error_code ec;
    auto sz = fs::file_size(fs::u8path(path_), ec);
    if (ec || sz < 5 * 1024 * 1024) return;
    std::string old = path_ + ".old";
    fs::remove(fs::u8path(old), ec);
    fs::rename(fs::u8path(path_), fs::u8path(old), ec);
  }
  mutable std::mutex mu_;
  std::string path_;
};

inline void log_info(const std::string& m) { Logger::instance().info(m); }
inline void log_state(const std::string& m) { Logger::instance().state(m); }
inline void log_warn(const std::string& m) { Logger::instance().warn(m); }
inline void log_sample(const std::string& m) { Logger::instance().sample(m); }
inline void log_learn(const std::string& m) { Logger::instance().learn(m); }

// ---------------------------------------------------------------- 矩形框
struct Box {
  int x, y, w, h;
  std::string key;
  bool operator==(const Box& o) const {
    return x == o.x && y == o.y && w == o.w && h == o.h && key == o.key;
  }
};
// BoxHash：检测框哈希函子，用于跨帧去重
struct BoxHash {
  size_t operator()(const Box& b) const {
    size_t h = std::hash<int>()(b.x) ^ (std::hash<int>()(b.y) << 1) ^
               (std::hash<int>()(b.w) << 2) ^ (std::hash<int>()(b.h) << 3);
    return h ^ (std::hash<std::string>()(b.key) << 4);
  }
};

inline const char* box_color_bgr(const std::string& key) {
  // OpenCV BGR -> 返回 RGB 供 UI 使用（与前端一致）
  static const std::map<std::string, std::string> m = {
      {"YOLO", "#2ECC71"}, {"FACE", "#DB9834"},
      {"PROFILE", "#0FC4F1"}, {"UPPER", "#F1C40F"}, {"BODY", "#D347A0"},
  };
  auto it = m.find(key);
  return it == m.end() ? "#2ECC71" : it->second.c_str();
}

}  // namespace pl
