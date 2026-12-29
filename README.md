# 云打（fcitx5-yuntype）

云打是 Linux 上的 Fcitx 5 拼音输入增强模块。你可以保持英文键盘，打好拼音再按 **Alt+Space**。短词交给本地输入法选词和翻页，长句交给你配置的 OpenAI 兼容模型转换。云打作为后台模块运行，无需在输入法列表里再添加一项。

## 在 Linux 上安装

云打是由**系统安装的 Fcitx 5** 加载的插件。请先在桌面环境中启用 Fcitx 5，不适用于 IBus 或沙盒内独立运行的 Fcitx。用 `uname -m` 查看架构，用 `grep PRETTY_NAME /etc/os-release` 查看发行版。

从 [Releases](https://github.com/ntr5uki/yuntype/releases) 选择对应的安装包及同名 `.sha256` 文件，放在同一目录。不同发行版或版本的包请勿混装。

- **Arch Linux**：`.pkg.tar.zst`，仅 x86_64。
- **Ubuntu 24.04 / 26.04**：`.deb`，文件名包含 `ubuntu24.04` / `ubuntu26.04`。
- **Debian 12 / 13**：`.deb`，文件名包含 `debian12` / `debian13`。
- **Fedora 44 / 45**：`.rpm`，文件名包含 `fc44` / `fc45`。
- **openSUSE Leap 16.0 / Tumbleweed**：`.rpm`，文件名包含 `leap16.0` / `tumbleweed`。

DEB 中的 `amd64` 对应 x86_64，`arm64` 对应 aarch64。RPM 使用 `x86_64` 或 `aarch64`。衍生版请核对基础发行版和依赖版本，没有单独验证。上述发行版在当前 Release 没有对应文件时，可按下文在本机打包。

在下载目录将 `pkg` 设为实际文件名，校验通过后**只执行适合自己系统的一条安装命令**：

```bash
pkg='fcitx5-yuntype_0.3.0-1.ubuntu24.04_amd64.deb'  # 示例，请替换
sha256sum -c "$pkg.sha256"
```

- Arch：`sudo pacman -U "./$pkg"`
- Ubuntu / Debian：`sudo apt install "./$pkg"`
- Fedora：`sudo dnf install "./$pkg"`
- openSUSE：`sudo zypper install --allow-unsigned-rpm "./$pkg"`（仅对已核验的本地发布包使用）

## 开始使用

重启 Fcitx 5，在应用菜单打开「云打（YunType）设置」，或运行 `fcitx5-yuntype-config`。

1. 在「模型服务」配置接口地址、模型名和 API Key，测试后启用。支持保存和切换多套配置，以及调整思考模式和额外请求 JSON。
2. 在「整句输入 → 本地短拼音」选择当前 Fcitx 5 输入法组里的拼音、双拼或 Rime 等引擎。要用官方拼音，Debian / Ubuntu 安装 `fcitx5-pinyin`，其余系统安装 `fcitx5-chinese-addons`，再把拼音加入输入法组。
3. 输入 `ni mingtian you shijian ma`，按 `Alt+Space` 转换。如果桌面已占用这个组合键，可以在云打设置里改用 `Alt+U` 等快捷键。

## 输入和选词

- **原地转换**。在输入框或终端打好拼音再按快捷键。云打会自动查找光标前后的连续待转换拼音并整体替换（中途移光标改字或移回开头补标记后无需再挪到末尾），也支持转换前台输入法正在预编辑的拼音。应用支持 `SurroundingText` 时，划选一段文字（含中英混合）再按快捷键会优先整体转换选区内容。
- **草稿框**。光标前没有待转换的拼音时，按快捷键打开草稿框。按回车或再次按快捷键提交，按 `Esc` 取消。等待结果时可以继续输入下一句，结果按顺序上屏。
- **本地短词**。默认最多 8 个小写字母，可调至 1–50，空格不计入长度。比如 `wo zai ` 会以 `wozai` 交给本地引擎，选完词自动切回原输入法。按 `Esc` 恢复带空格的原文，草稿框输入会返回草稿。默认选择组内默认输入法，若为键盘则取首个非键盘输入法。找不到可用引擎或选择「云端转换」时走模型转换。
- **固定本地 / 云打标记**。在拼音开头、结尾或首尾成对加上无 Shift 双字符标记（中间可带空格），可跳过自动长度判断并精确界定转换范围：默认 `,,` 固定本地拼音（如 `,,zhonghuarenmin` / `zhonghuarenmin,,` / `,,zhonghua,,`，绕过字母数上限，失败时在状态栏提示原因并自动转云打），默认 `;;` 固定云打（如 `;;qiming` / `qiming;;` / `hello ;;qiming;; world`，不误伤左右英文）。原地转换时，成对标记可紧贴数字或英文，不需要加空格。例如 `8,,nihao,,` 保留 `8`，只把 `nihao` 交给本地拼音；`abc;;nihao;;xyz` 只把 `nihao` 交给云打。光标放在目标组内或紧贴其首尾即可触发，有多组时只转换光标所在的一组。草稿框会实时提示当前路由；可在设置页自定义标记或留空停用。
- **云端候选**。默认对长度不超过 50 的短输入使用候选模式，阈值可设为 0–200，0 表示关闭。每页可设 2–10 项。用数字键或鼠标选词，`0` 对应第十项。方向键移动，`Space` 或 `Enter` 确认，`-` / `=` 或 `PageUp` / `PageDown` 翻页。末页按 `=` 或任意页按 `+` 请求更多候选。`BackSpace` 返回草稿，`Esc` 取消，直接继续打字会先提交高亮项。

## 用 Alt+R 引用原文

划选一段含有人名或术语的文字，按 **Alt+R（Read）**。看到“已加入上下文”后，打好回复的拼音，照常按 `Alt+Space`。例如原文中出现了“齐铭”，模型转换 `qiming` 时就能参考这个写法。

输入框内可以直接使用 `Alt+R`。如果要在浏览器的只读消息区原地按键，请在桌面系统设置中添加自定义快捷键，将 `Alt+R` 绑定到以下命令。也可以在云打设置里复制命令。

```bash
fcitx5-yuntype-config --add-context
```

云打使用输入框选区或 Fcitx 剪贴板模块提供的鼠标选区（PRIMARY），不会用 `Ctrl+C` 剪贴板补位。引用暂存在内存，可跨窗口加入多段，合计最多 2000 个字符。下次提交拼音时会连同引用一起发给配置的模型，短词也会走整句转换。请避免划选密码、密钥等敏感信息。

## 历史和隐私

- 「跨窗口记住近期输入」默认关闭。开启后，云打会记录近期整句、随整句提交的引用和识别到的更正，在后续整句请求中重放历史，便于模型服务复用前缀缓存。旧历史可以压缩为摘要。
- 支持 `SurroundingText` 的应用可通过光标周围的文本识别更正。终端等应用使用短期按键记录追踪局部修改。普通云端短输入候选只使用更正参考，选中非首项或修正上一句时可以记录更正。
- 历史默认在闲置 30 秒后写入 `~/.local/share/fcitx5-yuntype/history.json`，最长等待 300 秒。设置页可清空内存和磁盘历史。模型配置保存在 `~/.config/fcitx5-yuntype/models.json`。两个文件的权限均为 `0600`。

## 构建、测试和发布

按 [贡献指南](CONTRIBUTING.md#本地开发与验证) 安装依赖后，在目标发行版中以普通用户运行以下命令。脚本读取 `VERSION`，执行测试并将原生安装包和校验文件写入 `dist/`。

```bash
./scripts/package-linux.sh
```

单独开发或测试时可以直接使用 CMake。集成测试使用本机模拟服务，无需模型密钥。未安装官方拼音引擎时，本地 CTest 会跳过对应测试。

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
(cd build && dbus-run-session -- ctest --output-on-failure)
```

- 提交到 `master` 的 PR 和合并后的主线都会运行 [Linux CI](.github/workflows/ci.yml)（静态检查、核心与 Fcitx 集成测试、真实拼音引擎测试、设置窗口测试及安装、加载与卸载验证），PR 还会运行 [PR Review Checks](.github/workflows/pr-check.yml)。试用包和校验文件可在该次 Actions 运行的 `yuntype-发行版-架构` 中下载。试用包使用 `-0.运行编号`，同版本正式包使用 `-1`。
- 维护者在 `master` 上推送与 `VERSION` 一致的标签（如 `v0.3.0`）时，[发布工作流](.github/workflows/release.yml) 会重新构建并校验所有目标的安装包，汇总安装包和 SHA256 文件后创建 GitHub Release 草稿。核对后手动发布。

## 贡献、安全与协议

- 欢迎提交 Issue 和 Pull Request，开发与审核流程见 [CONTRIBUTING.md](CONTRIBUTING.md)。
- 安全漏洞请按 [SECURITY.md](SECURITY.md) 通过私密安全公告上报，请勿公开建 Issue。
- 本项目基于 [MIT License](LICENSE) 开源。

早期 Windows 伴随程序已停止维护，源码和原有构建说明保留在 [archive/windows](https://github.com/ntr5uki/yuntype/tree/archive/windows)。
