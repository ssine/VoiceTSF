# VoiceTSF

[![Windows](https://github.com/ssine/VoiceTSF/actions/workflows/windows.yml/badge.svg)](https://github.com/ssine/VoiceTSF/actions/workflows/windows.yml)
[![License](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)
[下载 Windows 版](https://github.com/ssine/VoiceTSF/releases/latest) · [使用指南](docs/usage.md) · [源码构建](docs/build.md) · [更新日志](CHANGELOG.md)

**按住右 Alt 说话，松开后文字写进当前输入框。** VoiceTSF 通过 Windows 文本服务框架（TSF）显示行内识别结果，保留现有的键盘输入法。支持在部分 Surface 设备上悬停按住笔侧键听写。

| 操作 | 效果 |
| --- | --- |
| 按住右 Alt，看到波形后说话 | 松开后结束录音并写入 |
| 录音时按右 Alt + 空格 | 锁定录音，再按右 Alt 结束 |
| 按 Esc | 取消尚未提交的输入 |
| 笔尖悬停，按住笔杆侧键约 300 毫秒 | 听写，松开侧键或移出感应范围后结束 |
| 右键托盘图标 | 暂停、恢复、管理词库或退出 |

全屏时，波形优先跟随文字光标。网页无法提供可靠位置时，波形会显示在屏幕下方中央。波形不抢焦点，鼠标可以点到下方的页面。

## 使用前

- 适用于 Windows 11 x64，提供 64 位和 32 位应用的 TSF 组件。首次注册需要管理员权限。建议在自己管理的单用户电脑上使用。
- 需要麦克风、网络和你自己的火山引擎豆包语音识别凭证。服务可能产生费用。项目没有附带凭证，当前版本依赖云端识别。
- **隐私提醒** 语音会发往配置的识别服务。热词和同一输入框近期的文字可能随请求发送。本机默认保存识别文字和后续修改。请先阅读[数据范围与关闭选项](docs/usage.md#数据与隐私)，避免在敏感输入框中使用。

## 首次安装

从 [Releases](https://github.com/ssine/VoiceTSF/releases/latest) 下载文件名以 `-windows-x64.zip` 结尾的压缩包，校验 SHA-256 后完整解压。下列命令都在解压目录中执行。发布包未做代码签名，请核对下载来源。

**1. 普通 PowerShell**　准备安装目录并填写凭证。需要 Surface 笔侧键时，在第一条命令末尾加 `-SurfacePen`。

```powershell
.\scripts\prepare-managed.ps1 -Package .\package
notepad "$env:USERPROFILE\Apps\VoiceTsf\data\config.toml"
```

在 `[doubao]` 下填写 `api_key`。使用旧式凭证时，留空 `api_key`，填写 `app_key` 和 `access_key`。确认 `resource_id` 与已开通的服务匹配，保存文件。

**2. 同一账户的管理员 PowerShell**　进入同一个解压目录，注册两个架构的 TSF 组件。

```powershell
.\scripts\register-managed.ps1
```

**3. 回到普通 PowerShell**　启动并打开设置。

```powershell
.\scripts\start-managed.ps1
```

在记事本中点一下输入区，按住右 Alt 试说一句话。首次注册前已经打开的应用可能需要重启。程序会写入当前用户的登录启动项和开始菜单快捷方式。

已有托管安装请按[更新、回退和卸载](docs/usage.md#更新回退和卸载)操作。请保留安装目录，解压目录和安装目录可以分开存放。

## 开发

安装 Visual Studio 2022 的 C++ 桌面开发工具、Windows SDK 和 C++ CMake 工具后，在仓库根目录执行以下命令。

```powershell
.\scripts\build.ps1
.\scripts\package-windows.ps1
```

构建脚本会编译两个架构，执行 17 项 Windows 测试和一次跨架构测试。测试使用临时数据，无需语音凭证。构建细节、源码结构和离线步骤见[构建指南](docs/build.md)。

## 许可和致谢

采用 [GNU GPL 第 3 版](LICENSE)。音频采集和语音识别代码改编自水杉输入法的语音模块，感谢 [Metasequoia IME](https://github.com/metasequoiaime/MetasequoiaVoiceInput) 的贡献者。依赖版本和许可见[第三方声明](THIRD_PARTY_NOTICES.md)。
