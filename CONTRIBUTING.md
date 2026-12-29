# 贡献指南

欢迎为云打（`fcitx5-yuntype`）提交 Issue 和 Pull Request。

## 反馈问题与提出建议

- 提交前请先在 [Issues](https://github.com/ntr5uki/yuntype/issues) 中搜索是否已有同类讨论。
- 反馈 Bug 时请使用对应的 Issue 模板，尽量提供 YunType 版本、Fcitx 5 版本、发行版、桌面环境（Wayland / X11）、目标应用以及最小复现步骤。
- 请勿在 Issue 或 PR 中附带真实的 API Key、个人密钥或未脱敏的敏感对话内容。
- 如发现安全漏洞，请按 [SECURITY.md](SECURITY.md) 通过私密通道上报，不要公开建 Issue。

## 本地开发与验证

### 安装依赖

以目标发行版自带的 Fcitx、C++20 编译器及 GTK 环境为准。插件最低构建基线为 Fcitx 5.0.21，设置窗口使用 GTK 4、libadwaita ≥ 1.2 和 PyGObject。下面还包括了真拼音引擎、打包及 GUI 冒烟测试依赖。

**Arch Linux**

```bash
sudo pacman -S --needed base-devel cmake dbus curl fcitx5 fcitx5-chinese-addons \
  python python-gobject gtk4 libadwaita xorg-server-xvfb xorg-xauth
```

**Debian / Ubuntu**（Ubuntu 需启用 universe）

```bash
sudo apt update
sudo apt install build-essential cmake pkg-config file libfcitx5core-dev fcitx5-modules-dev \
  fcitx5 fcitx5-pinyin dbus-daemon curl python3-gi gir1.2-gtk-4.0 gir1.2-adw-1 \
  libglib2.0-bin xvfb xauth
```

**Fedora**

```bash
sudo dnf install gcc-c++ make cmake rpm-build fcitx5-devel fcitx5 fcitx5-chinese-addons \
  dbus-daemon curl python3-gobject gobject-introspection gtk4 libadwaita glib2 \
  xorg-x11-server-Xvfb xorg-x11-xauth
```

**openSUSE**

```bash
sudo zypper install gcc-c++ make cmake rpm-build fcitx5-devel fcitx5 fcitx5-chinese-addons \
  dbus-1-daemon curl python3 python3-gobject typelib-1_0-Gtk-4_0 typelib-1_0-Adw-1 \
  glib2-tools xorg-x11-server-Xvfb xvfb-run xauth google-noto-sans-sc-fonts
```

### 编译并运行全部测试

集成测试使用本机模拟服务，无需配置真实模型 API Key：

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
(cd build && dbus-run-session -- ctest --output-on-failure)
```

如果本地只修改了设置界面，也可以单独运行自检：

```bash
python3 settings/fcitx5-yuntype-config --self-test
```

### 原生打包与加载校验

以普通用户运行 `./scripts/package-linux.sh [包修订号] [输出目录]`，默认修订号为 `1`，目录为 `dist/`。Arch 使用 makepkg；DEB、RPM 使用 [CPack](packaging/Linux.cmake) 和系统打包工具。不要覆盖 Fcitx 的插件目录。Arch 可额外在不安装的情况下运行 `./scripts/check-arch-package.sh 路径.pkg.tar.zst`。

要复现 CI，可以在两个一次性 Docker 容器中分别构建和安装。将镜像名换成 [CI 矩阵](.github/workflows/ci.yml) 中的对应项。输出目录必须为空，不会在宿主机安装或卸载软件。

```bash
image=debian:12
out=$(mktemp -d)
docker run --rm -v "$PWD:/src:ro" -v "$out:/packages" "$image" bash /src/scripts/ci-linux.sh build 1
docker run --rm -v "$PWD:/src:ro" -v "$out:/packages:ro" "$image" bash /src/scripts/ci-linux.sh check 1
```

`--self-test` 只检查设置脚本的非 GUI 逻辑。安装验证还会用 Xvfb 打开设置窗口、切换页面并刷新模型列表，随后在独立 D-Bus 会话中检查 Fcitx 实际加载的模块及版本。桌面快捷键、Wayland 选区和原地替换仍需在真实桌面手动验证。

## 代码规范

- **换行与编码**：统一使用 UTF-8 与 LF（见 `.editorconfig` / `.gitattributes`）。
- **C++（`core/`、`src/`、`test/`）**：
  - 使用 C++20，确保在 `-Wall -Wextra` 下无新增编译警告。
  - 遵循根目录 `.clang-format` 规则；提交前可用 `git clang-format` 检查自己改动的行。
  - 修改 `core/` 或 `src/` 的核心逻辑时，请补充或更新 `test/test_core.cpp` / `test/test_yuntype.cpp` 中的测试用例。
- **Python（`settings/fcitx5-yuntype-config`、`scripts/pr-check.py`）**：
  - 需通过 `python3 -m py_compile`、`ruff check` 以及设置界面的 `--self-test`。
- **Shell 脚本（`scripts/*.sh`）**：
  - 需通过 `shellcheck` 检查，保持 `set -euo pipefail`。
- **禁止提交的文件**：
  - 不要提交构建目录（`build/`、`dist/`）、安装包及其校验文件（`*.pkg.tar.zst`、`*.deb`、`*.rpm`）、本地密钥或运行状态文件（`api.key`、`models.json`、`history.json`）。

## 分支与 Pull Request 流程

1. 从 `master` 拉出新分支进行开发，保持单个 PR 职责单一、改动聚焦。
2. 建议提交信息遵循 Conventional Commits 风格，例如：`feat:`、`fix:`、`refactor:`、`docs:`、`test:`、`ci:`、`chore:`。
3. 普通功能或修复 PR **不要**修改 `VERSION`（版本号由维护者在发版时统一更新）。
4. 提交 PR 时请按模板填写变更说明与验证方式。

### 自动化审核与合并

每个提交到 `master` 的 PR 会自动触发以下检查：

- **Linux CI**：静态检查、各发行版原生编译、单元测试、Fcitx 集成与拼音测试、打包和干净环境安装 / 加载 / 卸载。PR 检查全部 x86_64 目标；主线、手动运行和标签发布还在原生 ARM64 runner 上检查 DEB / RPM。
- **PR Review Checks**：自动检查是否误提交敏感文件或构建产物、审查 C++ 改动行格式、汇总高风险变更路径与测试覆盖提示。

所有必需检查通过并经 `CODEOWNERS`（`@ntr5uki`）审核批准后即可合并。
