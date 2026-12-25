// PresenceLock 2.1.16 · Native — YOLO 人体检测运行时实现：动态加载 ORT C API，按 DirectML/CPU 推理 yolov8s/n
// 文件：yolo.cpp（由 build_native.py / MSVC x64 编译）

#include "yolo.h"

// 动态加载 ORT C API，避免链接 onnxruntime.lib；DLL 与程序同目录即可
#include "../_deps/ort/include/onnxruntime_c_api.h"
extern "C" const OrtApiBase* ORT_API_CALL PlOrtGetApiBase(void) noexcept;
#define OrtGetApiBase PlOrtGetApiBase
#include "../_deps/ort/include/onnxruntime_cxx_api.h"

namespace pl {

namespace {
using GetApiBaseFn = const OrtApiBase*(ORT_API_CALL*)();
GetApiBaseFn g_get_api = nullptr;
std::mutex g_ort_mu;

const OrtApi* ort_api() {
  return g_get_api ? g_get_api()->GetApi(ORT_API_VERSION) : nullptr;
}
}  // namespace

extern "C" const OrtApiBase* ORT_API_CALL PlOrtGetApiBase(void) noexcept {
  return g_get_api ? g_get_api() : nullptr;
}

// 返回全局单例实例
YoloRuntime& YoloRuntime::instance() {
  static YoloRuntime inst;
  return inst;
}

// 构造 YoloRuntime：YOLO 人体检测运行时，动态加载 ONNX Runtime
YoloRuntime::YoloRuntime() {}
// 释放 YoloRuntime 持有的资源
YoloRuntime::~YoloRuntime() { close(); }

// 按需动态加载 ONNX Runtime 与 DirectML DLL
bool YoloRuntime::ensure_dll() {
  if (g_get_api) return true;
  std::wstring dll = to_wide(join_path(app_dir(), "onnxruntime.dll"));
  HMODULE h = LoadLibraryW(dll.c_str());
  if (!h) {
    h = LoadLibraryW(L"onnxruntime.dll");
  }
  if (!h) {
    last_error_ = "无法加载 onnxruntime.dll";
    return false;
  }
  auto fn = reinterpret_cast<GetApiBaseFn>(GetProcAddress(h, "OrtGetApiBase"));
  if (!fn) {
    FreeLibrary(h);
    last_error_ = "onnxruntime.dll 缺少 OrtGetApiBase";
    return false;
  }
  dll_ = h;
  g_get_api = fn;
  return true;
}

// 在持锁状态下释放推理会话内部资源
void YoloRuntime::close_locked() {
  auto api = ort_api();
  if (api && session_) api->ReleaseSession((OrtSession*)session_);
  if (api && env_) api->ReleaseEnv((OrtEnv*)env_);
  session_ = nullptr;
  env_ = nullptr;
  ready_ = false;
}

// 关闭推理会话并释放资源
void YoloRuntime::close() {
  std::lock_guard<std::mutex> lk(g_ort_mu);
  close_locked();
}

// 加载 ONNX 模型并初始化会话
bool YoloRuntime::load(const std::string& model_path, const std::string& device) {
  std::lock_guard<std::mutex> lk(g_ort_mu);
  close_locked();
  last_error_.clear();
  if (!file_exists(model_path)) {
    last_error_ = "未找到模型: " + model_path;
    return false;
  }
  if (!ensure_dll()) return false;
  auto api = ort_api();
  if (!api) { last_error_ = "ONNX Runtime API 版本不兼容"; return false; }

  OrtEnv* env = nullptr;
  if (api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "PresenceLock", &env) != nullptr) {
    last_error_ = "创建 ORT Env 失败";
    return false;
  }
  env_ = env;

  OrtSessionOptions* so = nullptr;
  if (api->CreateSessionOptions(&so) != nullptr) {
    last_error_ = "创建 ORT SessionOptions 失败";
    return false;
  }
  api->SetSessionLogSeverityLevel(so, 3);
  api->SetIntraOpNumThreads(so, 1);
  api->SetInterOpNumThreads(so, 1);
  api->SetSessionExecutionMode(so, ORT_SEQUENTIAL);

  bool dml_ok = false;
  if (device != "cpu") {
    // DirectML 的 device_id=0 由 Windows 每应用 GPU 偏好决定
    const char* keys[1] = {"device_id"};
    const char* values[1] = {"0"};
    auto st = api->SessionOptionsAppendExecutionProvider(
        so, "DmlExecutionProvider", keys, values, 1);
    if (st == nullptr) {
      dml_ok = true;
    } else {
      log_warn(std::string("DirectML 不可用，回退 CPU: ") + api->GetErrorMessage(st));
      api->ReleaseStatus(st);
    }
  }
  backend_ = dml_ok ? "ONNX Runtime · DirectML" : "ONNX Runtime · CPU";

  OrtSession* sess = nullptr;
  auto status = api->CreateSession(env, to_wide(model_path).c_str(), so, &sess);
  api->ReleaseSessionOptions(so);
  if (status != nullptr) {
    last_error_ = api->GetErrorMessage(status);
    api->ReleaseStatus(status);
    return false;
  }
  session_ = sess;

  OrtAllocator* alloc = nullptr;
  api->GetAllocatorWithDefaultOptions(&alloc);
  char* in_name = nullptr;
  char* out_name = nullptr;
  if (api->SessionGetInputName(sess, 0, alloc, &in_name) == nullptr) {
    input_name_ = in_name;
    api->AllocatorFree(alloc, in_name);
  }
  if (api->SessionGetOutputName(sess, 0, alloc, &out_name) == nullptr) {
    output_name_ = out_name;
    api->AllocatorFree(alloc, out_name);
  }
  model_path_ = model_path;
  device_ = device;
  ready_ = true;
  return true;
}

// 执行 session
bool YoloRuntime::run_session(const cv::Mat& frame_bgr, std::vector<float>& output) {
  auto api = ort_api();
  if (!api || !ready_ || !session_) return false;

  // 与 cv2.dnn.blobFromImage(frame, 1/255, (640,640), swapRB=True, crop=False) 一致
  cv::Mat resized;
  cv::resize(frame_bgr, resized, cv::Size(YOLO_SIZE, YOLO_SIZE), 0, 0, cv::INTER_LINEAR);
  std::vector<float> blob((size_t)YOLO_SIZE * YOLO_SIZE * 3);
  float* p = blob.data();
  const float scale = 1.0f / 255.0f;
  for (int y = 0; y < YOLO_SIZE; ++y) {
    const cv::Vec3b* row = resized.ptr<cv::Vec3b>(y);
    for (int x = 0; x < YOLO_SIZE; ++x) {
      // BGR -> RGB
      p[(0 * YOLO_SIZE + y) * YOLO_SIZE + x] = row[x][2] * scale;
      p[(1 * YOLO_SIZE + y) * YOLO_SIZE + x] = row[x][1] * scale;
      p[(2 * YOLO_SIZE + y) * YOLO_SIZE + x] = row[x][0] * scale;
    }
  }
  OrtAllocator* default_alloc = nullptr;
  if (api->GetAllocatorWithDefaultOptions(&default_alloc) != nullptr || !default_alloc) return false;
  const OrtMemoryInfo* mem_info = nullptr;
  if (api->AllocatorGetInfo(default_alloc, &mem_info) != nullptr || !mem_info) return false;
  const int64_t dims[4] = {1, 3, YOLO_SIZE, YOLO_SIZE};
  OrtValue* input = nullptr;
  if (api->CreateTensorWithDataAsOrtValue(mem_info, blob.data(), blob.size() * sizeof(float),
                                          dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
                                          &input) != nullptr) return false;
  const char* in_names[1] = {input_name_.c_str()};
  const char* out_names[1] = {output_name_.c_str()};
  OrtValue* out_val = nullptr;
  auto st = api->Run((OrtSession*)session_, nullptr, in_names,
                     (const OrtValue* const*)&input, 1, out_names, 1, &out_val);
  api->ReleaseValue(input);
  if (st != nullptr) {
    log_warn(std::string("YOLO 推理失败: ") + api->GetErrorMessage(st));
    api->ReleaseStatus(st);
    return false;
  }
  OrtTensorTypeAndShapeInfo* info = nullptr;
  if (api->GetTensorTypeAndShape(out_val, &info) != nullptr) {
    api->ReleaseValue(out_val);
    return false;
  }
  size_t total = 0;
  api->GetTensorShapeElementCount(info, &total);
  float* out_data = nullptr;
  api->GetTensorMutableData(out_val, (void**)&out_data);
  output.assign(out_data, out_data + total);
  api->ReleaseTensorTypeAndShapeInfo(info);
  api->ReleaseValue(out_val);
  return true;
}

// 执行一次 ONNX 推理并返回原始输出张量
bool YoloRuntime::infer_raw(const cv::Mat& frame_bgr, float min_conf,
                            std::vector<float>& cand, std::vector<float>& confs) {
  cand.clear();
  confs.clear();
  std::vector<float> flat;
  if (!run_session(frame_bgr, flat)) return false;
  // 输出为 [1, 84, 8400]，按行主序：row c 的第 i 个元素为 flat[c * 8400 + i]
  if (flat.size() < 5 * 8400) return false;
  float sx = (float)frame_bgr.cols / YOLO_SIZE;
  float sy = (float)frame_bgr.rows / YOLO_SIZE;
  const int rows = 84, anchors = 8400;
  for (int i = 0; i < anchors; ++i) {
    float conf = flat[(4 + YOLO_PERSON_CLASS) * anchors + i];
    if (conf < min_conf) continue;
    float cx = flat[0 * anchors + i];
    float cy = flat[1 * anchors + i];
    float bw = flat[2 * anchors + i];
    float bh = flat[3 * anchors + i];
    cand.push_back((cx - bw * 0.5f) * sx);
    cand.push_back((cy - bh * 0.5f) * sy);
    cand.push_back(bw * sx);
    cand.push_back(bh * sy);
    confs.push_back(conf);
  }
  return true;
}

// 执行一次 ONNX 推理并返回后处理结果
bool YoloRuntime::infer(const cv::Mat& frame_bgr, float min_conf,
                        std::vector<YoloCandidate>& out) {
  out.clear();
  std::vector<float> cand, confs;
  if (!infer_raw(frame_bgr, min_conf, cand, confs)) return false;
  int n = (int)confs.size();
  if (n == 0) return true;
  std::vector<cv::Rect> boxes;
  boxes.reserve(n);
  for (int i = 0; i < n; ++i) {
    boxes.emplace_back((int)std::lround(cand[i * 4]), (int)std::lround(cand[i * 4 + 1]),
                       (int)std::lround(cand[i * 4 + 2]), (int)std::lround(cand[i * 4 + 3]));
  }
  std::vector<int> indices;
  cv::dnn::NMSBoxes(boxes, confs, min_conf, 0.45f, indices);
  for (int j : indices) {
    const auto& r = boxes[j];
    out.push_back({(float)r.x, (float)r.y, (float)r.width, (float)r.height, confs[j]});
  }
  return true;
}

}  // namespace pl
