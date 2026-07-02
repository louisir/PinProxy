# 发布规则

本仓库只生成本地 Windows portable 包，构建脚本不会自动发布 GitHub 或 Gitee Release。

## 默认交付包

除非明确要求 C#/.NET 包，默认交付原生 C++ 包。

```powershell
.\build-cplusplus.ps1
```

输出位置：

```text
artifacts\portable-native\antigravity-redirector-native-win-x64-<timestamp>\
artifacts\packages\antigravity-redirector-native-win-x64-<timestamp>.zip
```

portable 目录必须包含：

```text
antigravity-redirector-tray-native.exe
antigravity-redirector-windivert-native.exe
WinDivert.dll
WinDivert64.sys
README.md
SECURITY-DESIGN.md
WINDIVERT-RUNTIME.txt
PORTABLE-MANIFEST.txt
```

不要直接交付 `artifacts\cplusplus\build\Release\`。这个目录只是编译产物目录，不能证明 portable 包已经包含 WinDivert runtime、文档和 manifest。

## C# 包

只有明确要求 C#/.NET 实现，或需要做实现对比时，才构建这个包。

```powershell
.\build.ps1
```

输出位置：

```text
artifacts\portable\antigravity-redirector-win-x64-<timestamp>\
artifacts\packages\antigravity-redirector-win-x64-<timestamp>.zip
```

C# portable 包必须包含：

```text
antigravity-redirector-tray.exe
antigravity-redirector-windivert.exe
WinDivert.dll
WinDivert64.sys
README.md
SECURITY-DESIGN.md
WINDIVERT-RUNTIME.txt
PORTABLE-MANIFEST.txt
```

这个包还会包含 self-contained .NET 运行时文件。

## WinDivert Runtime

首次打包前，先拉取官方 WinDivert runtime：

```powershell
.\tools\windivert\fetch-windivert.ps1
```

脚本会把 runtime 文件写入：

```text
tools\windivert\runtime\
```

这个目录被 Git 忽略。不要提交 WinDivert 二进制文件。打包脚本会把必需文件复制进 portable 包。

如果要指定手工准备的 runtime 目录：

```powershell
.\build-cplusplus.ps1 -WinDivertRuntimeDir C:\path\to\windivert\x64
.\build.ps1 -WinDivertRuntimeDir C:\path\to\windivert\x64
```

所选 runtime 目录必须同时包含：

```text
WinDivert.dll
WinDivert64.sys
```

## 验证

原生 C++ 变更：

```powershell
.\build-cplusplus.ps1 -NoPortable
```

C# 变更：

```powershell
dotnet build .\src_csharp\AntigravityRedirector.WinDivert\AntigravityRedirector.WinDivert.csproj -c Release
dotnet test .\tests\AntigravityRedirector.Tests\AntigravityRedirector.Tests.csproj -c Release --no-restore
```

交付前检查生成的 portable 目录，确认两个 exe、两个 WinDivert 文件和 `PORTABLE-MANIFEST.txt` 都存在。

## 更新已有 Portable 目录

正常发布时，优先用新生成的 portable 目录整体替换旧目录。只复制单个 exe 只适合本机热修验证，不算完整发布。

如果必须原地更新已有 portable 目录：

1. 优先从托盘菜单退出程序。
2. 确认没有旧进程残留：

```powershell
Get-Process | Where-Object { $_.ProcessName -like '*antigravity-redirector*' }
```

3. 如果刚从任务管理器杀过进程，先等待几秒再启动托盘。WinDivert 可能仍在卸载驱动服务。
4. C++ 包要同时替换两个 native exe；C# 包要同时替换两个 C# exe。
5. 保持 `WinDivert.dll` 和 `WinDivert64.sys` 与后端 exe 放在同一目录。

托盘必须以管理员身份启动，因为 WinDivert 后端会继承托盘权限。

## 日志和配置

C++ native：

```text
%APPDATA%\AntigravityRedirector\native-tray-config.ini
%APPDATA%\AntigravityRedirector\native-windivert-backend.log
```

C#/.NET：

```text
%APPDATA%\AntigravityRedirector\tray-config.json
%APPDATA%\AntigravityRedirector\windivert-backend.log
```

排查发布包问题时，先看对应后端日志。托盘通知只会显示后端进程退出码。
