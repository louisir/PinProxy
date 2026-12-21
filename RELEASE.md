# PinProxy 发布与验证

默认交付 Windows x64 原生便携包。打包脚本只写入本地目录。正式版本从验证通过的构建产物发布到 GitHub Releases。

## 下载与升级

下载同一版本的 ZIP 和 .sha256 校验文件，在下载目录用 PowerShell 核对两个哈希值。以下以 1.0.0 为例。

```powershell
Get-FileHash .\PinProxy-v1.0.0-win-x64.zip -Algorithm SHA256
Get-Content .\PinProxy-v1.0.0-win-x64.zip.sha256
```

哈希一致后，先退出旧托盘，再将 ZIP 完整解压到新的可信目录。保留原目录即可回退，切勿将两个版本的可执行文件混用。使用相同实现的版本会读取相同用户配置，升级前可备份配置文件。

## 构建环境

- C++ 需要 CMake 3.24 或以上、Visual Studio 2022 或 2026 的桌面 C++ 工具和 Windows SDK。脚本选择本机 CMake 支持的已安装生成器，优先使用 2026。
- C# 需要支持 `net8.0-windows` 的 .NET SDK，发布为自包含目录。
- 首次打包运行 `.\tools\windivert\fetch-windivert.ps1`，或使用 `-WinDivertRuntimeDir` 指定已准备好的 x64 运行库目录。下载目录和驱动二进制不提交到 Git。

| 版本 | 构建与测试 | 额外生成便携包 | ZIP 路径 |
| --- | --- | --- | --- |
| 原生 C++ | `.\build-cplusplus.ps1 -NoPortable` | `.\build-cplusplus.ps1` | `artifacts\packages\PinProxy-win-x64-<时间戳>.zip` |
| C# | `.\build.ps1 -NoPortable` | `.\build.ps1` | `artifacts\packages\PinProxy-dotnet-win-x64-<时间戳>.zip` |

原生目录在 `artifacts\portable-native`，C# 目录在 `artifacts\portable`。传入 `-PublishDir` 时使用新的空目录，避免混入历史文件。不要直接分发 CMake 或 .NET 的编译目录。

## 交付检查

在干净的 Git 工作区运行 `.\build-cplusplus.ps1 -ReleasePackage`，将版本号和提交写入包内清单，校验 WinDivert 两个文件的固定哈希及驱动签名，生成版本化 ZIP 和 SHA-256。请保留已有发布文件，重复构建同一版本时先归档旧文件。

仓库的 **Verify PinProxy on Windows** 是手动触发的验证工作流。它在临时 Windows 环境从源码构建，解压检查包内文件、图标、UAC 资源、命令行和提交。工作流先用模拟数据包检查生产和测试过滤规则，再使用受限测试模式运行 WinDivert。实际驱动只捕获发往 203.0.113.7 的测试连接和本机反射监听器的对应回复。另一个低优先级过滤器接收直连对照流量，使测试包留在虚拟机内。测试上游只监听回环地址。工作流不会发布版本。

从加入 MIT 许可的提交起，两个版本都应包含下列文件，C# 包还需要完整的 .NET 和 WindowsDesktop 运行库。此前发布的 v1.0.0 原包未附 PinProxy 的 LICENSE，分发时请一并保留[许可声明](LICENSE)。

```text
PinProxy.exe
PinProxy.WinDivert.exe
WinDivert.dll
WinDivert64.sys
WinDivert-runtime-manifest.txt
LICENSE
README.md
RELEASE.md
SECURITY-DESIGN.md
WINDIVERT-RUNTIME.txt
WINDIVERT-LICENSE.txt
PORTABLE-MANIFEST.txt
```

1. 检查 ZIP 内容和可执行文件版本信息，核对包内运行库与打包源文件的 SHA-256。
2. 在解压目录执行 README 中的 `--dry-run` 命令，检查两个目标名都存在，大小写重复项只保留一份。空列表、通配符和必须直连的进程应返回参数错误。
3. 核对清单中的版本和提交，确保 SHA-256 校验文件对应同一 ZIP。
4. 现场验证时，选两个程序，留第三个程序不选，启用代理后分别发起新的公网 IPv4 TCP 连接。对照代理端和后端日志核实两个选中程序的进程名、目标与连接成功记录，并验证第三个程序保持直连。再取消其中一个，清空名单、退出和重新启动各验证一次。

原生 CTest 覆盖进程名单、数据包回放、代理握手和本机回环传输。C# 测试入口为 `dotnet run --project .\tests\PinProxy.Tests\PinProxy.Tests.csproj -c Release`。这两组本地测试不打开托盘，也不加载驱动。GitHub 上的 Windows 集成测试单独加载驱动，使用独立的测试进程和回环代理。托盘交互与实际应用的公网访问仍需在目标环境验收。

## 配置与日志

文件均在 `%APPDATA%\PinProxy` 下。两个版本独立保存配置。

| 版本 | 配置 | 后端日志 |
| --- | --- | --- |
| C++ | `native-tray-config.ini` | `native-windivert-backend.log` |
| C# | `tray-config.json` | `windivert-backend.log` |

后端日志达到约 5 MiB 时轮转，另保留一份 .1 文件。原生版若发现配置损坏会暂停自动启动，下一次保存时先将旧配置另存为 .bak。

| 原生后端退出码 | 排查方向 |
| --- | --- |
| 2 | 进程名或端点无效，或本地代理端口与反射端口冲突。默认反射端口为 34010。 |
| 5 | 请通过托盘启动并确认管理员权限。 |
| 10 | 检查是否已完整解压 DLL 和 SYS，核对 ZIP 哈希。 |
| 11 | 查看日志中的 Windows 错误码和驱动加载结果。 |
| 12、13 | 尝试完整退出后重启，保留日志和复现步骤。 |
| 20 | 反射端口无法绑定。检查占用情况或改用其他可用端口。 |
