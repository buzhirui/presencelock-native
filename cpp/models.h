// PresenceLock 2.1.28 · Native — 程序适配模型清单与按需下载接口
// 文件：models.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"

namespace pl {

// 模型清单中单个模型的程序适配规格与展示信息
struct ModelSpec {
  std::string key;       // 配置键：yolov8s / yolov8n / scrfd / pose（与推理设备正交）
  std::string file;      // 模型文件名
  std::string url;       // 下载地址
  size_t size = 0;       // 预期字节数（用于完整性校验与升级判断）
  std::string version;   // 程序适配版本（非源站文件版本）
  std::string title;     // 界面展示名称
  std::string desc;      // 用途说明
  std::string category;  // "core" / "addon"
  bool visible = true;   // 是否在引导页单独展示
};

// 程序适配的模型清单版本：新版本程序适配更高规格模型时递增，触发自动升级
const char* model_catalog_version();

// 返回当前程序适配的全部模型规格
std::vector<ModelSpec> model_specs();

// 按模型键查找规格，未找到返回 nullptr
const ModelSpec* find_model_spec(const std::string& key);

// 返回模型键对应的本地绝对路径（优先采用配置中的 model_paths 绑定）
std::string model_file_path(const Config& cfg, const std::string& key,
                            const std::string& file = "");

// 检查模型是否已下载且大小与程序适配规格一致
bool model_ready(const Config& cfg, const std::string& key);

// 按本机是否具备独显生成推荐勾选的模型键
std::vector<std::string> recommend_model_keys(bool has_dgpu);

// 按配置中的 installed_models / model_paths 检查本地模型文件，缺失或与程序适配规格不符时下载
bool ensure_models(const Config& cfg, const std::string& proxy = "",
                   std::function<bool()> cancel = nullptr);

// 显式下载指定模型键；每个模型下载结束后回调 on_done(key, ok)
bool download_models(const Config& cfg, const std::vector<std::string>& keys,
                     const std::string& proxy = "",
                     std::function<void(const std::string&, bool)> on_done = nullptr,
                     std::function<bool()> cancel = nullptr);

}  // namespace pl
