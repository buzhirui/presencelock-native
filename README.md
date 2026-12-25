# PresenceLock

Windows 摄像头存在检测自动锁屏工具：通过摄像头持续判断电脑前是否有人，有人时保持不锁屏，持续无人达到设定时长后自动锁屏。

## 核心功能

- **多模型组合存在检测**：YOLOv8 人体 + 人脸（YuNet / SCRFD）+ 姿态骨架（YOLOv8n-pose）+ 红外辅助，可选「均衡」「人脸增强」「姿态兜底」「高召回」预设，支持按独显 / 集显 / CPU 选择推理设备（ONNX Runtime DirectML / CPU）。
- **可靠的自动锁屏**：按键/鼠标输入续时、暗屏前亮度提醒与双模型确认，减少有人在场时的误判；锁屏时释放摄像头、停止推理；支持 Windows 会话锁定通知（WTS）。
- **游戏模式**：`auto / always / off` 三态；自动识别内置游戏进程，并支持用户维护程序清单（仅「复选框 / 程序 / 操作」），命中时暂停推理、释放摄像头并冻结锁屏计时。
- **漏检留样与样本学习**：漏检时保存留样，支持复核标注与回放学习，辅助调参。
- **WebView2 原生界面**：与托盘深度集成，关闭窗口隐藏到托盘，监控继续运行。

## 技术栈

| 层 | 实现 |
| --- | --- |
| 主程序 | C++17 / Win32 / WebView2 宿主 |
| 界面 | HTML + CSS + JavaScript（`electron/`，由 WebView2 加载 `https://presencelock.local/index.html`） |
| 推理 | ONNX Runtime（DirectML / CPU）、OpenCV |
| 安装器 | Python + Tkinter 原生向导（`setup_app.py` / `native_wizard.py`），PyInstaller 打包，免提权覆盖安装 |
| 构建 | `build_native.py`（MSVC x64 + Windows SDK + rc.exe 图标资源） |

## 目录结构

```text
cpp/               原生 C++ 主程序（检测、推理、配置、托盘、WebView2 桥接、自动更新）
electron/          WebView2 界面资源（index.html / style.css / renderer.js）
_proto/            产品设计阶段交互原型（静态演示，不被程序加载）
build_native.py    一键编译主程序并生成 dist/PresenceLock.zip 与 Setup.exe
setup_app.py       免提权安装/卸载程序（含模型按需下载、配置保留）
native_wizard.py   Win32 原生安装向导（ctypes Common Controls）
gpu_select.py      物理显卡枚举与每应用 GPU 偏好设置
PresenceLock_Setup.spec  PyInstaller 单文件安装包打包配置
.github/workflows/ GitHub Actions 自动编译与发布流水线
```

## 构建

需要：Visual Studio Build Tools（C++ 工作负载）、Windows 10 SDK（含 C++/WinRT）、Python 3.10+（含 tkinter 与 PyInstaller），以及预置在 `_deps/` 的 OpenCV、ONNX Runtime、DirectML、WebView2Loader、JSON 头文件与模型资源。

```bash
python build_native.py
```

产物：`dist/PresenceLock.zip`（程序包）与 `dist/PresenceLock_Setup.exe`（安装包）。

## 安装

```bash
PresenceLock_Setup.exe                                  # 图形向导，选择安装位置与模型
PresenceLock_Setup.exe --install-dir "D:\App" --no-gui  # 静默覆盖安装
```

覆盖安装会保留 `resources/backend/config.json` 与已安装模型；安装包本体不携带 `.onnx` 文件，模型按所选档位在**程序首次启动时**按需下载（安装阶段无需联网下载模型，便于 winget 等无人值守安装）。

## 配置

运行配置位于安装目录 `resources/backend/config.json`，主要字段：

- `enabled` / `timeout` / `interval` / `compute_device` / `model_preset` / `face_model` / `detectors`
- `game_mode`：`auto` / `always` / `off`
- `process_rules`：程序清单，形如 `[{"match": "game.exe"}]`；命中时默认暂停摄像头并冻结锁屏计时（可选 `action`、`scope` 做向后兼容）
- `auto_update` / `update_check_hours`：自动检查更新开关与间隔（2.1.3 起）

## 首次运行引导、更新须知与模型管理

- **首次安装**：安装向导只负责安装目录与附加任务；首次启动程序时进入应用内引导，扫描本机显卡与摄像头，给出推荐模型方案，由用户勾选并下载，完成后才启动存在检测。
- **更新后**：单步展示「新版本须知」，说明新功能与功能变化（随程序打包的 `resources/ui/changelog.json`），并提示本版新增模型可在「模型管理」中查看介绍与按需下载。若新版本程序适配了更高规格的模型（程序内模型清单版本变化），则自动替换模型文件，不打扰用户；模型源站文件本身的变化不触发更新。
- **模型管理**：侧栏「模型管理」可随时重新勾选、增补或停用模型，新增项自动下载，初次选择后也能反悔；取消勾选不删除已下载文件。带「新版新增」标记的模型即新版程序新增的可选模型。点击「保存并应用」后，辅助模型（人脸 SCRFD / 姿态骨架）立即动态停用或启用并同步更新检测组合选项；仅当核心推理设备（独显 / 集显 / CPU）变更时才会弹窗强制重启。也可在「关于」页重新查看版本说明。

## 自动更新

从 2.1.3 起程序可基于 Releases 自动检测与安装更新：默认 **GitHub 优先、失败自动切码云**，先取各源最高版本再按源顺序下载并校验 SHA-256，然后调用静默安装器完成覆盖与重启。用户配置与模型保留不变。

- 项目主页：https://github.com/buzhirui/presencelock-native
- 码云镜像：https://gitee.com/buzhirui/presencelock-native（国内下载兜底）
- 「关于」页可切换更新源：`自动` / `仅 GitHub` / `仅码云`；亦可在 `config.json` 中用 `update_source`、`update_repo`、`update_gitee_repo` 指定，或用 `update_check_url` / `update_api_base` 指向自建镜像。
- GitHub Actions 在打 `v*` 标签时自动编译并发布 `PresenceLock_Setup.exe` 与 `SHA256SUMS.txt`，随后由 `scripts/sync_gitee_release.py` 同步到码云镜像 Release；需在仓库 Actions Secrets 中配置 `GITEE_TOKEN`（仅 `projects` 权限）。
- 版本号只在正式打包时升级：普通编译保持原版本，打包使用 `python build_native.py --release --note "更新说明"`（内部调用 `scripts/bump_version.py` 统一同步所有版本标识），避免开发迭代频繁触发用户更新提示。

## 发布流程

每次正式发布严格按以下五步执行，不得跳步：

1. **全局代码质量检查**：审查本轮改动，清理死代码、重复实现、过时注释与并发/竞态隐患；统一配置、模型路径与版本常量的单一真源。
2. **注释检查**：核对模块头、关键函数头、复杂分支与新逻辑注释，补齐缺失或过时描述，保持中英文术语一致。
3. **功能测试**：编译并在真实界面与摄像头上回归测试（首次运行引导、更新须知、模型管理动态生效与强制重启、检测组合同步、摄像头枚举、游戏模式、样本学习/复核、自动更新、安装向导与静默安装、全屏布局）；确认用户配置与留样未受影响。
4. **推送**：测试通过后执行 `python build_native.py --release --note "更新说明"` 统一升版并生成安装包与 `SHA256SUMS.txt`，提交 `main` 并打 `vX.Y.Z` 标签推送；同步把 `main` 与 `vX.Y.Z` 标签推送到码云镜像仓库，确保码云 Release 基于正确提交。GitHub Actions 自动发布 Release 并尝试由 `GITEE_TOKEN` 同步附件至码云镜像（若 GitHub 运行器到码云上传受阻，用同一 CI 安装包在本机执行 `scripts/sync_gitee_release.py --tag vX.Y.Z` 补同步）；确认两端 `SHA256SUMS.txt` 一致，并用新安装包覆盖本地安装复验。
5. **winget 更新**：用 CI 发布包的 SHA-256 更新 `winget/manifests/b/buzhirui/PresenceLock/<版本>/` 三份清单（版本号、下载 URL、校验和），执行 `winget validate --manifest <目录>` 通过后同步更新 winget PR。

## 版本

- `2.1.22 · Native`：代码质量重构与注释补齐；模型管理动态生效、单步更新须知、全屏自适应布局，修复重启竞态与摄像头列表刷新
- `2.1.21 · Native`：GitHub Actions 发布后自动同步安装包与校验和到码云镜像 Release；更新检测先取各源最高版本再按源顺序下载校验，避免某源版本滞后误判「已是最新版本」
- `2.1.20 · Native`：自动更新新增码云镜像源，默认 GitHub 优先、失败自动切换码云（含检查、下载、SHA-256 校验全链路）；「关于」页可手动选择 GitHub / 码云 / 自动，并新增码云镜像入口
- `2.1.16 · Native`：修复安装包下载未跟随 GitHub CDN 302 跳转及代理偶发中断导致更新失败的问题，下载与版本检查增加重试
- `2.1.15 · Native`：发布用于验证自动更新端到端流程的正式版本（含安装包与 SHA256SUMS.txt）
- `2.1.14 · Native`：修复代理将 302 转为 200 HTML 时误把 `*name` 模板当作最新版本号的问题，更新检测改为扫描页面中的合法版本号
- `2.1.13 · Native`：是否保留留样的询问改为点击「应用推荐」之后再弹出，学习完成不打断用户
- `2.1.12 · Native`：复核留样面板直接显示留样图片，支持原图/检测框切换、上一张/下一张、标签快捷复核与自动跳到下一张
- `2.1.11 · Native`：样本回放学习增加进度条与完成后是否保留留样的询问，自动学习不打扰用户
- `2.1.10 · Native`：修复样本回放学习结果字段缺失导致界面卡在「正在启动样本回放学习」，并修正复核样本列表读取
- `2.1.9 · Native`：随程序附带 VC++ 运行库，修复干净系统上缺少 `MSVCP140.dll` 导致无法启动的问题
- `2.1.8 · Native`：模型改为程序首次运行按需下载、卸载入口强制静默，适配 winget 无人值守安装校验
- `2.1.7 · Native`：关于页增加 GitHub 项目主页链接与浏览器打开桥接
- `2.1.6 · Native`：补齐全部方法注释与关键逻辑行内注释
- `2.1.5 · Native`：清理废弃旧版文件，补齐源码文件头注释
- `2.1.4 · Native`：修正产品定位与界面措辞，明确「无人自动锁屏」语义
- `2.1.3 · Native`：加入 GitHub Releases 自动检测更新与自动安装
- `2.1.2 · Native`：托盘移除添加/移除程序，程序清单统一在主界面维护
- `2.1.1 · Native`：修复 WebView2 前端脚本加载回归
- `2.1.0 · Native`：WebView2 原生界面、模型与预设选择、游戏模式程序清单
