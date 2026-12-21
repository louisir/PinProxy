# WinDivert in PinProxy

PinProxy dynamically loads the unmodified x64 files WinDivert.dll and WinDivert64.sys from the portable directory. Both files are required. The driver is loaded when the backend opens a capture handle.

WinDivert is developed by Basil (@basil00). The release uses WinDivert 2.2.2, variant A, under LGPLv3. See WINDIVERT-LICENSE.txt in the portable distribution or LICENSE.txt in this directory for the upstream license text.

- Upstream project [WinDivert](https://github.com/basil00/WinDivert)
- [Official binary archive](https://github.com/basil00/WinDivert/releases/download/v2.2.2/WinDivert-2.2.2-A.zip)
- [Corresponding source and build scripts](https://github.com/basil00/WinDivert/tree/1789526ecfb9ff5397c94f9f54c1a3dc2fb60440)

The fetch script checks the archive SHA-256 before extraction. The native release build checks the two file digests in runtime.psd1 and the driver's Windows signature. The binary files are packaged with the application and excluded from Git.
