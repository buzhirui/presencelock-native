// PresenceLock 2.1.15 · Native — 人脸检测运行时实现：动态加载 ONNX Runtime DirectML/CPU 并执行 YuNet/SCRFD 推理
// 文件：face.cpp（由 build_native.py / MSVC x64 编译）

#include "face.h"
#include "../_deps/ort/include/onnxruntime_c_api.h"

namespace pl {

namespace {
using GetApiBaseFn = const OrtApiBase*(ORT_API_CALL*)();
GetApiBaseFn g_face_ort_base = nullptr;
std::mutex g_face_mu;

const OrtApi* face_ort() {
  return g_face_ort_base ? g_face_ort_base()->GetApi(ORT_API_VERSION) : nullptr;
}

constexpr int FACE_SIZE = 640;
}  // namespace

// 返回全局单例实例
FaceRuntime& FaceRuntime::instance() {
  static FaceRuntime inst;
  return inst;
}

// 构造 FaceRuntime：人脸检测运行时，封装 YuNet / SCRFD 的 ONNX 推理
FaceRuntime::FaceRuntime() {}
// 释放 FaceRuntime 持有的资源
FaceRuntime::~FaceRuntime() { close(); }

// 按需动态加载 ONNX Runtime 与 DirectML DLL
bool FaceRuntime::ensure_dll() {
  if (g_face_ort_base) return true;
  std::wstring dll = to_wide(join_path(app_dir(), "onnxruntime.dll"));
  HMODULE h = LoadLibraryW(dll.c_str());
  if (!h) h = LoadLibraryW(L"onnxruntime.dll");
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
  g_face_ort_base = fn;
  return true;
}

// 在持锁状态下释放推理会话内部资源
void FaceRuntime::close_locked() {
  auto api = face_ort();
  if (api && session_) api->ReleaseSession((OrtSession*)session_);
  if (api && env_) api->ReleaseEnv((OrtEnv*)env_);
  session_ = nullptr;
  env_ = nullptr;
  ready_ = false;
}

// 关闭推理会话并释放资源
void FaceRuntime::close() {
  std::lock_guard<std::mutex> lk(g_face_mu);
  close_locked();
}

// 加载 ONNX 模型并初始化会话
bool FaceRuntime::load(const std::string& model_path, const std::string& device,
                       const std::string& kind) {
  std::lock_guard<std::mutex> lk(g_face_mu);
  close_locked();
  last_error_.clear();
  kind_ = (kind == "scrfd") ? "scrfd" : "yunet";
  if (!file_exists(model_path)) {
    last_error_ = "未找到人脸模型: " + model_path;
    return false;
  }
  if (!ensure_dll()) return false;
  auto api = face_ort();
  if (!api) { last_error_ = "ONNX Runtime API 版本不兼容"; return false; }

  OrtEnv* env = nullptr;
  if (api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "FaceYuNet", &env) != nullptr) {
    last_error_ = "创建人脸 ORT Env 失败";
    return false;
  }
  env_ = env;

  OrtSessionOptions* so = nullptr;
  if (api->CreateSessionOptions(&so) != nullptr) {
    last_error_ = "创建人脸 SessionOptions 失败";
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
    if (st == nullptr) {
      dml_ok = true;
    } else {
      log_warn(std::string("人脸检测 DirectML 不可用，回退 CPU: ") + api->GetErrorMessage(st));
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
  if (api->SessionGetInputName(sess, 0, alloc, &in_name) == nullptr) {
    input_name_ = in_name;
    api->AllocatorFree(alloc, in_name);
  }
  model_path_ = model_path;
  device_ = device;
  ready_ = true;
  return true;
}

// 执行一轮多通道检测并输出融合判定结果
bool FaceRuntime::detect(const cv::Mat& frame_bgr, float min_conf,
                         std::vector<FaceBox>& out) {
  out.clear();
  std::lock_guard<std::mutex> lk(g_face_mu);
  auto api = face_ort();
  if (!api || !ready_ || !session_ || frame_bgr.empty()) return false;

  // YuNet: 640x640 BGR 0..255；SCRFD: 640x640 BGR (x-127.5)/128.0
  cv::Mat resized;
  cv::resize(frame_bgr, resized, cv::Size(FACE_SIZE, FACE_SIZE), 0, 0, cv::INTER_LINEAR);
  std::vector<float> blob((size_t)FACE_SIZE * FACE_SIZE * 3);
  float* p = blob.data();
  bool scrfd = (kind_ == "scrfd");
  for (int y = 0; y < FACE_SIZE; ++y) {
    const cv::Vec3b* row = resized.ptr<cv::Vec3b>(y);
    for (int x = 0; x < FACE_SIZE; ++x) {
      for (int c = 0; c < 3; ++c) {
        float v = (float)row[x][c];
        p[(c * FACE_SIZE + y) * FACE_SIZE + x] = scrfd ? (v - 127.5f) / 128.0f : v;
      }
    }
  }

  OrtAllocator* alloc = nullptr;
  if (api->GetAllocatorWithDefaultOptions(&alloc) != nullptr || !alloc) return false;
  const OrtMemoryInfo* mem_info = nullptr;
  if (api->AllocatorGetInfo(alloc, &mem_info) != nullptr || !mem_info) return false;
  const int64_t dims[4] = {1, 3, FACE_SIZE, FACE_SIZE};
  OrtValue* input = nullptr;
  if (api->CreateTensorWithDataAsOrtValue(mem_info, blob.data(), blob.size() * sizeof(float),
                                          dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
                                          &input) != nullptr) return false;

  size_t n_out = 0;
  api->SessionGetOutputCount((OrtSession*)session_, &n_out);
  std::vector<std::string> names;
  names.reserve(n_out);
  std::vector<const char*> out_ptrs;
  for (size_t i = 0; i < n_out; ++i) {
    char* nm = nullptr;
    if (api->SessionGetOutputName((OrtSession*)session_, i, alloc, &nm) != nullptr || !nm) {
      api->ReleaseValue(input);
      return false;
    }
    names.push_back(nm);
    api->AllocatorFree(alloc, nm);
  }
  for (auto& s : names) out_ptrs.push_back(s.c_str());

  const char* in_names[1] = {input_name_.c_str()};
  std::vector<OrtValue*> values(n_out, nullptr);
  auto st = api->Run((OrtSession*)session_, nullptr, in_names,
                     (const OrtValue* const*)&input, 1, out_ptrs.data(), n_out, values.data());
  api->ReleaseValue(input);
  if (st != nullptr) {
    log_warn(std::string(kind_ == "scrfd" ? "SCRFD 人脸推理失败: " : "YuNet 人脸推理失败: ") +
             api->GetErrorMessage(st));
    api->ReleaseStatus(st);
    for (auto* v : values) if (v) api->ReleaseValue(v);
    return false;
  }
  std::vector<float*> data(n_out, nullptr);
  for (size_t i = 0; i < n_out; ++i) {
    if (api->GetTensorMutableData(values[i], (void**)&data[i]) != nullptr) data[i] = nullptr;
  }
  auto find = [&](const std::string& nm) -> float* {
    for (size_t i = 0; i < names.size(); ++i) if (names[i] == nm) return data[i];
    return nullptr;
  };

  float sx = (float)frame_bgr.cols / FACE_SIZE;
  float sy = (float)frame_bgr.rows / FACE_SIZE;
  std::vector<cv::Rect> rects;
  std::vector<float> confs;
  const int strides[3] = {8, 16, 32};
  if (scrfd) {
    for (int k = 0; k < 3; ++k) {
      int stride = strides[k], gw = FACE_SIZE / stride;
      float* score = find("score_" + std::to_string(stride));
      float* bb = find("bbox_" + std::to_string(stride));
      if (!score || !bb) continue;
      int n = gw * gw * 2;  // 每网格 2 个 anchor
      for (int i = 0; i < n; ++i) {
        float conf = score[i];
        if (conf < min_conf) continue;
        int cell = i / 2;
        float cx = (cell % gw) * (float)stride;
        float cy = (cell / gw) * (float)stride;
        float x1 = cx - bb[i * 4 + 0] * stride;
        float y1 = cy - bb[i * 4 + 1] * stride;
        float x2 = cx + bb[i * 4 + 2] * stride;
        float y2 = cy + bb[i * 4 + 3] * stride;
        cv::Rect r((int)std::lround(x1 * sx), (int)std::lround(y1 * sy),
                   (int)std::lround((x2 - x1) * sx), (int)std::lround((y2 - y1) * sy));
        if (r.width < 8 || r.height < 8) continue;
        rects.push_back(r);
        confs.push_back(conf);
      }
    }
  } else {
    for (int k = 0; k < 3; ++k) {
      int stride = strides[k], gw = FACE_SIZE / stride, gh = FACE_SIZE / stride;
      float* cls = find("cls_" + std::to_string(stride));
      float* obj = find("obj_" + std::to_string(stride));
      float* bb = find("bbox_" + std::to_string(stride));
      if (!cls || !obj || !bb) continue;
      int n = gw * gh;
      for (int i = 0; i < n; ++i) {
        float c = std::min(1.0f, std::max(0.0f, cls[i]));
        float o = std::min(1.0f, std::max(0.0f, obj[i]));
        float score = std::sqrt(c * o);
        if (score < min_conf) continue;
        int col = i % gw, row = i / gw;
        float cx = (col + bb[i * 4 + 0]) * stride;
        float cy = (row + bb[i * 4 + 1]) * stride;
        float bw = std::exp(std::min(10.0f, bb[i * 4 + 2])) * stride;
        float bh = std::exp(std::min(10.0f, bb[i * 4 + 3])) * stride;
        int x = (int)std::lround((cx - bw * 0.5f) * sx);
        int y = (int)std::lround((cy - bh * 0.5f) * sy);
        int w = (int)std::lround(bw * sx);
        int h = (int)std::lround(bh * sy);
        rects.emplace_back(x, y, w, h);
        confs.push_back(score);
      }
    }
  }
  for (auto* v : values) if (v) api->ReleaseValue(v);

  if (rects.empty()) return true;
  std::vector<int> indices;
  cv::dnn::NMSBoxes(rects, confs, min_conf, scrfd ? 0.40f : 0.30f, indices);
  for (int j : indices) {
    const auto& r = rects[j];
    out.push_back({(float)r.x, (float)r.y, (float)r.width, (float)r.height, confs[j]});
  }
  return true;
}

}  // namespace pl
