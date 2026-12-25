// PresenceLock 2.1.14 · Native — 首次运行按需下载模型接口
// 文件：models.h（由 build_native.py / MSVC x64 编译）

#pragma once
#include "common.h"
#include "config.h"

namespace pl {

// 按配置中的 installed_models / model_paths 检查本地模型文件，缺失时按需下载
bool ensure_models(const Config& cfg, const std::string& proxy = "",
                   std::function<bool()> cancel = nullptr);

}  // namespace pl
