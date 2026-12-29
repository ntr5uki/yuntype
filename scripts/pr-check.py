#!/usr/bin/env python3
"""Automated pull request hygiene, security, and style audit for fcitx5-yuntype."""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
from typing import Iterable

CPP_EXTENSIONS = {".h", ".hpp", ".hh", ".c", ".cc", ".cpp", ".cxx"}

FORBIDDEN_DIR_PREFIXES = (
    "build/",
    "dist/",
    "skills/",
    "__pycache__/",
)

FORBIDDEN_SUFFIXES = (
    ".pkg.tar.zst",
    ".pkg.tar.zst.sha256",
    ".deb",
    ".deb.sha256",
    ".rpm",
    ".rpm.sha256",
    ".so",
    ".o",
    ".a",
    ".pyc",
)

FORBIDDEN_BASENAMES = {
    "api.key",
    "translate.key",
    "models.json",
    "history.json",
    ".env",
}

SECRET_PATTERNS: list[tuple[str, re.Pattern[str]]] = [
    (
        "Private key block",
        re.compile(r"-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----"),
    ),
    (
        "GitHub personal access token",
        re.compile(r"\b(?:ghp|gho|ghu|ghs|ghr)_[A-Za-z0-9]{30,}\b"),
    ),
    (
        "GitHub fine-grained token",
        re.compile(r"\bgithub_pat_[A-Za-z0-9_]{30,}\b"),
    ),
    (
        "API secret key (sk-...)",
        re.compile(r"\bsk-(?:proj-)?[A-Za-z0-9_-]{24,}\b"),
    ),
]

PLACEHOLDER_KEY_HINTS = ("example", "placeholder", "dummy", "fake", "sample", "test", "xxxx", "0000")

HIGH_RISK_RULES: list[tuple[str, str]] = [
    (".github/workflows/", "CI / 发布工作流（需重点审查权限与命令注入）"),
    ("scripts/", "打包与自动化脚本"),
    ("packaging/", "原生安装包元数据和依赖"),
    ("CMakeLists.txt", "构建与安装目标配置"),
    ("core/llm_client.", "网络请求、API Key 处理与提示词构造"),
    ("VERSION", "版本号文件（普通功能/修复 PR 通常不应修改）"),
    ("LICENSE", "开源协议文件"),
    (".github/CODEOWNERS", "代码所有者审核规则"),
]

HTML_COMMENT_RE = re.compile(r"<!--.*?-->", re.DOTALL)


def gh_escape(text: str) -> str:
    return text.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def emit_annotation(level: str, message: str, file_path: str | None = None, line: int | None = None) -> None:
    if os.environ.get("GITHUB_ACTIONS") == "true":
        parts = []
        if file_path:
            parts.append(f"file={file_path}")
        if line is not None:
            parts.append(f"line={line}")
        meta = f" {','.join(parts)}" if parts else ""
        print(f"::{level}{meta}::{gh_escape(message)}")
    else:
        loc = f" ({file_path}:{line})" if file_path and line else (f" ({file_path})" if file_path else "")
        print(f"[{level.upper()}]{loc} {message}")


def run_git(*args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", *args],
        text=True,
        capture_output=True,
        check=check,
    )


def resolve_commits(base: str | None, head: str | None) -> tuple[str, str]:
    resolved_head = head or "HEAD"
    resolved_base = base
    if resolved_base:
        probe = run_git("cat-file", "-e", f"{resolved_base}^{{commit}}", check=False)
        if probe.returncode != 0:
            resolved_base = None
    if resolved_head:
        probe = run_git("cat-file", "-e", f"{resolved_head}^{{commit}}", check=False)
        if probe.returncode != 0:
            resolved_head = "HEAD"
    if not resolved_base:
        parents = run_git("rev-list", "--parents", "-n", "1", "HEAD", check=False).stdout.split()
        if len(parents) >= 3:
            # GitHub pull_request checkout is a synthetic merge commit: HEAD^1=base, HEAD^2=head
            resolved_base = parents[1]
            resolved_head = parents[2]
        elif len(parents) == 2:
            resolved_base = parents[1]
        else:
            resolved_base = "HEAD"
    return resolved_base, resolved_head


def is_forbidden_path(path: str) -> str | None:
    norm = path.replace("\\", "/").lstrip("./")
    for prefix in FORBIDDEN_DIR_PREFIXES:
        if norm.startswith(prefix) or f"/{prefix}" in norm:
            return f"禁止提交构建/本地目录文件（匹配 `{prefix}`）"
    lower = norm.lower()
    for suffix in FORBIDDEN_SUFFIXES:
        if lower.endswith(suffix):
            return f"禁止提交二进制或打包产物（匹配 `*{suffix}`）"
    name = pathlib.PurePosixPath(norm).name.lower()
    if name in FORBIDDEN_BASENAMES or (name.startswith(".env.") and name != ".env.example"):
        return f"禁止提交本地配置或敏感文件（`{name}`）"
    if (name.endswith(".pem") or name.endswith(".key")) and not norm.startswith("test/"):
        return f"疑似密钥文件（`{name}`）"
    return None


def scan_added_lines_for_secrets(diff_text: str) -> list[tuple[str, int, str]]:
    findings: list[tuple[str, int, str]] = []
    current_file: str | None = None
    new_line = 0
    hunk_re = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")

    for raw_line in diff_text.splitlines():
        if raw_line.startswith("+++ b/"):
            current_file = raw_line[6:]
            continue
        if raw_line.startswith("+++ /dev/null"):
            current_file = None
            continue
        m = hunk_re.match(raw_line)
        if m:
            new_line = int(m.group(1))
            continue
        if raw_line.startswith("+") and not raw_line.startswith("+++"):
            content = raw_line[1:]
            if current_file and not current_file.startswith("test/") and current_file != "scripts/pr-check.py":
                lowered = content.lower()
                for label, pattern in SECRET_PATTERNS:
                    match = pattern.search(content)
                    if match:
                        token_lower = match.group(0).lower()
                        if any(hint in token_lower or hint in lowered for hint in PLACEHOLDER_KEY_HINTS):
                            continue
                        findings.append((current_file, new_line, label))
            new_line += 1
        elif not raw_line.startswith("-"):
            new_line += 1
    return findings


def classify_subsystem(path: str) -> str:
    if path.startswith("core/"):
        return "core"
    if path.startswith("src/") or path.startswith("conf/") or path.startswith("data/"):
        return "fcitx5-addon"
    if path.startswith("settings/"):
        return "settings-ui"
    if path.startswith("test/"):
        return "tests"
    if path.startswith(("scripts/", "packaging/")) or path == "CMakeLists.txt":
        return "build-packaging"
    if path.startswith(".github/"):
        return "github-ci"
    if path.endswith(".md") or path in {"LICENSE", "VERSION"}:
        return "docs-meta"
    return "other"


def detect_high_risk_paths(paths: Iterable[str]) -> list[tuple[str, str]]:
    hits: list[tuple[str, str]] = []
    for path in paths:
        for prefix, reason in HIGH_RISK_RULES:
            if path == prefix or path.startswith(prefix):
                hits.append((path, reason))
                break
    return hits


def has_meaningful_pr_body(body: str) -> bool:
    stripped = HTML_COMMENT_RE.sub("", body or "")
    meaningful_lines = []
    for line in stripped.splitlines():
        s = line.strip()
        if not s:
            continue
        if s.startswith("#"):
            continue
        if re.match(r"^[-*]\s*\[\s*\]\s*", s):
            continue
        meaningful_lines.append(s)
    return len("".join(meaningful_lines)) >= 8


def load_pr_metadata() -> dict[str, object] | None:
    event_path = os.environ.get("GITHUB_EVENT_PATH")
    if not event_path or not os.path.isfile(event_path):
        return None
    try:
        with open(event_path, encoding="utf-8") as fh:
            data = json.load(fh)
    except (OSError, json.JSONDecodeError):
        return None
    pr = data.get("pull_request")
    return pr if isinstance(pr, dict) else None


def check_cpp_format(base: str, head: str, changed_files: list[str]) -> str | None:
    cpp_files = [
        p for p in changed_files
        if pathlib.PurePosixPath(p).suffix in CPP_EXTENSIONS and pathlib.Path(p).is_file()
    ]
    if not cpp_files:
        return None
    if not shutil.which("git-clang-format") or not shutil.which("clang-format"):
        return None
    proc = subprocess.run(
        ["git", "clang-format", "--diff", base, head, "--", *cpp_files],
        text=True,
        capture_output=True,
        check=False,
    )
    out = proc.stdout.strip()
    if not out or out in {
        "no modified files to format",
        "clang-format did not modify any files",
    }:
        return None
    if "diff --git" not in out and "@@" not in out:
        return None
    return out


def parse_changed_files(base: str, head: str) -> tuple[list[tuple[str, str]], int, int]:
    status_out = run_git("diff", "--name-status", f"{base}...{head}").stdout
    entries: list[tuple[str, str]] = []
    for line in status_out.splitlines():
        if not line.strip():
            continue
        parts = line.split("\t")
        status = parts[0]
        path = parts[-1]
        entries.append((status, path))

    numstat_out = run_git("diff", "--numstat", f"{base}...{head}").stdout
    added = 0
    deleted = 0
    for line in numstat_out.splitlines():
        parts = line.split("\t")
        if len(parts) >= 2 and parts[0].isdigit() and parts[1].isdigit():
            added += int(parts[0])
            deleted += int(parts[1])
    return entries, added, deleted


def write_summary(markdown: str) -> None:
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary_path:
        with open(summary_path, "a", encoding="utf-8") as fh:
            fh.write(markdown)
            if not markdown.endswith("\n"):
                fh.write("\n")
    else:
        print(markdown)


def run_self_test() -> int:
    assert is_forbidden_path("build/libyuntype.so") is not None
    assert is_forbidden_path("dist/fcitx5-yuntype-0.2.2-1-x86_64.pkg.tar.zst") is not None
    for package in ("example.deb", "example.rpm", "example.pkg.tar.zst"):
        assert is_forbidden_path(package) is not None
        assert is_forbidden_path(package + ".sha256") is not None
    assert is_forbidden_path("skills/foo.md") is not None
    assert is_forbidden_path("api.key") is not None
    assert is_forbidden_path("config/.env.local") is not None
    assert is_forbidden_path("config/.env.example") is None
    assert is_forbidden_path("src/yuntype.cpp") is None
    assert is_forbidden_path("test/dummy.key") is None

    fake_diff = "\n".join([
        "diff --git a/src/yuntype.cpp b/src/yuntype.cpp",
        "+++ b/src/yuntype.cpp",
        "@@ -1,2 +1,4 @@",
        " int ok = 1;",
        '+const char *k = "sk-1234567890abcdef1234567890abcdef";',
        '+const char *placeholder = "sk-test-1234567890abcdef1234567890";',
    ])
    findings = scan_added_lines_for_secrets(fake_diff)
    assert len(findings) == 1, findings
    assert findings[0][0] == "src/yuntype.cpp" and findings[0][1] == 2

    assert not has_meaningful_pr_body("## 变更说明\n<!-- comment -->\n- [ ] Bug 修复\n")
    assert has_meaningful_pr_body("## 变更说明\n修复候选框翻页越界问题，并补充集成测试。")

    risks = detect_high_risk_paths(["core/llm_client.cpp", "README.md", ".github/workflows/ci.yml"])
    assert [p for p, _ in risks] == ["core/llm_client.cpp", ".github/workflows/ci.yml"]
    assert classify_subsystem("core/pinyin_util.h") == "core"
    assert classify_subsystem("settings/fcitx5-yuntype-config") == "settings-ui"
    print("pr-check self-test passed")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Automated PR audit for fcitx5-yuntype")
    parser.add_argument("--base", help="Base commit SHA or ref")
    parser.add_argument("--head", help="Head commit SHA or ref")
    parser.add_argument("--self-test", action="store_true", help="Run built-in unit tests")
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    base, head = resolve_commits(args.base, args.head)
    entries, added_lines, deleted_lines = parse_changed_files(base, head)
    active_files = [path for status, path in entries if not status.startswith("D")]
    all_files = [path for _, path in entries]

    errors: list[str] = []
    warnings: list[str] = []
    notices: list[str] = []

    pr = load_pr_metadata()
    if pr is not None:
        title = str(pr.get("title") or "").strip()
        body = str(pr.get("body") or "")
        if not title:
            msg = "PR 标题不能为空。"
            errors.append(msg)
            emit_annotation("error", msg)
        if not has_meaningful_pr_body(body):
            msg = "PR 描述为空或仅保留模板占位内容，请补充变更说明与验证方式。"
            warnings.append(msg)
            emit_annotation("warning", msg)

    for path in active_files:
        reason = is_forbidden_path(path)
        if reason:
            msg = f"{path}: {reason}"
            errors.append(msg)
            emit_annotation("error", reason, file_path=path)

    diff_text = run_git("diff", "--unified=0", f"{base}...{head}").stdout
    for file_path, line_no, label in scan_added_lines_for_secrets(diff_text):
        msg = f"{file_path}:{line_no}: 检测到疑似硬编码密钥（{label}），请移除或改用测试占位符。"
        errors.append(msg)
        emit_annotation("error", msg, file_path=file_path, line=line_no)

    subsystems = sorted({classify_subsystem(p) for p in all_files})
    risks = detect_high_risk_paths(all_files)
    for path, reason in risks:
        if path == "VERSION":
            msg = f"本次 PR 修改了 VERSION（{reason}）。如非发版 PR，请撤销对 VERSION 的改动。"
            warnings.append(msg)
            emit_annotation("warning", msg, file_path=path)

    code_touched = any(p.startswith(("core/", "src/")) for p in all_files)
    tests_touched = any(p.startswith("test/") for p in all_files)
    if code_touched and not tests_touched:
        msg = "本次 PR 修改了 core/ 或 src/，但未改动 test/。请确认是否需要补充单元测试或集成测试。"
        notices.append(msg)
        emit_annotation("notice", msg)

    format_diff = check_cpp_format(base, head, active_files)
    if format_diff:
        msg = f"检测到 C++ 改动行与 .clang-format 不一致，可在本地运行 `git clang-format {base}` 整理格式。"
        warnings.append(msg)
        emit_annotation("warning", msg)

    summary_lines = [
        "## PR 自动审核报告",
        "",
        f"- **变更范围**：`{len(all_files)}` 个文件，`+{added_lines}` / `-{deleted_lines}` 行",
        f"- **涉及模块**：{', '.join(f'`{s}`' for s in subsystems) if subsystems else '无'}",
        f"- **阻断项**：{len(errors)} 个 | **提醒项**：{len(warnings)} 个 | **提示项**：{len(notices)} 个",
        "",
    ]

    if errors:
        summary_lines.append("### 阻断问题（需修复后合并）")
        for item in errors:
            summary_lines.append(f"- ❌ {item}")
        summary_lines.append("")

    if risks:
        summary_lines.append("### 重点审查路径")
        for path, reason in risks:
            summary_lines.append(f"- `{path}`：{reason}")
        summary_lines.append("")

    if warnings:
        summary_lines.append("### 审核提醒")
        for item in warnings:
            summary_lines.append(f"- ⚠️ {item}")
        summary_lines.append("")

    if notices:
        summary_lines.append("### 补充提示")
        for item in notices:
            summary_lines.append(f"- ℹ️ {item}")
        summary_lines.append("")

    if format_diff:
        clipped = format_diff[:4000]
        if len(format_diff) > 4000:
            clipped += "\n... (truncated)"
        summary_lines.extend([
            "<details>",
            "<summary>查看 clang-format 建议改动</summary>",
            "",
            "```diff",
            clipped,
            "```",
            "</details>",
            "",
        ])

    write_summary("\n".join(summary_lines))
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
