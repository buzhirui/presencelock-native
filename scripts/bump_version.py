#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""版本号统一递增脚本：仅在正式打包发布时调用，避免开发改动频繁升版、频繁提示用户更新。

用法：
  python scripts/bump_version.py                       # 补丁号 +1（x.y.z -> x.y.(z+1)）
  python scripts/bump_version.py --set 2.2.0           # 指定版本号
  python scripts/bump_version.py --note "更新说明"      # 同时写入 README 版本记录
  python scripts/bump_version.py --dry-run             # 只预览，不写文件
  python build_native.py --release --note "更新说明"    # 打包时自动升版并编译

单一真源：setup_app.py 中的 APP_VERSION。
"""

import argparse
import pathlib
import re
import sys

# Windows runners / PowerShell 管道可能使用 cp1252 等非 UTF-8 编码，避免中文日志触发 UnicodeEncodeError
for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, "reconfigure"):
        _stream.reconfigure(encoding="utf-8", errors="replace")

ROOT = pathlib.Path(__file__).resolve().parent.parent
# .github 下的工作流文件保留原样：仅注释里的版本号无需随版本递增，
# 且更新 workflow 文件会受 GitHub PAT 的 workflow scope 限制导致推送被拒
SKIP_DIRS = {".git", ".github", "dist", "_deps", "__pycache__", "winget", "_ui_preview", "build"}
TEXT_SUFFIXES = {".cpp", ".h", ".py", ".spec", ".html", ".css", ".js", ".md", ".yml"}

VERSION_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)$")


def read_current():
    path = ROOT / "setup_app.py"
    m = re.search(r'^APP_VERSION\s*=\s*"(\d+\.\d+\.\d+)"', path.read_text(encoding="utf-8"), re.M)
    if not m:
        raise SystemExit(f"无法从 {path} 读取 APP_VERSION")
    return m.group(1)


def key_files():
    return {
        ROOT / "setup_app.py": (r'(APP_VERSION\s*=\s*")\d+\.\d+\.\d+(")', r"\g<1>{v}\g<2>"),
        ROOT / "cpp" / "update.h": (r'(constexpr const char\* UPDATE_VERSION\s*=\s*")\d+\.\d+\.\d+(")', r"\g<1>{v}\g<2>"),
        ROOT / "cpp" / "app.h": (r'(std::string app_version_ = ")\d+\.\d+\.\d+( · Native")', r"\g<1>{v}\g<2>"),
        ROOT / "electron" / "index.html": (r'(<span id="about-version">)\d+\.\d+\.\d+( · Native</span>)', r"\g<1>{v}\g<2>"),
    }


def iter_source_files():
    for p in ROOT.rglob("*"):
        if not p.is_file() or any(part in SKIP_DIRS for part in p.relative_to(ROOT).parts):
            continue
        if p.suffix in TEXT_SUFFIXES:
            yield p


def check_consistency(old):
    """确认关键版本常量与单一真源一致，防止误覆盖手工改动。"""
    for path, (pat, _) in key_files().items():
        text = path.read_text(encoding="utf-8")
        if old not in text or not re.search(pat, text):
            raise SystemExit(f"版本不一致：{path.relative_to(ROOT)} 中未找到 {old} 对应的版本定义")
    for path in (ROOT / "cpp" / "update.h", ROOT / "cpp" / "app.h"):
        text = path.read_text(encoding="utf-8")
        if len(re.findall(re.escape(old), text)) > 2:
            raise SystemExit(f"版本字符串出现过多：{path.relative_to(ROOT)}")


def add_readme_entry(new, note):
    path = ROOT / "README.md"
    text = path.read_text(encoding="utf-8")
    marker = "## 版本\n\n"
    idx = text.find(marker)
    if idx < 0:
        return None
    start = idx + len(marker)
    bullet = f"- `{new} · Native`：{note or '正式打包发布版本'}\n"
    return text[:start] + bullet + text[start:]


def main(argv=None):
    ap = argparse.ArgumentParser(description="仅在正式打包时统一升级 PresenceLock 版本号")
    group = ap.add_mutually_exclusive_group()
    group.add_argument("--inc", action="store_true", help="补丁号 +1（默认）")
    group.add_argument("--set", dest="version", help="指定新版本号 x.y.z")
    ap.add_argument("--note", default="", help="写入 README 版本记录的说明")
    ap.add_argument("--dry-run", action="store_true", help="只预览不写入")
    args = ap.parse_args(argv)

    old = read_current()
    m = VERSION_RE.match(args.version) if args.version else VERSION_RE.match(old)
    if not m:
        raise SystemExit(f"版本号格式必须是 x.y.z：{args.version}")
    if args.version:
        new = args.version
    else:
        new = f"{m.group(1)}.{m.group(2)}.{int(m.group(3)) + 1}"
    if new == old:
        # CI 打 v* 标签时会传入 --set <tag版本>；若本地打包已预先升到同一版本，则幂等跳过
        check_consistency(old)
        print(f"版本号已与指定版本一致（{old}），跳过升版")
        return 0

    check_consistency(old)
    changed = []
    for path, (pat, repl) in key_files().items():
        text = path.read_text(encoding="utf-8")
        updated, n = re.subn(pat, repl.format(v=new), text, count=1)
        if n != 1:
            raise SystemExit(f"更新失败：{path.relative_to(ROOT)}")
        # 关键文件自身的头注释也同步升版，避免留下上一版本描述
        updated = updated.replace(old, new)
        changed.append((path, updated, text))

    # 同步源码文件头注释与示例标签中的旧版本号
    for path in iter_source_files():
        if path in {p for p, _, _ in changed} or path.name in {"README.md", "bump_version.py"}:
            continue
        text = path.read_text(encoding="utf-8")
        if old in text:
            updated = text.replace(old, new)
            changed.append((path, updated, text))

    readme = add_readme_entry(new, args.note)
    if readme:
        changed.append((ROOT / "README.md", readme, (ROOT / "README.md").read_text(encoding="utf-8")))

    print(f"版本号：{old} -> {new}" + ("（预览，未写入）" if args.dry_run else ""))
    for path, _, _ in changed:
        print("  " + str(path.relative_to(ROOT)))
    if not args.dry_run:
        for path, updated, _ in changed:
            path.write_text(updated, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
