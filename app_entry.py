#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""PyInstaller 统一入口：按 exe 文件名或参数分发运行模式。

- PresenceLock.exe --backend -> Python 后端（由 Electron 托管，JSON 行协议）
- PresenceLock.exe          -> Electron 未接管时的兼容旧主界面
- PresenceLock.exe --tray   -> 兼容旧托盘启动
- PresenceLockInspect.exe   -> 旧版全速观察窗（兼容 debug_inspect.bat）
- PresenceLockConfig.exe    -> 旧版独立配置窗（兼容 config.bat）
"""

import os
import sys


def main() -> int:
    name = os.path.basename(sys.executable).lower()
    argv = sys.argv[1:]

    if "--backend" in argv:
        import backend
        return backend.main(startup_delay="--startup-delay" in argv)

    if "--apply-gpu-pref" in argv:
        # 由 Electron 主进程在启动后端前调用，提前写入 Windows 每应用 GPU 偏好
        import gpu_select
        idx = argv.index("--apply-gpu-pref")
        dev = argv[idx + 1] if idx + 1 < len(argv) else "auto"
        gpu_select.apply_gpu_preference({"dgpu": 2, "igpu": 1}.get(dev, 0))
        return 0

    from presence_lock import load_config, setup_logging
    setup_logging(tee=True)

    if "--config-ui" in argv or "config" in name:
        import config_ui
        config_ui.open_config_window(standalone=True)
        return 0

    if "inspect" in name and "--inspect" not in argv:
        sys.argv.insert(1, "--inspect")

    if "--inspect" not in argv and "--list-cameras" not in argv:
        import main_ui
        return main_ui.run_app(
            start_hidden="--tray" in argv,
            startup_delay=bool(load_config().get("autostart_delay")),
        )

    import presence_lock
    return presence_lock.main()


if __name__ == "__main__":
    raise SystemExit(main())
