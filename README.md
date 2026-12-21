# PinProxy

PinProxy 是 Windows x64 托盘程序，可以指定多个应用，将它们**新建的公网 TCP IPv4 连接**转发到同一个 SOCKS5 或 HTTP CONNECT 代理。未勾选的应用和已有的直连连接保持原样。

在 [GitHub Releases](https://github.com/louisir/PinProxy/releases/latest) 下载名称以 `PinProxy-v` 开头的 Windows x64 便携包和配套校验文件。无需安装 .NET。请勿将源码压缩包当成可运行程序。

## 第一次使用

1. 将便携包解压到独立目录，启动 `PinProxy.exe` 并允许管理员权限。首次启动没有选中任何进程，代理处于关闭状态。
2. 右键托盘图标，打开 **选择代理进程…**。搜索并依次勾选需要代理的程序，切换搜索词或刷新列表会保留勾选。用 **只看已选** 核对名单。
3. 程序还没运行时，可以在下方输入文件名或路径，例如 `Editor.exe;Build Tool.exe`，点 **添加**。点 **应用** 一次保存整个名单，取消则放弃本次更改。
4. 设置 **代理端点**。默认值为 `socks5://127.0.0.1:10808`，也支持 `http://127.0.0.1:10809`。需自备无需认证的上游代理，PinProxy 不会自动启动它。
5. 点 **启用代理**，让目标程序重新建立连接。需要随托盘一起启用时，勾选 **启动托盘时自动启用代理**。

**代理启动中** 表示正在准备监听器和驱动，**代理运行中** 表示两者就绪。上游是否能连通取决于你提供的代理服务。可以在 **打开后端日志** 中查看实际成功转发的进程和目标。需要停止时点 **停止代理**，或退出托盘。

规则按可执行文件名匹配，忽略大小写，可省略 `.exe`。即使填写完整路径，也只使用文件名。不同目录下的同名程序、同名的多个实例和以后启动的同名进程都适用。子进程若使用不同文件名，需要另行勾选。不能按单个 PID、目录或通配符筛选。

运行中更改进程名单、代理端点或本地反射端口会重启后端一次，已有的代理连接会断开。清空选择会停止代理。新配置存放在 `%APPDATA%\PinProxy`，不会导入旧版规则。

## 适用范围

- 代理 TCP IPv4。UDP、QUIC、IPv6 目标流量和 DNS 查询不在接管范围内。
- 回环、常见私网、链路本地地址、组播、指定的 IPv4 上游端点保持直连。进程归属无法确定时也会直连。详见 [安全设计](SECURITY-DESIGN.md)。
- 为防止代理循环，PinProxy 自身和常见代理核心会从列表中排除。使用其他代理核心时，请勿勾选其自身进程。
- 不修改系统代理或目标程序，不注入 DLL，不使用 TUN。通过 WinDivert 驱动捕获和重新注入数据包，需要管理员权限。

## 构建

默认交付原生 C++ 版。另有 C#/.NET 版，两者都使用 `PinProxy.exe` 和 `PinProxy.WinDivert.exe`，请分别放在独立目录。同一个 Windows 会话只能运行一个托盘实例。

```powershell
# 首次打包前准备 WinDivert x64 运行库
.\tools\windivert\fetch-windivert.ps1

# 原生版，构建、测试并生成便携包
.\build-cplusplus.ps1

# C# 版，只构建和运行测试
.\build.ps1 -NoPortable
```

各版本的依赖、输出目录、配置和日志见 [发布与验证](RELEASE.md)。

## 不加载驱动检查参数

在解压目录运行以下命令。输出包括生效的进程名、代理端点和反射端口。该命令不会验证上游是否在线或接管流量。

```powershell
.\PinProxy.WinDivert.exe --proxy socks5://127.0.0.1:10808 --processes "Editor.exe;Build Tool.exe" --windivert-dir . --dry-run
```

## 开源许可

PinProxy 自有代码、图标和文档采用 [MIT 许可证](LICENSE)，包括原生 C++ 和 C# 两套实现。分发副本或实质性部分时，请保留版权和许可声明。

便携包中的 WinDivert 运行库按 LGPLv3 分发，详见[上游来源和对应源码](tools/windivert/README.md)及[第三方许可](tools/windivert/LICENSE.txt)。其他第三方组件按各自的许可使用。
