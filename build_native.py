#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# 文件：build_native.py — 原生构建脚本：编译 cpp/ 并生成 dist/PresenceLock.zip 与 PyInstaller 安装包
"""一键构建 PresenceLock 原生 C++ 主程序与免提权安装器。

版本策略：普通编译不改动版本号，仅在 --release 正式打包时统一递增一次版本，
避免开发迭代频繁升版、导致用户频繁收到更新提示。
  python build_native.py                            # 保持当前版本号编译
  python build_native.py --release --note "更新说明" # 打包时升版并编译
  python build_native.py --release --set 2.1.29      # 打包时按发布标签指定版本号

自动探测本机 MSVC (x64)、Windows 10 SDK 与带 tkinter/PyInstaller 的 Python；
也可通过环境变量覆盖：
  PRESENCELOCK_MSVC  MSVC 根目录（含 bin/Hostx64/x64/cl.exe）
  PRESENCELOCK_SDK   Windows Kits/10 根目录（含 Include/<ver>）
  PRESENCELOCK_PY    用于 PyInstaller 打包的 Python 解释器
"""

import argparse
import glob
import json
import os
import shutil
import subprocess
import sys
import zipfile

# Windows CI 管道可能默认 cp1252，统一 UTF-8 输出，避免中文提示触发 UnicodeEncodeError
for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, "reconfigure"):
        _stream.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.abspath(__file__))

SRCS = ["config", "gpu", "yolo", "face", "pose", "detector", "ir", "samples", "dimmer", "update", "models", "app", "ui", "main"]
LIBS = [
    "opencv_world4100.lib", "_deps/webview2/build/native/x64/WebView2Loader.dll.lib",
    "WindowsApp.lib", "kernel32.lib", "user32.lib",
    "gdi32.lib", "comctl32.lib", "comdlg32.lib", "shell32.lib", "ole32.lib",
    "oleaut32.lib", "advapi32.lib", "uuid.lib", "shlwapi.lib", "dxgi.lib", "d3d11.lib",
    "winhttp.lib",
]

DEFAULT_CFG = {
    "camera": "0", "timeout": 30.0, "interval": 0.4, "yolo_conf": 0.5,
    "min_neighbors": 3,
    "detectors": {"YOLO": True, "FACE": True, "PROFILE": True, "UPPER": True,
                  "BODY": False, "POSE": False},
    "model_preset": "balanced", "face_model": "yunet",
    "inspect": False, "no_preview": False, "dry_run": False, "debug": False,
    "input_window": 2, "sample_truth_window": 2, "samples": True, "sample_dir": "",
    "enabled": True, "autostart": False, "autostart_delay": False, "startup_delay": 0,
    "use_ir": True, "auto_learn": False, "auto_learn_every": 10,
    "efficiency_mode": True, "gpu_pref": 1, "compute_device": "auto",
    "dim_seconds": 3.0, "full_speed": False, "core_model": "yolov8n",
    "installed_models": [], "model_paths": {},
    "onboarding_done": False, "last_seen_version": "", "model_catalog_version": "",
    "model_versions": {},
    "auto_update": True, "update_check_hours": 12, "update_last_check": 0,
    "update_proxy": "",
}


# 探测本机 MSVC x64 编译器路径
def find_msvc():
    override = os.environ.get("PRESENCELOCK_MSVC")
    if override:
        return override
    # 优先用 vswhere 定位最新 VS BuildTools / VS
    vswhere = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                           "Microsoft Visual Studio", "Installer", "vswhere.exe")
    if os.path.isfile(vswhere):
        try:
            out = subprocess.check_output(
                [vswhere, "-all", "-products", "*", "-requires",
                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                 "-property", "installationPath"], text=True, stderr=subprocess.DEVNULL)
            for line in out.splitlines():
                line = line.strip()
                if not line:
                    continue
                pat = os.path.join(line, "VC", "Tools", "MSVC", "*", "bin", "Hostx64", "x64", "cl.exe")
                hits = sorted(glob.glob(pat), key=lambda p: os.path.getmtime(p), reverse=True)
                if hits:
                    return os.path.dirname(os.path.dirname(os.path.dirname(
                        os.path.dirname(hits[0]))))
        except Exception:
            pass
    # 回退：直接扫描常见安装位置
    for pf in (os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
               os.environ.get("ProgramFiles", r"C:\Program Files")):
        pat = os.path.join(pf, "Microsoft Visual Studio", "*", "*", "VC", "Tools",
                           "MSVC", "*", "bin", "Hostx64", "x64", "cl.exe")
        hits = sorted(glob.glob(pat), key=_version_key, reverse=True)
        if hits:
            return os.path.dirname(os.path.dirname(os.path.dirname(
                os.path.dirname(hits[0]))))
    raise SystemExit("未找到 MSVC x64 工具链，请安装 VS Build Tools 的 C++ 工作负载或设置 PRESENCELOCK_MSVC")


# 把工具链版本字符串转为可排序的数值键
def _version_key(path):
    parts = path.replace("\\", "/").split("/")
    for p in reversed(parts):
        if all(ch.isdigit() or ch == "." for ch in p) and "." in p:
            return [int(x) for x in p.split(".")]
    return [0]


# 探测 Windows 10/11 SDK 根目录
def find_sdk():
    override = os.environ.get("PRESENCELOCK_SDK")
    if override:
        return override
    roots = [os.environ.get("WindowsSdkDir")]
    for pf in (os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
               os.environ.get("ProgramFiles", r"C:\Program Files")):
        roots.append(os.path.join(pf, "Windows Kits", "10"))
    for root in filter(None, roots):
        inc = os.path.join(root, "Include")
        if not os.path.isdir(inc):
            continue
        vers = sorted(os.listdir(inc), key=_version_key, reverse=True)
        for ver in vers:
            if (os.path.isfile(os.path.join(inc, ver, "um", "windows.h")) and
                    os.path.isdir(os.path.join(inc, ver, "cppwinrt"))):
                return root
    raise SystemExit("未找到含 C++/WinRT 的 Windows 10 SDK，请安装 Windows 10 SDK 或设置 PRESENCELOCK_SDK")


# 提取 SDK 版本号
def sdk_version(sdk):
    inc = os.path.join(sdk, "Include")
    vers = sorted([v for v in os.listdir(inc)
                   if os.path.isfile(os.path.join(inc, v, "um", "windows.h"))],
                  key=_version_key, reverse=True)
    if not vers:
        raise SystemExit(f"SDK {sdk} 下没有可用的 Include 版本")
    return vers[0]


# 查找带 tkinter 与 PyInstaller 的 Python 解释器
def find_python():
    override = os.environ.get("PRESENCELOCK_PY")
    candidates = []
    if override:
        candidates.append(override)
    candidates += [r"C:\Python313\python.exe", sys.executable, r"C:\Python310\python.exe"]
    found = shutil.which("python")
    if found:
        candidates.append(found)
    seen = set()
    for py in candidates:
        if not py or os.path.normcase(py) in seen or not os.path.isfile(py):
            continue
        seen.add(os.path.normcase(py))
        try:
            code = ("import sys, tkinter, PyInstaller; "
                    "print('%s.%s' % (sys.version_info[0], sys.version_info[1]))")
            subprocess.check_output([py, "-c", code], stderr=subprocess.DEVNULL, text=True)
            return py
        except Exception:
            continue
    raise SystemExit("未找到同时具备 tkinter 与 PyInstaller 的 Python，请安装 Python 3.13 + PyInstaller 或设置 PRESENCELOCK_PY")


# 创建原生窗口并进入消息循环
def run(cmd, env=None, cwd=ROOT):
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=cwd, env=env)
    if r.returncode != 0:
        raise SystemExit(f"构建失败: exit={r.returncode}")


# 解析命令行参数并分发安装/卸载流程
def main():
    ap = argparse.ArgumentParser(description="编译 PresenceLock 原生主程序并打包本地安装器")
    ap.add_argument("--release", action="store_true",
                    help="正式打包：编译前调用 scripts/bump_version.py 统一递增版本号")
    ap.add_argument("--set", dest="version", help="配合 --release 指定打包版本号 x.y.z")
    ap.add_argument("--note", default="", help="配合 --release 写入 README 版本记录")
    args = ap.parse_args()
    if args.release:
        sys.path.insert(0, os.path.join(ROOT, "scripts"))
        import bump_version
        bump_args = []
        if args.version:
            bump_args += ["--set", args.version]
        if args.note:
            bump_args += ["--note", args.note]
        rc = bump_version.main(bump_args)
        if rc != 0:
            raise SystemExit("打包前升版失败")
    msvc = find_msvc()
    sdk = find_sdk()
    ver = sdk_version(sdk)
    py = find_python()
    sdk_inc = os.path.join(sdk, "Include", ver)
    sdk_lib = os.path.join(sdk, "Lib", ver)
    cl = os.path.join(msvc, "bin", "Hostx64", "x64", "cl.exe")
    link = os.path.join(msvc, "bin", "Hostx64", "x64", "link.exe")
    print(f"MSVC: {msvc}\nSDK:  {sdk} ({ver})\nPY:   {py}", flush=True)

    deps = os.path.join(ROOT, "_deps")
    obj = os.path.join(deps, "obj")
    os.makedirs(obj, exist_ok=True)
    env = os.environ.copy()
    env["INCLUDE"] = ";".join([
        os.path.join(msvc, "include"),
        os.path.join(sdk_inc, "ucrt"), os.path.join(sdk_inc, "um"),
        os.path.join(sdk_inc, "shared"), os.path.join(sdk_inc, "winrt"),
        os.path.join(sdk_inc, "cppwinrt"),
    ])
    env["LIB"] = ";".join([
        os.path.join(msvc, "lib", "x64"),
        os.path.join(sdk_lib, "um", "x64"),
        os.path.join(sdk_lib, "ucrt", "x64"),
    ])
    flags = ["/nologo", "/utf-8", "/std:c++17", "/EHsc", "/MT", "/c",
             "/I_deps/opencv/include", "/I_deps/ort/include", "/I_deps/json",
             "/I_deps/webview2/build/native/include",
             "/Fo_deps/obj/"]
    for name in SRCS:
        run([cl] + flags + [os.path.join("cpp", name + ".cpp")], env=env)

    # 编译图标资源（窗口标题栏与系统托盘共用 ID=1）
    rc_exe = os.path.join(sdk, "Bin", ver, "x64", "rc.exe")
    if not os.path.isfile(rc_exe):
        rc_exe = os.path.join(sdk, "bin", ver, "x64", "rc.exe")
    if not os.path.isfile(rc_exe):
        raise SystemExit(f"未找到资源编译器 rc.exe（SDK={sdk}, ver={ver}）")
    rc_src = os.path.join(obj, "app.rc")
    res_path = os.path.join(obj, "app.res")
    with open(rc_src, "w", encoding="utf-8") as f:
        f.write('1 ICON "%s"\n' % os.path.join(ROOT, "app_icon.ico").replace("\\", "/"))
    run([rc_exe, "/nologo", "/fo", res_path, rc_src], env=env)

    exe = os.path.join(deps, "PresenceLock_Native.exe")
    objs = [os.path.join("_deps", "obj", n + ".obj") for n in SRCS] + [res_path]
    libs = [os.path.join("_deps", "opencv_world4100.lib") if x == "opencv_world4100.lib" else x
            for x in LIBS]
    run([link, "/nologo", "/SUBSYSTEM:WINDOWS", "/MACHINE:X64",
         "/OUT:_deps/PresenceLock_Native.exe"] + objs + libs, env=env)

    os.makedirs(os.path.join(ROOT, "dist"), exist_ok=True)
    payload = os.path.join(ROOT, "dist", "PresenceLock.zip")
    entries = [
        ("PresenceLock/PresenceLock.exe", exe),
        ("PresenceLock/opencv_world4100.dll", os.path.join(deps, "opencv_world4100.dll")),
        ("PresenceLock/WebView2Loader.dll", os.path.join(deps, "webview2", "build", "native", "x64", "WebView2Loader.dll")),
        ("PresenceLock/onnxruntime.dll", os.path.join(deps, "onnxruntime.dll")),
        ("PresenceLock/DirectML.dll", os.path.join(deps, "DirectML.dll")),
        ("PresenceLock/onnxruntime_providers_shared.dll",
         os.path.join(deps, "onnxruntime_providers_shared.dll")),
        ("PresenceLock/app_icon.ico", os.path.join(ROOT, "app_icon.ico")),
        ("PresenceLock/resources/ui/index.html", os.path.join(ROOT, "electron", "index.html")),
        ("PresenceLock/resources/ui/style.css", os.path.join(ROOT, "electron", "style.css")),
        ("PresenceLock/resources/ui/renderer.js", os.path.join(ROOT, "electron", "renderer.js")),
        ("PresenceLock/resources/ui/changelog.json", os.path.join(ROOT, "electron", "changelog.json")),
    ]
    assets = os.path.join(deps, "assets")
    for fn in sorted(os.listdir(assets)):
        if fn.endswith((".xml", ".onnx")):
            entries.append(("PresenceLock/assets/" + fn, os.path.join(assets, fn)))
    # 随程序附带 VC++ 2015-2022 x64 运行库（app-local 部署）：
    # opencv_world4100.dll 与 onnxruntime.dll 动态依赖这些 CRT，
    # 干净系统（如 winget 校验沙箱）未必预装 VC++ Redist，缺少会导致 0xC0000135。
    sys32 = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32")
    for dll in ("msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll",
                "vcruntime140.dll", "vcruntime140_1.dll", "concrt140.dll"):
        src = os.path.join(sys32, dll)
        if not os.path.isfile(src):
            raise SystemExit(f"缺少 VC++ 运行库 {src}，请先安装 Microsoft Visual C++ 2015-2022 Redistributable (x64)")
        entries.append(("PresenceLock/" + dll, src))
    with zipfile.ZipFile(payload, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for arc, src in entries:
            z.write(src, arc)
        z.writestr("PresenceLock/resources/backend/config.json",
                   json.dumps(DEFAULT_CFG, ensure_ascii=False, indent=1))
    print(f"payload: {payload} ({os.path.getsize(payload)/1048576:.1f} MB)")

    run([py, "-m", "PyInstaller", "--noconfirm", "--clean", "PresenceLock_Setup.spec"])
    setup = os.path.join(ROOT, "dist", "PresenceLock_Setup.exe")
    print(f"setup: {setup} ({os.path.getsize(setup)/1048576:.1f} MB)")


if __name__ == "__main__":
    main()
