# 云打（fcitx5-yuntype）

云打是 Linux 上的 Fcitx 5 拼音输入增强模块。你可以保持英文键盘，打好拼音再按 **Alt+Space**。短词交给本地输入法选词和翻页，长句交给你配置的 OpenAI 兼容模型转换。云打作为后台模块运行，无需在输入法列表里再添加一项。

## 在 Arch Linux 上安装

从 [Releases](https://github.com/ntr5uki/yuntype/releases) 下载同一版本的 `.pkg.tar.zst` 和 `.sha256` 文件，放到同一目录。以 `0.2.0-1` 为例，在下载目录运行以下命令。

```bash
sha256sum -c fcitx5-yuntype-0.2.0-1-x86_64.pkg.tar.zst.sha256
sudo pacman -U ./fcitx5-yuntype-0.2.0-1-x86_64.pkg.tar.zst
```

重启 Fcitx 5，在应用菜单打开「云打（YunType）设置」，或运行 `fcitx5-yuntype-config`。

1. 在「模型服务」配置接口地址、模型名和 API Key，测试后启用。支持保存和切换多套配置，以及调整思考模式和额外请求 JSON。
2. 在「整句输入 → 本地短拼音」选择当前 Fcitx 5 输入法组里的拼音、双拼或 Rime 等引擎。要用官方拼音，可以安装 `fcitx5-chinese-addons` 并把拼音加入输入法组。
3. 输入 `ni mingtian you shijian ma`，按 `Alt+Space` 转换。如果桌面已占用这个组合键，可以在云打设置里改用 `Alt+U` 等快捷键。

## 输入和选词

- **原地转换**。在输入框或终端打好拼音再按快捷键。云打会替换光标前的拼音，也支持转换前台输入法正在预编辑的拼音。应用支持 `SurroundingText` 时，可以选中一段拼音再转换。
- **草稿框**。光标前没有待转换的拼音时，按快捷键打开草稿框。按回车或再次按快捷键提交，按 `Esc` 取消。等待结果时可以继续输入下一句，结果按顺序上屏。
- **本地短词**。默认最多 8 个小写字母，可调至 1–50，空格不计入长度。比如 `wo zai ` 会以 `wozai` 交给本地引擎，选完词自动切回原输入法。按 `Esc` 恢复带空格的原文，草稿框输入会返回草稿。默认选择组内默认输入法，若为键盘则取首个非键盘输入法。找不到可用引擎或选择「云端转换」时走模型转换。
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

在 Arch Linux x86_64 上安装依赖后，以普通用户运行打包脚本。脚本从 `VERSION` 读取版本号，构建产物在 `dist/`。

```bash
sudo pacman -S --needed base-devel cmake dbus curl fcitx5 fcitx5-chinese-addons python python-gobject gtk4 libadwaita
./scripts/package-arch.sh
./scripts/check-arch-package.sh "dist/fcitx5-yuntype-$(<VERSION)-1-x86_64.pkg.tar.zst"
```

单独开发或测试时可以直接使用 CMake。集成测试使用本机模拟服务，无需模型密钥。未安装官方拼音引擎时，本地 CTest 会跳过对应测试。

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
(cd build && dbus-run-session -- ctest --output-on-failure)
```

- 提交到 `master` 的 PR 和合并后的主线都会运行 [Linux CI](.github/workflows/ci.yml)。CI 会运行核心、Fcitx 集成、真实拼音引擎和设置界面测试，随后从 pacman 包中加载插件。试用包和校验文件可在该次 Actions 运行的 `yuntype-arch-x86_64` 中下载。试用包使用 `-0.运行编号`，同版本正式包使用 `-1`。
- 维护者在 `master` 上推送与 `VERSION` 一致的标签（如 `v0.2.0`）时，[发布工作流](.github/workflows/release.yml) 会重新构建并校验包，创建带安装包和 SHA256 文件的 GitHub Release 草稿。核对后手动发布。

早期 Windows 伴随程序已停止维护，源码和原有构建说明保留在 [archive/windows](https://github.com/ntr5uki/yuntype/tree/archive/windows)。
