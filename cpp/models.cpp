// PresenceLock 2.1.26 · Native — 程序适配模型清单与首次运行按需下载
// 文件：models.cpp（由 build_native.py / MSVC x64 编译）

#include "models.h"
#include "update.h"

#include <algorithm>
#include <unordered_set>

namespace pl {

namespace {

// 程序适配模型清单（唯一真源；安装器不再内置模型目录）。
// version 为「程序适配版本」：仅当新版本程序适配了更高规格/新绑定的模型时递增，
// 与模型文件在源站上是否被作者更新无关。
constexpr const char* kCatalogVersion = "1";

const ModelSpec kAssets[] = {
    {"dgpu", "yolov8s.onnx",
     "https://modelscope.cn/models/CVHub520/yolov8s/resolve/master/yolov8s.onnx",
     44824458, "1", "独显 · 高精度人体模型（YOLOv8s）",
     "独显推理：更大更准，侧身 / 暗光 / 远距离更稳", "core", true},
    {"cpu", "yolov8n.onnx",
     "https://modelscope.cn/models/CVHub520/yolov8n/resolve/master/yolov8n.onnx",
     12805802, "1", "集显 / CPU · 通用人体模型（YOLOv8n）",
     "与集显共用，体积小、常驻省电", "core", true},
    {"igpu", "yolov8n.onnx",
     "https://modelscope.cn/models/CVHub520/yolov8n/resolve/master/yolov8n.onnx",
     12805802, "1", "集显 · 均衡模型（YOLOv8n）",
     "与 CPU 共用同一文件（内部档位）", "core", false},
    {"scrfd", "scrfd_2.5g_640.onnx",
     "https://bj.bcebos.com/paddlehub/fastdeploy/scrfd_2.5g_shape640x640.onnx",
     2702165, "1", "人脸增强 · SCRFD 2.5G",
     "替代内置 YuNet：侧脸 / 小脸 / 遮挡更准，同样走 DirectML", "addon", true},
    {"pose", "yolov8n-pose.onnx",
     "https://modelscope.cn/models/Xenova/yolov8n-pose/resolve/master/onnx/model.onnx",
     13484153, "1", "姿态兜底 · YOLOv8n-pose",
     "用人体骨架关键点确认存在，减少背身 / 半遮挡时的误判", "addon", true},
};

bool download_one(const Config& cfg, const ModelSpec& asset,
                  const std::string& proxy, std::function<bool()> cancel) {
  if (model_ready(cfg, asset.key)) return true;
  std::string dest = model_file_path(cfg, asset.key, asset.file);
  log_info("按需下载模型：" + std::string(asset.file) + "（程序适配版本 " + asset.version + "）");
  if (!http_download_to_file(asset.url, dest, asset.size, proxy, cancel)) {
    log_warn("模型下载失败：" + std::string(asset.file));
    return false;
  }
  log_info("模型下载完成：" + std::string(asset.file));
  return true;
}

}  // namespace

// 返回程序适配模型清单版本；仅在程序绑定更高规格模型时递增
const char* model_catalog_version() { return kCatalogVersion; }

std::string model_file_path(const Config& cfg, const std::string& key,
                            const std::string& file) {
  const ModelSpec* spec = find_model_spec(key);
  std::string name = file.empty() && spec ? spec->file : file;
  std::string rel = "models\\" + name;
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

// 检查模型文件是否存在且字节数与程序适配规格一致（不校验源站文件版本）
bool model_ready(const Config& cfg, const std::string& key) {
  const ModelSpec* spec = find_model_spec(key);
  if (!spec) return false;
  std::string dest = model_file_path(cfg, key);
  std::error_code ec;
  return file_exists(dest) && fs::file_size(dest, ec) == spec->size && !ec;
}

// 返回全部程序适配模型规格（含内部档位 igpu）
std::vector<ModelSpec> model_specs() {
  return std::vector<ModelSpec>(std::begin(kAssets), std::end(kAssets));
}

// 按配置键查找模型规格
const ModelSpec* find_model_spec(const std::string& key) {
  for (const auto& item : kAssets) {
    if (key == item.key) return &item;
  }
  return nullptr;
}

// 按独显与否给出推荐模型组合：核心人体模型 + SCRFD + 姿态兜底
std::vector<std::string> recommend_model_keys(bool has_dgpu) {
  std::vector<std::string> out;
  out.push_back(has_dgpu ? "dgpu" : "cpu");
  out.push_back("scrfd");
  out.push_back("pose");
  return out;
}

bool ensure_models(const Config& cfg, const std::string& proxy,
                   std::function<bool()> cancel) {
  auto installed = cfg.installed_models();
  if (installed.empty()) return true;

  std::unordered_set<std::string> done;
  bool all_ok = true;
  for (const auto& key : installed) {
    if (cancel && cancel()) return false;
    const ModelSpec* asset = find_model_spec(key);
    if (!asset || done.count(asset->file)) continue;
    done.insert(asset->file);
    if (!download_one(cfg, *asset, proxy, cancel)) all_ok = false;
  }
  return all_ok;
}

bool download_models(const Config& cfg, const std::vector<std::string>& keys,
                     const std::string& proxy,
                     std::function<void(const std::string&, bool)> on_done,
                     std::function<bool()> cancel) {
  std::unordered_set<std::string> done;
  bool all_ok = true;
  for (const auto& key : keys) {
    if (cancel && cancel()) return false;
    const ModelSpec* asset = find_model_spec(key);
    if (!asset || done.count(asset->file)) continue;
    done.insert(asset->file);
    bool ok = download_one(cfg, *asset, proxy, cancel);
    if (on_done) on_done(key, ok);
    if (!ok) all_ok = false;
  }
  return all_ok;
}

}  // namespace pl
