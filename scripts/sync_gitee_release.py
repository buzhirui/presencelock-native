#!/usr/bin/env python3
"""将 GitHub Release 的安装包与校验和同步到码云镜像 Release。

仅在环境变量 GITEE_TOKEN 存在时运行（私人令牌只需 projects 权限）。
令牌不写入代码、日志或 URL 之外的任何位置；异常信息不会回显令牌。
用法：python scripts/sync_gitee_release.py --tag vX.Y.Z
"""

import argparse
import hashlib
import json
import os
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

API = "https://gitee.com/api/v5"
DEFAULT_REPO = "buzhirui/presencelock-native"
MAX_ATTACHMENT = 100 * 1024 * 1024  # 码云单个附件上限 100 MB


def api(method, path, token, payload=None, timeout=60):
    """调用码云 OpenAPI v5，返回解析后的 JSON；404 的 GET 视作空结果。"""
    url = API + path
    data = None
    headers = {"Authorization": "token " + token}
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json;charset=utf-8"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return json.loads(raw) if raw.strip() else {}
    except urllib.error.HTTPError as exc:
        if exc.code == 404 and method == "GET":
            return {}
        detail = exc.read().decode("utf-8", "replace")[:300]
        raise RuntimeError("码云 API {} {} 失败：HTTP {} {}".format(
            method, path, exc.code, detail)) from exc


def upload_attachment(repo, release_id, token, path):
    """以 multipart/form-data 上传单个 Release 附件。"""
    if path.stat().st_size > MAX_ATTACHMENT:
        raise RuntimeError("附件超过码云 100MB 上限：" + path.name)
    boundary = "----PresenceLockSyncBoundary"
    head = ("--" + boundary + "\r\n"
            'Content-Disposition: form-data; name="file"; filename="' + path.name + '"\r\n'
            "Content-Type: application/octet-stream\r\n\r\n").encode("utf-8")
    tail = ("\r\n--" + boundary + "--\r\n").encode("utf-8")
    body = head + path.read_bytes() + tail
    url = "{}/repos/{}/releases/{}/attach_files?{}".format(
        API, repo, release_id, urllib.parse.urlencode({"access_token": token}))
    req = urllib.request.Request(url, data=body, method="POST", headers={
        "Content-Type": "multipart/form-data; boundary=" + boundary})
    last_err = None
    for attempt in range(2):
        try:
            with urllib.request.urlopen(req, timeout=180) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as exc:
            detail = exc.read().decode("utf-8", "replace")[:300]
            raise RuntimeError("上传 {} 失败：HTTP {} {}".format(
                path.name, exc.code, detail)) from exc
        except Exception as exc:  # 网络抖动时重试一次
            last_err = exc
            if attempt == 0:
                print("~ 上传 {} 网络异常，重试一次：{}".format(path.name, exc))
                continue
    raise RuntimeError("上传 {} 失败：{}".format(path.name, last_err)) from last_err


def ensure_release(repo, tag, token, branch):
    """查找或创建指定 tag 的码云 Release，返回其 id。"""
    rel = api("GET", "/repos/{}/releases/tags/{}".format(repo, tag), token)
    if isinstance(rel, list):
        rel = rel[0] if rel else {}
    if isinstance(rel, dict) and rel.get("id"):
        return rel["id"]
    created = api("POST", "/repos/{}/releases".format(repo), token, {
        "tag_name": tag,
        "name": "PresenceLock " + tag + " · Native",
        "body": "同步自 GitHub Release " + tag,
        "target_commitish": branch,
        "prerelease": False,
    })
    if not created.get("id"):
        raise RuntimeError("创建码云 Release 失败：" + json.dumps(created, ensure_ascii=False)[:300])
    return created["id"]


def existing_attachments(repo, release_id, token):
    """返回该 Release 已有附件名 -> id 映射。"""
    items = api("GET", "/repos/{}/releases/{}/attach_files?per_page=100".format(
        repo, release_id), token)
    if isinstance(items, dict):
        items = items.get("attach_files") or []
    return {str(x["name"]): x.get("id") for x in items
            if isinstance(x, dict) and x.get("name")}


def regenerate_checksums(setup_path, sums_path):
    """按本次待上传的安装包重新生成 SHA256SUMS.txt，避免旧校验和错配导致用户更新校验失败。"""
    digest = hashlib.sha256(setup_path.read_bytes()).hexdigest()
    sums_path.write_text("{}  {}\n".format(digest, setup_path.name), encoding="ascii")
    print("~ 已按安装包重新生成校验和：", digest)


def main():
    ap = argparse.ArgumentParser(description="同步 Release 附件到码云镜像")
    ap.add_argument("--tag", required=True, help="Release 标签，例如 v2.1.25")
    ap.add_argument("--repo", default=DEFAULT_REPO, help="码云仓库 owner/repo")
    ap.add_argument("--branch", default="main", help="Release 基于的分支")
    ap.add_argument("--files", nargs="+", default=["dist/PresenceLock_Setup.exe", "dist/SHA256SUMS.txt"])
    ap.add_argument("--replace", action="store_true", help="删除同名旧附件后重新上传（用于修复错配资产）")
    args = ap.parse_args()

    token = os.environ.get("GITEE_TOKEN", "").strip()
    if not token:
        raise SystemExit("未设置 GITEE_TOKEN，跳过码云同步")

    # 始终以本次安装包为准刷新校验和，避免重编译后沿用旧 SHA256SUMS.txt
    setup = Path("dist/PresenceLock_Setup.exe")
    sums = Path("dist/SHA256SUMS.txt")
    if setup.is_file() and sums.is_file() and setup.name in [Path(f).name for f in args.files]:
        regenerate_checksums(setup, sums)

    release_id = ensure_release(args.repo, args.tag, token, args.branch)
    have = existing_attachments(args.repo, release_id, token)
    for name in args.files:
        path = Path(name)
        if not path.is_file():
            raise SystemExit("缺少待上传文件：" + name)
        if path.name in have:
            if not args.replace:
                print("= 已存在，跳过：", path.name)
                continue
            api("DELETE", "/repos/{}/releases/{}/attach_files/{}".format(
                args.repo, release_id, have[path.name]), token)
            print("- 已删除旧附件：", path.name)
        upload_attachment(args.repo, release_id, token, path)
        print("+ 上传完成：", path.name, path.stat().st_size, "bytes")
    print("码云 Release 同步完成：{}/releases/tag/{}".format(args.repo, args.tag))


if __name__ == "__main__":
    main()
