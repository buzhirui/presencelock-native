// PresenceLock 2.1.24 · Native — 红外/Hello 摄像头枚举实现：通过 WinRT MediaCapture 在 MTA 线程查询设备分组
// 文件：ir.cpp（由 build_native.py / MSVC x64 编译）

#include "ir.h"
#include <future>
#include <condition_variable>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Capture.h>
#include <winrt/Windows.Media.Capture.Frames.h>
#include <winrt/Windows.Storage.Streams.h>

namespace pl {

namespace {
using namespace winrt;
using namespace Windows::Media::Capture;
using namespace Windows::Media::Capture::Frames;
using namespace Windows::Storage::Streams;

struct Task {
  std::function<void()> fn;
  std::promise<void> done;
};

class MtaExecutor {
 public:
  static MtaExecutor& instance() {
    static MtaExecutor inst;
    return inst;
  }
  void run(std::function<void()> fn) {
    auto t = std::make_shared<Task>();
    t->fn = std::move(fn);
    auto fut = t->done.get_future();
    {
      std::lock_guard<std::mutex> lk(mu_);
      q_.push(t);
    }
    cv_.notify_one();
    fut.wait();
  }
  MtaExecutor() {
    th_ = std::thread([this] {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
      while (true) {
        std::shared_ptr<Task> t;
        {
          std::unique_lock<std::mutex> lk(mu_);
          cv_.wait(lk, [&] { return !q_.empty() || stop_; });
          if (stop_ && q_.empty()) break;
          t = q_.front(); q_.pop();
        }
        try { t->fn(); } catch (...) {}
        t->done.set_value();
      }
    });
  }
  ~MtaExecutor() {
    { std::lock_guard<std::mutex> lk(mu_); stop_ = true; }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
  }

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  std::queue<std::shared_ptr<Task>> q_;
  bool stop_ = false;
  std::thread th_;
};

std::map<std::string, HelloGroupInfo> enum_hello() {
  std::map<std::string, HelloGroupInfo> out;
  auto groups = MediaFrameSourceGroup::FindAllAsync().get();
  for (auto g : groups) {
    MediaFrameSourceInfo color = nullptr, ir = nullptr;
    for (auto info : g.SourceInfos()) {
      if (info.SourceKind() == MediaFrameSourceKind::Color && !color) color = info;
      else if (info.SourceKind() == MediaFrameSourceKind::Infrared && !ir) ir = info;
    }
    if (!color || !ir) continue;
    auto ci = color.DeviceInformation();
    auto ii = ir.DeviceInformation();
    if (!ci || !ii) continue;
    auto color_name = ci.Name();
    auto ir_name = ii.Name();
    auto group_id = g.Id();
    auto group_name = g.DisplayName();
    std::string cname = winrt::to_string(color_name);
    HelloGroupInfo info;
    info.group_id = winrt::to_string(group_id);
    info.group_name = winrt::to_string(group_name);
    info.color_name = cname;
    info.ir_name = winrt::to_string(ir_name);
    out[to_lower(cname)] = info;
  }
  return out;
}

std::map<std::string, HelloGroupInfo> g_hello_cache;
std::mutex g_hello_mu;

}  // namespace

std::map<std::string, HelloGroupInfo> hello_camera_map(bool refresh) {
  std::lock_guard<std::mutex> lk(g_hello_mu);
  if (!refresh && !g_hello_cache.empty()) return g_hello_cache;
  try {
    std::map<std::string, HelloGroupInfo> result;
    MtaExecutor::instance().run([&] { result = enum_hello(); });
    if (!result.empty()) g_hello_cache = result;
    return g_hello_cache;
  } catch (...) {
    return g_hello_cache;
  }
}

struct IRCapture::Impl {
  MediaCapture mc = nullptr;
  MediaFrameReader reader = nullptr;
};

// 构造 IRCapture：红外/Hello 摄像头采集器，通过 WinRT MediaCapture 实现
IRCapture::IRCapture() : impl_(std::make_unique<Impl>()) {}
// 释放 IRCapture 持有的资源
IRCapture::~IRCapture() { close(); }

// 启动异步采集或任务执行
bool IRCapture::start(const std::string& group_id) {
  close();
  group_id_ = group_id;
  std::string err;
  try {
    MtaExecutor::instance().run([&] {
      using namespace winrt;
      using namespace Windows::Media::Capture;
      using namespace Windows::Media::Capture::Frames;
      auto groups = MediaFrameSourceGroup::FindAllAsync().get();
      MediaFrameSourceGroup group = nullptr;
      for (auto g : groups) {
        if (winrt::to_string(g.Id()) == group_id) { group = g; break; }
      }
      if (!group) throw std::runtime_error("未找到 Windows Hello 摄像头组");
      MediaCaptureInitializationSettings settings;
      settings.SourceGroup(group);
      settings.MemoryPreference(MediaCaptureMemoryPreference::Cpu);
      settings.StreamingCaptureMode(StreamingCaptureMode::Video);
      MediaCapture mc;
      mc.InitializeAsync(settings).get();
      MediaFrameSource ir_src = nullptr;
      for (auto& kv : mc.FrameSources()) {
        if (kv.Value().Info().SourceKind() == MediaFrameSourceKind::Infrared) {
          ir_src = kv.Value(); break;
        }
      }
      if (!ir_src) { mc.Close(); throw std::runtime_error("红外源不可用"); }
      auto reader = mc.CreateFrameReaderAsync(ir_src).get();
      reader.StartAsync().get();
      impl_->mc = mc;
      impl_->reader = reader;
    });
    ok_ = true;
    return true;
  } catch (const std::exception& e) {
    err = e.what();
  } catch (const winrt::hresult_error& e) {
    err = winrt::to_string(e.message());
  } catch (...) {
    err = "未知 WinRT 错误";
  }
  last_error_ = err;
  ok_ = false;
  return false;
}

// 把采集帧转换为灰度图供级联分类器使用
cv::Mat IRCapture::read_gray() {
  if (!ok_) return {};
  cv::Mat out;
  try {
    MtaExecutor::instance().run([&] {
      using namespace winrt;
      using namespace Windows::Media::Capture::Frames;
      using namespace Windows::Storage::Streams;
      auto ref = impl_->reader.TryAcquireLatestFrame();
      if (!ref) return;
      auto vb = ref.VideoMediaFrame();
      if (!vb) return;
      auto irf = vb.InfraredMediaFrame();
      illuminated_ = irf && irf.IsIlluminated();
      auto vf = vb.GetVideoFrame();
      auto sb = vf ? vf.SoftwareBitmap() : nullptr;
      if (!sb) return;
      auto pw = sb.PixelWidth();
      auto ph = sb.PixelHeight();
      int w = pw, h = ph;
      if (w <= 0 || h <= 0 || (int64_t)w * h > 4 * 1024 * 1024) return;
      uint32_t n = (uint32_t)(w * h);
      Buffer buf(n);
      sb.CopyToBuffer(buf);
      out.create(h, w, CV_8UC1);
      DataReader::FromBuffer(buf).ReadBytes(array_view<uint8_t>(out.data, out.data + n));
    });
  } catch (...) {
    return {};
  }
  return out;
}

// 关闭推理会话并释放资源
void IRCapture::close() {
  if (!impl_->reader && !impl_->mc) { ok_ = false; return; }
  try {
    MtaExecutor::instance().run([&] {
      try { if (impl_->reader) impl_->reader.Close(); } catch (...) {}
      try { if (impl_->mc) impl_->mc.Close(); } catch (...) {}
      impl_->reader = nullptr;
      impl_->mc = nullptr;
    });
  } catch (...) {}
  ok_ = false;
  illuminated_ = false;
}

}  // namespace pl
