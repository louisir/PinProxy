# Antigravity Redirector

Antigravity Redirector 是一个 Windows 托盘进程代理工具，用来把 Google Antigravity / Antigravity IDE 以及相关子进程的 TCP 流量导向本地 v2rayN。

## 当前方案

当前有两套源码：

- `src_csharp`: C#/.NET 实现，维护成本低，portable 体积较大。
- `src_cplusplus`: 原生 C++/Win32 实现，体积更小，仍使用相同的 WinDivert 后端思路。

C# 版本包含两个组件：

- `antigravity-redirector-tray.exe`: 系统托盘 UI，右键菜单里勾选需要走代理的进程。
- `antigravity-redirector-windivert.exe`: 本仓库实现的 WinDivert TCP IPv4 后端。

C++ 版本包含两个组件：

- `antigravity-redirector-tray-native.exe`
- `antigravity-redirector-windivert-native.exe`

已删除旧的环境变量 `launch` 启动器方案，也不再封装第三方进程代理工具。

## 设计边界

- 不使用 DLL hook 或子进程注入。
- 不使用 TUN。
- 不修改 Antigravity 安装目录或二进制。
- 只代理托盘菜单里显式勾选的进程。
- 进程筛选、TCP flow 记录、包重写和 SOCKS5/HTTP CONNECT 上游转发由本仓库实现。
- 仍依赖官方 WinDivert 驱动和 `WinDivert.dll` 做包捕获/注入。

当前后端范围：

- 支持 TCP IPv4。
- 支持 SOCKS5 上游，例如 `socks5://127.0.0.1:10808`。
- 支持 HTTP CONNECT 上游，例如 `http://127.0.0.1:10809`。
- 默认跳过本机、内网、组播和上游代理端点。
- 暂不支持 UDP、IPv6、DNS 截获和 QUIC。

## 使用

从 portable 目录启动托盘程序：

```powershell
.\antigravity-redirector-tray.exe
```

原生 C++ 包对应启动：

```powershell
.\antigravity-redirector-tray-native.exe
```

托盘程序默认嵌入 `requireAdministrator` manifest，启动时会请求 UAC 管理员权限；WinDivert 后端由托盘启动并继承该权限。
native C++ 版本默认勾选 `启动托盘时自动启用 native 后端`，首次启动托盘后会自动拉起后端。

右键托盘图标：

- 在 `走代理的进程` 里勾选 `Antigravity IDE.exe`、`language_server_windows_x64.exe` 等进程。
- 如进程尚未运行，用 `手动添加进程名...` 添加 exe 名。
- 设置 `代理端点`，默认是 `socks5://127.0.0.1:10808`。
- 点击 `启用自研 WinDivert 后端`。

托盘配置保存到：

```text
%APPDATA%\AntigravityRedirector\tray-config.json
```

后端日志保存到：

```text
%APPDATA%\AntigravityRedirector\windivert-backend.log
```

## WinDivert Runtime

portable 包会包含：

```text
WinDivert.dll
WinDivert64.sys
```

首次打包前拉取官方 WinDivert runtime：

```powershell
.\tools\windivert\fetch-windivert.ps1
```

脚本从 WinDivert 官方 GitHub release 下载 `WinDivert-2.2.2-A.zip`，只提取 x64 的 `WinDivert.dll` 和 `WinDivert64.sys` 到 `tools\windivert\runtime\`。这个目录被 `.gitignore` 忽略，但会被打进 portable 包。

也可以在打包时指定自己的 WinDivert 目录：

```powershell
.\build.ps1 -WinDivertRuntimeDir C:\path\to\windivert\x64
```

## 构建和打包

发布规则和交付边界见 [RELEASE.md](RELEASE.md)。

C#/.NET 版本：

```powershell
.\build.ps1
```

默认会执行：

- Release 构建托盘程序和自研 WinDivert 后端。
- 运行测试。
- 发布 self-contained folder portable 目录。
- 排除 PDB/符号文件。
- 打入 `WinDivert.dll` 和 `WinDivert64.sys`。
- 生成带时间戳的 zip。

输出位置：

```text
artifacts\portable\antigravity-redirector-win-x64-<timestamp>\
artifacts\packages\antigravity-redirector-win-x64-<timestamp>.zip
```

portable 目录里会包含这两个 exe：

- `antigravity-redirector-tray.exe`
- `antigravity-redirector-windivert.exe`

另有共享 .NET/WindowsDesktop runtime 文件、文档、manifest 和 WinDivert runtime 文件。两个 exe 共用同一目录下的 runtime 文件，不再各自打成巨大的 single-file。

只编译和测试、不打包：

```powershell
.\build.ps1 -NoPortable
```

指定 portable 输出目录：

```powershell
.\build.ps1 -PublishDir artifacts\portable\manual
```

原生 C++ 版本：

```powershell
.\build-cplusplus.ps1
```

输出位置：

```text
artifacts\portable-native\antigravity-redirector-native-win-x64-<timestamp>\
artifacts\packages\antigravity-redirector-native-win-x64-<timestamp>.zip
```

## 后端干跑

可以直接运行后端干跑，检查参数和 runtime 路径：

```powershell
.\antigravity-redirector-windivert.exe --proxy socks5://127.0.0.1:10808 --processes "Antigravity IDE.exe;language_server_windows_x64.exe" --windivert-dir . --dry-run
```

真实运行仍需要管理员权限。
