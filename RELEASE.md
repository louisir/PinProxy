# PinProxy 发布与验证

默认交付本地 Windows x64 原生便携包。打包脚本只写入本地目录，不创建远程 Release。

## 构建环境

- C++ 需要 CMake 3.24 或以上、Visual Studio 2026 的桌面 C++ 工具和 Windows SDK。构建脚本使用 Visual Studio 18 2026 生成器，请使用包含该生成器的 CMake 版本。
- C# 需要支持 `net8.0-windows` 的 .NET SDK，发布为自包含目录。
- 首次打包运行 `.\tools\windivert\fetch-windivert.ps1`，或使用 `-WinDivertRuntimeDir` 指定已准备好的 x64 运行库目录。下载目录和驱动二进制不提交到 Git。

| 版本 | 构建与测试 | 额外生成便携包 | ZIP 路径 |
| --- | --- | --- | --- |
| 原生 C++ | `.\build-cplusplus.ps1 -NoPortable` | `.\build-cplusplus.ps1` | `artifacts\packages\PinProxy-win-x64-<时间戳>.zip` |
| C# | `.\build.ps1 -NoPortable` | `.\build.ps1` | `artifacts\packages\PinProxy-dotnet-win-x64-<时间戳>.zip` |

原生目录在 `artifacts\portable-native`，C# 目录在 `artifacts\portable`。传入 `-PublishDir` 时使用新的空目录，避免混入历史文件。不要直接分发 CMake 或 .NET 的编译目录。

## 交付检查

两个版本都应包含下列文件，C# 包还需要完整的 .NET 和 WindowsDesktop 运行库。

```text
PinProxy.exe
PinProxy.WinDivert.exe
WinDivert.dll
WinDivert64.sys
README.md
SECURITY-DESIGN.md
WINDIVERT-RUNTIME.txt
PORTABLE-MANIFEST.txt
```

1. 检查 ZIP 内容和可执行文件版本信息，核对包内运行库与打包源文件的 SHA-256。
2. 在解压目录执行 README 中的 `--dry-run` 命令，检查两个目标名都存在，大小写重复项只保留一份。空列表、通配符和必须直连的进程应返回参数错误。
3. 升级时先从托盘退出，再将新包完整解压到独立目录。两个版本的同名 EXE 不可混用。
4. 现场验证时，选两个程序，留第三个程序不选，启用代理后分别发起新的公网 IPv4 TCP 连接。对照代理端和后端日志核实两个选中程序的进程名、目标与连接成功记录，并验证第三个程序保持直连。再取消其中一个，清空名单、退出和重新启动各验证一次。

原生 CTest 覆盖进程名单、数据包回放、代理握手和本机回环传输。C# 测试入口为 `dotnet run --project .\tests\PinProxy.Tests\PinProxy.Tests.csproj -c Release`。自动测试不打开托盘，不调用 WinDivert 驱动。实际驱动转发与托盘交互需单独验收。

## 配置与日志

文件均在 `%APPDATA%\PinProxy` 下。两个版本独立保存配置。

| 版本 | 配置 | 后端日志 |
| --- | --- | --- |
| C++ | `native-tray-config.ini` | `native-windivert-backend.log` |
| C# | `tray-config.json` | `windivert-backend.log` |

后端启动失败时，检查管理员权限、运行库和端口占用。默认本地反射端口为 `34010`，与上游代理监听端口分开。
