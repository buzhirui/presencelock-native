// PresenceLock 2.1.17 · Native — 首次运行按需下载模型（安装器不再联网下载模型）
// 文件：models.cpp（由 build_native.py / MSVC x64 编译）

#include "models.h"
#include "update.h"

#include <algorithm>
#include <unordered_set>

namespace pl {

namespace {

// 模型目录：与 setup_app.py 的 MODEL_CATALOG 保持一致
struct ModelAsset {
  const char* key;
  const char* file;
  const char* url;
  size_t size;
};

constexpr ModelAsset kAssets[] = {
    {"dgpu", "yolov8s.onnx",
     "https://modelscope.cn/models/CVHub520/yolov8s/resolve/master/yolov8s.onnx",
     44824458},
    {"cpu", "yolov8n.onnx",
     "https://modelscope.cn/models/CVHub520/yolov8n/resolve/master/yolov8n.onnx",
     12805802},
    {"igpu", "yolov8n.onnx",
     "https://modelscope.cn/models/CVHub520/yolov8n/resolve/master/yolov8n.onnx",
     12805802},
    {"scrfd", "scrfd_2.5g_640.onnx",
     "https://bj.bcebos.com/paddlehub/fastdeploy/scrfd_2.5g_shape640x640.onnx",
     2702165},
    {"pose", "yolov8n-pose.onnx",
     "https://modelscope.cn/models/Xenova/yolov8n-pose/resolve/master/onnx/model.onnx",
     13484153},
};

// 读取配置中模型键对应的相对路径，返回绝对路径
std::string model_dest(const Config& cfg, const std::string& key,
                       const std::string& file) {
  std::string rel = "models\\" + file;
  if (cfg.data.contains("model_paths") && cfg.data["model_paths"].is_object()) {
    const auto& mp = cfg.data["model_paths"];
    if (mp.contains(key) && mp[key].is_string()) {
      std::string v = mp[key].get<std::string>();
      if (!v.empty()) {
        std::replace(v.begin(), v.end(), '/', '\\');
        rel = v;
      }
    }
  }
  std::string base = join_path(app_dir(), "resources\\backend");
  return (rel.size() > 1 && rel[1] == ':') ? rel : join_path(base, rel);
}

}  // namespace

bool ensure_models(const Config& cfg, const std::string& proxy,
                   std::function<bool()> cancel) {
  auto installed = cfg.installed_models();
  if (installed.empty()) return true;

  std::unordered_set<std::string> done;
  bool all_ok = true;
  for (const auto& key : installed) {
    if (cancel && cancel()) return false;
    const ModelAsset* asset = nullptr;
    for (const auto& item : kAssets) {
      if (key == item.key) { asset = &item; break; }
    }
    if (!asset || done.count(asset->file)) continue;
    done.insert(asset->file);

    std::string dest = model_dest(cfg, key, asset->file);
    std::error_code ec;
    if (file_exists(dest) && fs::file_size(dest, ec) == asset->size && !ec) continue;

    log_info("首次运行按需下载模型：" + std::string(asset->file));
    if (!http_download_to_file(asset->url, dest, asset->size, proxy, cancel)) {
      log_warn("模型下载失败：" + std::string(asset->file));
      all_ok = false;
    } else {
      log_info("模型下载完成：" + std::string(asset->file));
    }
  }
  return all_ok;
}

}  // namespace pl
