# 从源码构建

## Windows 工具链

使用 Windows 11 x64、Visual Studio 2022 或 Build Tools 2022，安装“使用 C++ 的桌面开发”、MSVC x64/x86 编译器、Windows SDK 和适用于 Windows 的 C++ CMake 工具（含 Ninja 和 CMake 3.25 以上版本）。脚本通过 `vswhere.exe` 查找编译器。建议使用短的本地路径。

在项目根目录打开 PowerShell。

```powershell
.\scripts\build.ps1 -Jobs 4
.\scripts\package-windows.ps1
```

默认构建 Release 和静态 MSVC 运行库。首次配置会下载三个固定版本的依赖并核对 SHA-256。正常构建无需个人配置、语音凭证、系统注册或麦克风权限。脚本不会启动常驻服务。

- `out\x64` 中包含程序、设置、历史工具、看护进程、升级器和 64 位 DLL。
- `out\x86` 包含 32 位宿主组件和跨架构测试工具。只构建需要在 32 位应用内运行的部分。
- `dist` 中的 Windows 压缩包提供安装脚本、两个架构的组件、模板、文档和许可。脚本拒绝覆盖同名压缩包。
- 可以用 `-Output` 自定义构建输出，打包时相应传入 `-BuildRoot`。开发中可用 `-SkipTests` 只编译。发布前请使用默认的完整测试。

## 离线构建

从 [Releases](https://github.com/ssine/VoiceTSF/releases) 下载 `-source.zip`，核对发布页的校验和并解压。在解压后的项目根目录运行以下命令。离线包内的三个上游源码归档与 `CMakeLists.txt` 固定的版本一致。GitHub 自动生成的源码快照只包含项目本身。

```powershell
foreach ($name in 'json','miniaudio','zlib') {
    $folder = ".\deps\$name"
    New-Item -ItemType Directory -Path $folder -Force | Out-Null
    tar.exe -xf ".\third_party\$name.tar.gz" -C $folder --strip-components 1
    if ($LASTEXITCODE) { throw "Extraction failed for $name" }
}
.\scripts\build.ps1 -DependencyRoot .\deps
.\scripts\package-windows.ps1
```

## 模块

| 目录 | 职责 |
| --- | --- |
| `src/core` | 常驻程序、会话状态、配置和登录启动 |
| `src/input` | 右 Alt 状态和手写笔悬停检测 |
| `src/asr` | 采音、缓冲、云端识别协议和网络请求 |
| `src/tsf` | 输入法服务、编辑会话、注册和控制工具 |
| `src/ipc` | 进程间通信、目标窗口与上下文观察 |
| `src/ui` | 波形、光标定位、设置与历史界面 |
| `src/history` | SQLite 文本历史、热词、纠错和导入导出 |
| `src/install` | 稳定加载器、启动器、升级、回退与看护 |

稳定加载器从 `current.version` 读取版本，再加载 `versions` 内对应架构的实现。为兼容现有安装，控制工具文件名仍为 `VoiceTsfPocCtl.exe`。版本号和构建号位于 `src/build_info.h`。

## 测试

构建入口会顺序运行 17 项 CTest 和跨架构测试，覆盖笔输入、窗口层级、语音协议、编辑合约、历史、升级回退和宿主兼容性。测试使用隔离的管道、临时目录和测试 DLL。WinHTTP 取消用例只连接本机回环地址。全屏用例创建单独的 Windows 桌面，不切换使用者的桌面。

重新运行已经编译的测试时，在仓库根目录执行以下命令。需要确保 `ctest` 在当前环境的 PATH 中。

```powershell
ctest --test-dir out\x64 --output-on-failure -j 1
.\out\x64\VoiceTsfCrossArchTest.exe .\out\x86\bootstrap\VoiceTsf32.dll .\out\x86\VoiceTsfUpgradeTestDll.dll .\out\x86\VoiceTsfCrossArchTest.exe
```

真实麦克风、云端凭证、笔硬件和应用内听写仍需在目标设备上单独验证。
