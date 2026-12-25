// PresenceLock 2.1.25 · Native — 自动更新实现：302 读 tag 避限流、Release 资产与 SHA-256 校验、静默安装与重启
// 文件：update.cpp（由 build_native.py / MSVC x64 编译）

#include "update.h"

#include <cctype>
#include <wincrypt.h>
#include <winhttp.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "advapi32.lib")

namespace pl {
namespace {

constexpr const char* kCheckUrl =
    "https://github.com/buzhirui/presencelock-native/releases/latest";
constexpr const char* kApiBase =
    "https://api.github.com/repos/buzhirui/presencelock-native/releases/tags/";

// 码云 Release API：latest 直接返回 JSON，列表接口用于按 tag 精确取资产
std::string gitee_api_base(const std::string& repo) {
  return std::string("https://gitee.com/api/v5/repos/") +
         (repo.empty() ? UPDATE_GITEE_REPO : repo) + "/releases";
}

struct HttpResult {
  bool ok = false;
  int status = 0;
  std::string location;
  std::string body;
};

bool parse_url(const std::string& url, std::wstring& host, INTERNET_PORT& port,
               std::wstring& path, bool& https) {
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host_buf[256]{};
  wchar_t path_buf[4096]{};
  uc.lpszHostName = host_buf;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path_buf;
  uc.dwUrlPathLength = 4096;
  std::wstring w = to_wide(url);
  if (!WinHttpCrackUrl(w.c_str(), (DWORD)w.size(), 0, &uc)) return false;
  host = host_buf;
  port = uc.nPort ? uc.nPort : (uc.nScheme == INTERNET_SCHEME_HTTPS ? 443 : 80);
  path = path_buf;
  if (uc.lpszExtraInfo && uc.dwExtraInfoLength) path += uc.lpszExtraInfo;
  https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
  return !host.empty();
}

HttpResult http_get(const std::string& url, const std::string& proxy, int timeout_ms,
                    std::function<bool(const char*, size_t)> on_chunk) {
  HttpResult r;
  std::wstring host, path;
  INTERNET_PORT port = 443;
  bool https = true;
  if (!parse_url(url, host, port, path, https)) {
    r.body = "URL 解析失败";
    return r;
  }
  std::wstring wproxy = to_wide(trim(proxy));
  HINTERNET sess = WinHttpOpen(
      to_wide(std::string("Mozilla/5.0 PresenceLock/") + UPDATE_VERSION).c_str(),
      wproxy.empty() ? WINHTTP_ACCESS_TYPE_DEFAULT_PROXY : WINHTTP_ACCESS_TYPE_NAMED_PROXY,
      wproxy.empty() ? WINHTTP_NO_PROXY_NAME : wproxy.c_str(),
      WINHTTP_NO_PROXY_BYPASS, 0);
  if (!sess) { r.body = "WinHttpOpen 失败"; return r; }
  HINTERNET conn = WinHttpConnect(sess, host.c_str(), port, 0);
  if (!conn) { WinHttpCloseHandle(sess); r.body = "WinHttpConnect 失败"; return r; }
  HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     https ? WINHTTP_FLAG_SECURE : 0);
  if (!req) {
    WinHttpCloseHandle(conn); WinHttpCloseHandle(sess);
    r.body = "WinHttpOpenRequest 失败";
    return r;
  }
  DWORD t = (DWORD)timeout_ms;
  WinHttpSetOption(req, WINHTTP_OPTION_CONNECT_TIMEOUT, &t, sizeof(t));
  WinHttpSetOption(req, WINHTTP_OPTION_SEND_TIMEOUT, &t, sizeof(t));
  WinHttpSetOption(req, WINHTTP_OPTION_RECEIVE_TIMEOUT, &t, sizeof(t));
  // WinHTTP 默认不自动跟随重定向，302 的 Location 头可直接读取最新 tag
  if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(req, nullptr)) {
    r.body = "请求失败";
    WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(sess);
    return r;
  }
  DWORD status = 0, sz = sizeof(status);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
  r.status = (int)status;
  DWORD lsz = 0;
  if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                          nullptr, &lsz, WINHTTP_NO_HEADER_INDEX) && lsz > sizeof(wchar_t)) {
    std::wstring loc(lsz / sizeof(wchar_t) + 1, L'\0');
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                            &loc[0], &lsz, WINHTTP_NO_HEADER_INDEX)) {
      r.location = to_utf8(std::wstring(loc.c_str()));
    }
  }
  // 读取 Content-Length，用于识别连接中途断开导致的「半截 200 响应」
  ULONGLONG content_length = 0;
  DWORD cl_sz = sizeof(content_length);
  bool has_content_length =
      WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &content_length, &cl_sz,
                          WINHTTP_NO_HEADER_INDEX) != FALSE;
  char buf[16384];
  DWORD got = 0;
  ULONGLONG total = 0;
  bool transport_error = false;
  bool aborted = false;
  for (;;) {
    if (!WinHttpReadData(req, buf, sizeof(buf), &got)) {
      // WinHttpReadData 正常读完返回 TRUE + got=0；返回 FALSE 且带错误码说明传输中断
      DWORD err = GetLastError();
      if (err != ERROR_SUCCESS) transport_error = true;
      break;
    }
    if (got == 0) break;
    total += got;
    if (on_chunk) {
      if (!on_chunk(buf, got)) { aborted = true; break; }
    } else {
      r.body.append(buf, got);
      if (r.body.size() > 8 * 1024 * 1024) break;
    }
  }
  // 传输中断或实际字节数少于 Content-Length 时视为临时网络失败，交由上层重试
  if (transport_error || aborted || (has_content_length && total < content_length)) {
    r.status = 0;
    r.ok = false;
  } else {
    r.ok = (r.status >= 200 && r.status < 300);
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(sess);
  return r;
}

// 校验候选 tag 是否为真实版本号，避免误匹配 GitHub 页面里的模板占位符 *name
bool valid_version_tag(const std::string& s) {
  if (s.empty() || s.size() > 32) return false;
  std::string t = s;
  if (t[0] == 'v' || t[0] == 'V') t.erase(t.begin());
  if (t.empty() || !isdigit((unsigned char)t[0])) return false;
  int dots = 0;
  for (char c : t) {
    if (c == '.') { ++dots; continue; }
    if (!isdigit((unsigned char)c)) return false;
  }
  return dots >= 1 && dots <= 3;
}

// 从 302 Location 或代理转成的 HTML 响应体中扫描所有 /releases/tag/，取第一个合法版本号
std::string tag_from_url(const std::string& u) {
  const char* marker = "/releases/tag/";
  size_t pos = 0;
  while ((pos = u.find(marker, pos)) != std::string::npos) {
    std::string s = u.substr(pos + strlen(marker));
    auto end = s.find_first_of("?#/\"' <>&\\");
    if (end != std::string::npos) s = s.substr(0, end);
    if (valid_version_tag(s)) return s;
    pos += strlen(marker);
  }
  return {};
}

// 解析 vX.Y.Z 语义版本为三段整数，忽略预发布后缀
std::vector<int> parse_version(const std::string& v) {
  std::string s = trim(v);
  if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
  auto cut = s.find_first_of("-+ ");
  if (cut != std::string::npos) s = s.substr(0, cut);
  std::vector<int> out;
  std::stringstream ss(s);
  std::string part;
  while (std::getline(ss, part, '.')) {
    try { out.push_back(std::stoi(part)); } catch (...) { out.push_back(0); }
  }
  while (out.size() < 3) out.push_back(0);
  return out;
}

struct Sha256 {
  HCRYPTPROV prov = 0;
  HCRYPTHASH hash = 0;
  bool ok = false;
  Sha256() {
    ok = CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
         CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash);
  }
  ~Sha256() {
    if (hash) CryptDestroyHash(hash);
    if (prov) CryptReleaseContext(prov, 0);
  }
  void update(const char* data, size_t len) {
    if (ok && len) CryptHashData(hash, (const BYTE*)data, (DWORD)len, 0);  // 流式喂入文件块，避免大安装包一次性占用内存
  }
  std::string hex() {
    if (!ok) return {};
    DWORD len = 0;
    if (!CryptGetHashParam(hash, HP_HASHVAL, nullptr, &len, 0)) return {};
    std::vector<BYTE> b(len);
    if (!CryptGetHashParam(hash, HP_HASHVAL, b.data(), &len, 0)) return {};
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (BYTE x : b) { out.push_back(digits[x >> 4]); out.push_back(digits[x & 15]); }
    return out;
  }
};

// 从 SHA256SUMS.txt 中按文件名提取 64 位十六进制校验和
std::string sha256_from_checksums(const std::string& text, const std::string& filename) {
  std::stringstream ss(text);
  std::string line;
  while (std::getline(ss, line)) {
    std::string l = trim(line);
    if (l.find(filename) == std::string::npos) continue;
    auto pos = l.find_first_of(" \t");
    if (pos == std::string::npos) continue;
    std::string h = to_lower(trim(l.substr(0, pos)));
    if (h.size() == 64) return h;
  }
  return {};
}

// 取校验和文本：GitHub/码云的 SHA256SUMS.txt 下载链接都会 302 到 CDN，必须跟随重定向
std::string fetch_checksums_text(const std::string& url, const std::string& proxy,
                                 int depth = 0) {
  if (url.empty() || depth > 5) return {};
  HttpResult r = http_get(url, proxy, 15000, nullptr);
  if (r.status == 301 || r.status == 302 || r.status == 303 ||
      r.status == 307 || r.status == 308) {
    if (r.location.empty()) return {};
    return fetch_checksums_text(r.location, proxy, depth + 1);
  }
  return r.ok ? r.body : std::string();
}

}  // namespace

// 构造 GitHub 更新源（releases/latest 与 API 标签地址）
UpdateSource github_source(const std::string& repo) {
  UpdateSource s;
  s.name = "GitHub";
  s.kind = UpdateSourceKind::GitHub;
  s.repo = repo.empty() ? UPDATE_REPO : repo;
  s.check_url = std::string("https://github.com/") + s.repo + "/releases/latest";
  s.api_base = std::string("https://api.github.com/repos/") + s.repo + "/releases/tags/";
  return s;
}

// 构造码云镜像更新源（/api/v5/repos/.../releases）
UpdateSource gitee_source(const std::string& repo) {
  UpdateSource s;
  s.name = "码云";
  s.kind = UpdateSourceKind::Gitee;
  s.repo = repo.empty() ? UPDATE_GITEE_REPO : repo;
  s.check_url = gitee_api_base(s.repo) + "/latest";
  s.api_base = gitee_api_base(s.repo);
  return s;
}

// 构造用户自定义更新镜像源
UpdateSource custom_source(const std::string& check_url, const std::string& api_base) {
  UpdateSource s;
  s.name = "自定义镜像";
  s.kind = UpdateSourceKind::Custom;
  s.check_url = check_url;
  s.api_base = api_base;
  return s;
}

// 探测单个更新源的最新合法版本 tag；兼容 302 跳转与代理返回 HTML 的场景
std::string latest_release_tag(const std::string& proxy, const UpdateSource& src) {
  HttpResult r;
  std::string tag;
  std::string check_url = src.check_url.empty()
      ? (src.kind == UpdateSourceKind::Gitee ? gitee_api_base(src.repo) + "/latest" : kCheckUrl)
      : src.check_url;
  for (int attempt = 0; attempt < 3; ++attempt) {
    r = http_get(check_url, proxy, 12000, nullptr);
    if (src.kind == UpdateSourceKind::Gitee && r.ok && !r.body.empty() && r.body[0] == '{') {
      json j = json::parse(r.body, nullptr, false);
      if (!j.is_discarded() && j.is_object()) tag = j.value("tag_name", "");
    } else {
      tag = tag_from_url(r.location);
      if (tag.empty()) tag = tag_from_url(r.body);  // 部分代理会把 302 转成 HTML 跳转，退回响应体解析 tag
    }
    if (!tag.empty() || (r.status != 0 && r.status < 500)) break;
    log_warn("检查 " + (src.name.empty() ? "GitHub" : src.name) +
             " 更新遇到临时网络错误，重试中：status=" + std::to_string(r.status));
  }
  log_info("检查 " + (src.name.empty() ? "GitHub" : src.name) +
           " 更新：status=" + std::to_string(r.status) +
           " tag=" + (tag.empty() ? "(无)" : tag));
  return tag;
}

// 比较候选 tag 与当前程序版本，判断是否为可安装的新版本
bool update_is_newer(const std::string& tag, const std::string& current) {
  auto a = parse_version(tag), b = parse_version(current);
  if (a.empty() || b.empty() || tag.empty()) return false;
  return a > b;
}

// 从码云 Release 资产列表中解析指定文件下载地址与 SHA-256
void parse_gitee_release(const json& rel, const std::string& tag,
                         const std::string& repo, UpdateRelease& out,
                         const std::string& proxy) {
  out.tag = rel.value("tag_name", tag);
  out.name = rel.value("name", tag);
  out.notes = rel.value("body", "");
  std::string sums_url;
  for (const char* key : {"assets", "attach_files"}) {
    if (!rel.contains(key) || !rel[key].is_array()) continue;
    for (const auto& a : rel[key]) {
      std::string name = a.value("name", "");
      std::string url;
      for (const char* uk : {"browser_download_url", "download_url", "url"}) {
        std::string u = a.value(uk, "");
        if (u.rfind("http", 0) == 0) { url = u; break; }
      }
      if (url.empty()) {
        url = std::string("https://gitee.com/") + repo + "/releases/download/" + tag + "/" + name;
      }
      std::string digest = a.value("digest", "");
      if (digest.empty()) digest = a.value("sha256", "");
      if (name == "PresenceLock_Setup.exe") {
        out.setup_url = url;
        if (digest.rfind("sha256:", 0) == 0) out.sha256 = to_lower(digest.substr(7));
        else if (digest.size() == 64) out.sha256 = to_lower(digest);
      } else if (name == "SHA256SUMS.txt") {
        sums_url = url;
      }
    }
  }
  if (out.setup_url.empty()) {
    out.setup_url = std::string("https://gitee.com/") + repo +
                    "/releases/download/" + tag + "/PresenceLock_Setup.exe";
  }
  if (out.sha256.empty() && !sums_url.empty()) {
    // 校验和文件用于在安装前验真，防止下载被篡改；需跟随 302 到附件下载地址
    std::string text = fetch_checksums_text(sums_url, proxy);
    if (!text.empty()) out.sha256 = sha256_from_checksums(text, "PresenceLock_Setup.exe");
  }
}

bool fetch_release_info(const std::string& tag, UpdateRelease& out,
                        const std::string& proxy, const UpdateSource& src) {
  if (tag.empty()) return false;
  if (src.kind == UpdateSourceKind::Gitee) {
    std::string repo = src.repo.empty() ? UPDATE_GITEE_REPO : src.repo;
    std::string api = src.api_base.empty() ? gitee_api_base(repo) : src.api_base;
    auto r = http_get(api, proxy, 15000, nullptr);
    if (!r.ok || r.body.empty() || (r.body[0] != '[' && r.body[0] != '{')) {
      log_warn("获取码云 Release 信息失败：status=" + std::to_string(r.status));
      return false;
    }
    json j = json::parse(r.body, nullptr, false);
    if (j.is_discarded()) return false;
    json rel;
    if (j.is_array()) {
      for (const auto& item : j) {
        if (item.is_object() && item.value("tag_name", "") == tag) { rel = item; break; }
      }
    } else if (j.is_object() && j.value("tag_name", "") == tag) {
      rel = j;
    }
    if (rel.is_null()) {
      log_warn("码云 Release 列表中未找到 " + tag);
      return false;
    }
    parse_gitee_release(rel, tag, repo, out, proxy);
    if (out.setup_url.empty() || out.sha256.size() != 64) {
      log_warn("码云 Release " + tag + " 缺少安装包或有效 SHA-256，拒绝更新");
      return false;
    }
    return true;
  }
  std::string api_base = src.api_base.empty() ? kApiBase : src.api_base;
  auto r = http_get(api_base + tag, proxy, 15000, nullptr);
  if (!r.ok || r.body.empty() || r.body[0] != '{') {
    log_warn("获取 Release 信息失败：status=" + std::to_string(r.status));
    return false;
  }
  json j = json::parse(r.body, nullptr, false);
  if (j.is_discarded() || !j.is_object() || !j.contains("assets")) return false;
  out.tag = j.value("tag_name", tag);
  out.name = j.value("name", tag);
  out.notes = j.value("body", "");
  std::string sums_url;
  for (const auto& a : j["assets"]) {
    std::string name = a.value("name", "");
    std::string url = a.value("browser_download_url", "");
    if (name == "PresenceLock_Setup.exe") {
      out.setup_url = url;
      std::string digest = a.value("digest", "");
      if (digest.rfind("sha256:", 0) == 0) out.sha256 = to_lower(digest.substr(7));
    } else if (name == "SHA256SUMS.txt") {  // 校验和文件用于在安装前验真，防止下载被篡改
      sums_url = url;
    }
  }
  if (out.setup_url.empty()) {
    log_warn("Release " + tag + " 中没有 PresenceLock_Setup.exe");
    return false;
  }
  if (out.sha256.empty() && !sums_url.empty()) {
    std::string text = fetch_checksums_text(sums_url, proxy);
    if (!text.empty()) out.sha256 = sha256_from_checksums(text, "PresenceLock_Setup.exe");
  }
  if (out.sha256.size() != 64) {
    log_warn("Release " + tag + " 缺少有效 SHA-256 校验值，拒绝更新");
    return false;
  }
  return true;
}

// 流式下载并校验 SHA-256；GitHub Release 下载链接会 302 到 CDN，需跟随重定向
bool download_and_verify(const std::string& url, const std::string& dest,
                         const std::string& expected_sha256, const std::string& proxy,
                         int depth) {
  if (depth > 5) { log_warn("更新包重定向次数过多"); return false; }
  std::error_code ec;
  fs::create_directories(fs::u8path(dirname_of(dest)), ec);
  // 代理偶发 502/连接中断，传输层失败时最多重试 2 次；超时不宜过长，便于尽快切到备用镜像
  for (int attempt = 0; attempt < 2; ++attempt) {
    Sha256 sha;
    if (!sha.ok) { log_warn("SHA-256 初始化失败"); return false; }
    HttpResult r;
    {
      std::ofstream f(fs::u8path(dest), std::ios::binary | std::ios::trunc);
      if (!f) { log_warn("无法写入更新包：" + dest); return false; }
      r = http_get(url, proxy, 45000, [&](const char* data, size_t len) {
        sha.update(data, len);
        f.write(data, (std::streamsize)len);
        return (bool)f;
      });
      f.close();
    }
    // WinHTTP 不自动跟随重定向，按 Location 重新请求并重新计算哈希
    if (r.status == 301 || r.status == 302 || r.status == 303 ||
        r.status == 307 || r.status == 308) {
      fs::remove(fs::u8path(dest), ec);
      if (r.location.empty()) { log_warn("更新包重定向缺少 Location"); return false; }
      log_info("更新包重定向到 CDN，继续下载");
      return download_and_verify(r.location, dest, expected_sha256, proxy, depth + 1);
    }
    if (!r.ok) {
      fs::remove(fs::u8path(dest), ec);
      bool transient = (r.status == 0 || r.status >= 500);
      if (!transient || attempt == 1) {
        log_warn("下载安装包失败：status=" + std::to_string(r.status));
        return false;
      }
      log_warn("下载安装包遇到临时网络错误，重试中：status=" + std::to_string(r.status));
      continue;
    }
    std::string got = sha.hex();
    if (to_lower(trim(expected_sha256)) != got) {
      fs::remove(fs::u8path(dest), ec);
      log_warn("安装包 SHA-256 校验失败，已删除临时文件");
      return false;
    }
    return true;
  }
  return false;
}

bool http_download_to_file(const std::string& url, const std::string& dest,
                           size_t expect_size, const std::string& proxy,
                           std::function<bool()> cancel, int depth) {
  if (depth > 5) return false;
  std::error_code ec;
  fs::create_directories(fs::u8path(dirname_of(dest)), ec);
  std::string part = dest + ".part";
  size_t total = 0;
  bool ok = false;
  {
    std::ofstream f(fs::u8path(part), std::ios::binary | std::ios::trunc);
    if (!f) { log_warn("无法写入模型文件：" + part); return false; }
    auto r = http_get(url, proxy, 60000, [&](const char* data, size_t len) {
      if (cancel && cancel()) return false;
      f.write(data, (std::streamsize)len);
      total += len;
      return (bool)f;
    });
    f.close();
    // 模型站点通常返回 302 重定向到 CDN，WinHTTP 不自动跟随，此处按 Location 重试
    if ((r.status == 301 || r.status == 302 || r.status == 303 ||
         r.status == 307 || r.status == 308) && !r.location.empty()) {
      fs::remove(fs::u8path(part), ec);
      return http_download_to_file(r.location, dest, expect_size, proxy, cancel, depth + 1);
    }
    ok = r.ok && (!expect_size || total == expect_size) && !(cancel && cancel());
    if (!ok) {
      log_warn("下载文件失败：status=" + std::to_string(r.status) +
               "，size=" + std::to_string(total));
    }
  }
  if (ok) {
    fs::remove(fs::u8path(dest), ec);
    fs::rename(fs::u8path(part), fs::u8path(dest), ec);
    ok = !ec;
  }
  if (!ok) fs::remove(fs::u8path(part), ec);
  return ok;
}

// 启动静默安装器：覆盖安装目录并在结束后自动重启主程序
bool launch_installer(const std::string& setup_path, const std::string& install_dir) {
  std::wstring cmd = L"\"" + to_wide(setup_path) + L"\" --no-gui --install-dir \"" +
                     to_wide(install_dir) + L"\" --restart-app";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE,
                           CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &si, &pi);
  if (!ok) {
    log_warn("启动静默安装器失败 err=" + std::to_string(GetLastError()));
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  log_info("已启动静默安装器，等待覆盖安装并重启");
  return true;
}

}  // namespace pl
