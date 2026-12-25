// PresenceLock 2.1.23 · Native — 姿态骨架运行时实现：ONNX Runtime 推理与人体关键点后处理
// 文件：pose.cpp（由 build_native.py / MSVC x64 编译）

#include "pose.h"
#include "../_deps/ort/include/onnxruntime_c_api.h"

namespace pl {

namespace {
using GetApiBaseFn = const OrtApiBase*(ORT_API_CALL*)();
GetApiBaseFn g_pose_ort_base = nullptr;
std::mutex g_pose_mu;

const OrtApi* pose_ort() {
  return g_pose_ort_base ? g_pose_ort_base()->GetApi(ORT_API_VERSION) : nullptr;
}

constexpr int POSE_SIZE = 640;
constexpr int POSE_ROWS = 56;
constexpr int POSE_ANCHORS = 8400;
}  // namespace

// 返回全局单例实例
PoseRuntime& PoseRuntime::instance() {
  static PoseRuntime inst;
  return inst;
}

// 构造 PoseRuntime：人体姿态骨架运行时，封装 YOLOv8n-pose 推理
PoseRuntime::PoseRuntime() {}
// 释放 PoseRuntime 持有的资源
PoseRuntime::~PoseRuntime() { close(); }

// 按需动态加载 ONNX Runtime 与 DirectML DLL
bool PoseRuntime::ensure_dll() {
  if (g_pose_ort_base) return true;
  std::wstring dll = to_wide(join_path(app_dir(), "onnxruntime.dll"));
  HMODULE h = LoadLibraryW(dll.c_str());
  if (!h) h = LoadLibraryW(L"onnxruntime.dll");
  if (!h) { last_error_ = "无法加载 onnxruntime.dll"; return false; }
  auto fn = reinterpret_cast<GetApiBaseFn>(GetProcAddress(h, "OrtGetApiBase"));
  if (!fn) { FreeLibrary(h); last_error_ = "onnxruntime.dll 缺少 OrtGetApiBase"; return false; }
  dll_ = h;
  g_pose_ort_base = fn;
  return true;
}

// 在持锁状态下释放推理会话内部资源
void PoseRuntime::close_locked() {
  auto api = pose_ort();
  if (api && session_) api->ReleaseSession((OrtSession*)session_);
  if (api && env_) api->ReleaseEnv((OrtEnv*)env_);
  session_ = nullptr;
  env_ = nullptr;
  ready_ = false;
}

// 关闭推理会话并释放资源
void PoseRuntime::close() {
  std::lock_guard<std::mutex> lk(g_pose_mu);
  close_locked();
}

// 加载 ONNX 模型并初始化会话
bool PoseRuntime::load(const std::string& model_path, const std::string& device) {
  std::lock_guard<std::mutex> lk(g_pose_mu);
  close_locked();
  last_error_.clear();
  if (!file_exists(model_path)) {
    last_error_ = "未找到姿态模型: " + model_path;
    return false;
  }
  if (!ensure_dll()) return false;
  auto api = pose_ort();
  if (!api) { last_error_ = "ONNX Runtime API 版本不兼容"; return false; }

  OrtEnv* env = nullptr;
  if (api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "Pose", &env) != nullptr) {
    last_error_ = "创建姿态 ORT Env 失败";
    return false;
  }
  env_ = env;
  OrtSessionOptions* so = nullptr;
  if (api->CreateSessionOptions(&so) != nullptr) {
    last_error_ = "创建姿态 SessionOptions 失败";
    return false;
  }
  api->SetSessionLogSeverityLevel(so, 3);
  api->SetIntraOpNumThreads(so, 1);
  api->SetInterOpNumThreads(so, 1);
  api->SetSessionExecutionMode(so, ORT_SEQUENTIAL);

  bool dml_ok = false;
  if (device != "cpu") {
    const char* keys[1] = {"device_id"};
    const char* values[1] = {"0"};
    auto st = api->SessionOptionsAppendExecutionProvider(
        so, "DmlExecutionProvider", keys, values, 1);
    if (st == nullptr) dml_ok = true;
    else {
      log_warn(std::string("姿态检测 DirectML 不可用，回退 CPU: ") + api->GetErrorMessage(st));
      api->ReleaseStatus(st);
    }
  }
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
  backend_ = dml_ok ? "ONNX Runtime · DirectML" : "ONNX Runtime · CPU";
  ready_ = true;
  return true;
}

// 执行一轮多通道检测并输出融合判定结果
bool PoseRuntime::detect(const cv::Mat& frame_bgr, float min_conf,
                         std::vector<YoloCandidate>& out) {
  out.clear();
  std::lock_guard<std::mutex> lk(g_pose_mu);
  auto api = pose_ort();
  if (!api || !ready_ || !session_ || frame_bgr.empty()) return false;

  cv::Mat resized;
  cv::resize(frame_bgr, resized, cv::Size(POSE_SIZE, POSE_SIZE), 0, 0, cv::INTER_LINEAR);
  std::vector<float> blob((size_t)POSE_SIZE * POSE_SIZE * 3);
  float* p = blob.data();
  const float scale = 1.0f / 255.0f;
  for (int y = 0; y < POSE_SIZE; ++y) {
    const cv::Vec3b* row = resized.ptr<cv::Vec3b>(y);
    for (int x = 0; x < POSE_SIZE; ++x) {
      p[(0 * POSE_SIZE + y) * POSE_SIZE + x] = row[x][2] * scale;
      p[(1 * POSE_SIZE + y) * POSE_SIZE + x] = row[x][1] * scale;
      p[(2 * POSE_SIZE + y) * POSE_SIZE + x] = row[x][0] * scale;
    }
  }
  OrtAllocator* alloc = nullptr;
  if (api->GetAllocatorWithDefaultOptions(&alloc) != nullptr || !alloc) return false;
  const OrtMemoryInfo* mem_info = nullptr;
  if (api->AllocatorGetInfo(alloc, &mem_info) != nullptr || !mem_info) return false;
  const int64_t dims[4] = {1, 3, POSE_SIZE, POSE_SIZE};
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
    log_warn(std::string("姿态推理失败: ") + api->GetErrorMessage(st));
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
  float* flat = nullptr;
  api->GetTensorMutableData(out_val, (void**)&flat);
  if (total < (size_t)POSE_ROWS * POSE_ANCHORS) {
    api->ReleaseTensorTypeAndShapeInfo(info);
    api->ReleaseValue(out_val);
    return false;
  }
  std::vector<float> data(flat, flat + total);
  api->ReleaseTensorTypeAndShapeInfo(info);
  api->ReleaseValue(out_val);

  float sx = (float)frame_bgr.cols / POSE_SIZE;
  float sy = (float)frame_bgr.rows / POSE_SIZE;
  std::vector<cv::Rect> rects;
  std::vector<float> confs;
  for (int i = 0; i < POSE_ANCHORS; ++i) {
    float conf = data[4 * POSE_ANCHORS + i];
    if (conf < min_conf) continue;
    int visible = 0;
    for (int k = 0; k < 17; ++k)
      if (data[(5 + k * 3 + 2) * POSE_ANCHORS + i] > 0.2f) ++visible;
    if (visible < 5) continue;
    float cx = data[0 * POSE_ANCHORS + i];
    float cy = data[1 * POSE_ANCHORS + i];
    float bw = data[2 * POSE_ANCHORS + i];
    float bh = data[3 * POSE_ANCHORS + i];
    rects.emplace_back((int)std::lround((cx - bw * 0.5f) * sx),
                       (int)std::lround((cy - bh * 0.5f) * sy),
                       (int)std::lround(bw * sx), (int)std::lround(bh * sy));
    confs.push_back(conf);
  }
  if (rects.empty()) return true;
  std::vector<int> indices;
  cv::dnn::NMSBoxes(rects, confs, min_conf, 0.45f, indices);
  for (int j : indices) {
    const auto& r = rects[j];
    out.push_back({(float)r.x, (float)r.y, (float)r.width, (float)r.height, confs[j]});
  }
  return true;
}

}  // namespace pl
