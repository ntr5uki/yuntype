# 安全策略

## 支持的版本

| 版本 | 是否提供安全更新 |
| --- | --- |
| `0.3.x`（`master` 主线，Linux / Fcitx 5） | 支持 |
| `0.1.x`（`archive/windows` 归档分支） | 已停止维护 |

## 上报安全漏洞

如果你发现了潜在的安全问题（例如 API Key 泄露、本地权限边界问题、恶意输入导致的命令/路径注入、CI 权限风险等），**请不要公开创建 Issue 或 Pull Request**。

请通过以下方式私密报告：

1. 打开仓库的 **Security** 页面，点击 **Report a vulnerability**（[新建私密安全公告](https://github.com/ntr5uki/yuntype/security/advisories/new)）。
2. 在报告中尽量说明：
   - 受影响的模块与版本号
   - 复现步骤或最小 PoC
   - 潜在影响范围与可能的修复建议

我们会在收到报告后尽快确认、评估并在发布修复后同步致谢（如你愿意公开署名）。

## 隐私与安全边界说明

- 模型配置与历史文件默认保存在 `~/.config/fcitx5-yuntype/models.json` 和 `~/.local/share/fcitx5-yuntype/history.json`，权限均为 `0600`。
- 「跨窗口记住近期输入」默认关闭；`Alt+R` 仅在用户主动按键时读取输入框选区或 PRIMARY 选区。
- 向公开 Issue 或日志贴图前，请务必检查并脱敏个人 API Key、自定义接口地址与输入正文。
