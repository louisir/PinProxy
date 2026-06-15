# Security Design

## Current Status

The only supported backend is `antigravity-redirector-windivert.exe`, a self-owned user-mode WinDivert backend.

The backend owns:

- process-name allowlist handling,
- TCP IPv4 flow tracking,
- packet reflection/NAT logic,
- SOCKS5 upstream handshake,
- HTTP CONNECT upstream handshake,
- flow decision logging.

It still depends on the official WinDivert driver and `WinDivert.dll` for packet capture/injection. That dependency is narrower than using a third-party process proxy product, but it is still a privileged driver dependency and should be treated explicitly.

## Non-Negotiable Requirements

- No DLL injection.
- No child-process code injection.
- No TUN adapter.
- No Antigravity binary or install-directory modification.
- No global proxying of unrelated processes.
- Process selection must be explicit and visible in the tray UI.
- Network interception and proxying logic should be owned by this repository or by a clearly isolated, minimal driver dependency.

## Implemented Backend

### Self-Owned WinDivert Backend

This is the implemented pragmatic backend.

Properties:

- Uses WinDivert only as the packet capture/injection driver.
- Keeps process selection, flow tracking, DNS policy, and TCP-to-SOCKS/HTTP forwarding code in this repository.
- Requires Administrator privileges.
- Avoids DLL injection and TUN.
- Still carries driver trust for WinDivert itself.

Implemented scope:

- TCP IPv4.
- Explicit process-name allowlist from tray config.
- DIRECT exclusions for v2rayN, v2ray, xray, sing-box, this tray, and the backend process.
- SOCKS5 and HTTP CONNECT upstream support.
- Structured log file for every selected flow decision.

Deferred scope:

- UDP.
- IPv6.
- DNS interception.
- QUIC/HTTP3 handling.

## Not Included

### Third-Party Process Proxy Backend

Rejected because it would introduce additional supply-chain, binary provenance, update, and implementation trust risk.

### Environment-Only Launcher

Rejected and removed because Antigravity language server processes can ignore environment proxy variables or inherit stale process state.

### DLL Hook / Injection

Rejected because it is fragile and likely to trigger security software.

### TUN

Rejected because it is broader and heavier than the requested process-scoped design.

### Self-Owned WFP ALE_REDIRECT Driver

This remains the cleanest long-term Windows-native architecture, but it requires driver development, signing, installation, upgrade, and crash-safe maintenance. It is not implemented in this repository.
