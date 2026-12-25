// PresenceLock 2.1.21 · Native — GitHub / 码云双源自动更新接口与版本常量声明
// 文件：update.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"

namespace pl {

constexpr const char* UPDATE_VERSION = "2.1.21";
constexpr const char* UPDATE_REPO = "buzhirui/presencelock-native";
constexpr const char* UPDATE_GITEE_REPO = "buzhirui/presencelock-native";

// UpdateRelease：Release 更新信息（版本 tag、安装包与校验和链接）
struct UpdateRelease {
  std::string tag;
  std::string name;
  std::string setup_url;
  std::string sha256;
  std::string notes;
};

// UpdateSourceKind：更新源类型（GitHub、码云或自定义镜像）
enum class UpdateSourceKind { GitHub, Gitee, Custom };

// UpdateSource：单个更新源；check_url 探测最新 tag，api_base 获取 Release 资产
struct UpdateSource {
  std::string name;
  UpdateSourceKind kind = UpdateSourceKind::GitHub;
  std::string repo;
  std::string check_url;
  std::string api_base;
};

// 构造内置更新源
UpdateSource github_source(const std::string& repo = UPDATE_REPO);
UpdateSource gitee_source(const std::string& repo = UPDATE_GITEE_REPO);
UpdateSource custom_source(const std::string& check_url, const std::string& api_base);

// 从 releases/latest 的 302 Location、响应体或码云 JSON 读取最新 tag
std::string latest_release_tag(const std::string& proxy = "",
                               const UpdateSource& src = {});

// 语义化版本比较：仅当 tag 高于当前版本时返回 true
bool update_is_newer(const std::string& tag, const std::string& current = UPDATE_VERSION);

// 仅在确认有新版本时调用一次 Release API，取安装包 URL 与 SHA-256
bool fetch_release_info(const std::string& tag, UpdateRelease& out,
                        const std::string& proxy = "",
                        const UpdateSource& src = {});

// 流式下载并校验 SHA-256（支持 302 重定向与临时错误重试）；失败时删除临时文件
bool download_and_verify(const std::string& url, const std::string& dest,
                         const std::string& expected_sha256,
                         const std::string& proxy = "", int depth = 0);

// 流式下载文件并按预期大小校验；先写 .part，成功后原子替换，失败时删除临时文件
bool http_download_to_file(const std::string& url, const std::string& dest,
                           size_t expect_size, const std::string& proxy = "",
                           std::function<bool()> cancel = nullptr, int depth = 0);

// 启动静默安装器；安装器负责结束旧实例、覆盖文件并在完成后重启程序
bool launch_installer(const std::string& setup_path, const std::string& install_dir,
                      const std::string& models);

}  // namespace pl
