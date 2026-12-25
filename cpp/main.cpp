// PresenceLock 2.1.23 · Native — 程序入口 wWinMain：初始化 App、启动托盘与监控主循环
// 文件：main.cpp（由 build_native.py / MSVC x64 编译）

#include "app.h"
#include "config.h"

namespace {
// 启动异常落盘到 startup_error.txt，便于排查 WebView2/WinRT 初始化失败
void diag(const std::string& msg) {
  std::string p = pl::join_path(pl::app_dir(), "startup_error.txt");
  std::ofstream f(fs::u8path(p), std::ios::app);
  if (f) f << pl::local_time_str() << " " << msg << "\n";
}
}  // namespace

// 程序入口：解析启动参数、保证单实例并进入 App 消息循环
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  // 启用 Windows 10 深色通用控件（必须在创建任何窗口前调用）
  {
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (ux) {
      using Fn = int (WINAPI*)(int);
      auto f = (Fn)GetProcAddress(ux, MAKEINTRESOURCEA(135));
      if (f) f(2);  // ForceDark
      auto flush = (void (WINAPI*)())GetProcAddress(ux, MAKEINTRESOURCEA(136));
      if (flush) flush();
    }
  }
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  bool tray_only = false, startup_delay = false;
  std::wstring wait_pid;
  for (int i = 1; i < argc; ++i) {
    std::wstring a = argv[i];
    if (a == L"--tray") tray_only = true;
    else if (a == L"--startup-delay") startup_delay = true;
    else if (a.rfind(L"--wait-pid=", 0) == 0) wait_pid = a.substr(11);
  }
  if (argv) LocalFree(argv);

  // 重启场景：先等旧实例完全退出，避免单实例互斥量与 WebView2 配置目录竞争
  if (!wait_pid.empty()) {
    DWORD pid = (DWORD)_wtoi(wait_pid.c_str());
    HANDLE old = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
    if (old) {
      WaitForSingleObject(old, 15000);
      CloseHandle(old);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
  }

  pl::SingleInstance single(L"PresenceLock_Native_SingleInstance");
  if (!single.acquired_) return 0;

  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  try {
    pl::App app;
    int rc = app.run(tray_only, startup_delay);
    CoUninitialize();
    return rc;
  } catch (const winrt::hresult_error& e) {
    std::string m = winrt::to_string(e.message());
    diag("winrt error: " + m + " hr=" + std::to_string((long)e.code()));
    std::wstring w = L"WinRT 启动失败：" + pl::to_wide(m);
    MessageBoxW(nullptr, w.c_str(), L"PresenceLock", MB_OK | MB_ICONERROR);
  } catch (const std::exception& e) {
    diag("std::exception: " + std::string(e.what()));
    MessageBoxW(nullptr, pl::to_wide(std::string("启动失败：") + e.what()).c_str(),
                L"PresenceLock", MB_OK | MB_ICONERROR);
  } catch (...) {
    diag("unknown exception");
    MessageBoxW(nullptr, L"启动失败：未知异常", L"PresenceLock", MB_OK | MB_ICONERROR);
  }
  CoUninitialize();
  return 1;
}
