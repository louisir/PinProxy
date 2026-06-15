# WinDivert Runtime Files

The self-owned backend requires the official WinDivert runtime files at runtime:

```text
WinDivert.dll
WinDivert64.sys
```

Put both files next to `antigravity-redirector-windivert.exe` in the publish directory.

This repository intentionally does not vendor third-party binaries. Download WinDivert only from the official project/release source, verify the archive hash according to your local security policy, then copy the two files manually.

The backend does not use a third-party process proxy application. WinDivert is used only as the packet capture/injection driver and native API layer.
