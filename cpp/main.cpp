// PresenceLock 2.1.12 · Native — 程序入口 wWinMain：初始化 App、启动托盘与监控主循环
// 文件：main.cpp（由 build_native.py / MSVC x64 编译）

#include "app.h"
#include "config.h"

namespace {
void diag(const std::string& msg) {
  std::string p = pl::join_path(pl::app_dir(), "startup_error.txt");
  std::ofstream f(fs::u8path(p), std::ios::app);
  if (f) f << pl::local_time_str() << " " << msg << "\n";
}
}  // namespace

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
  for (int i = 1; i < argc; ++i) {
    std::wstring a = argv[i];
    if (a == L"--tray") tray_only = true;
    if (a == L"--startup-delay") startup_delay = true;
  }
  if (argv) LocalFree(argv);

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
