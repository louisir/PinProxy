"""Verify a Windows release from the repository root without opening a driver handle or tray."""
import argparse
import ctypes as ct
from ctypes import wintypes as w
import hashlib
from pathlib import Path
import re
import socket
import struct
import subprocess
from zipfile import ZipFile


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def verify_filter(directory, plan, isolated):
    # Evaluate the actual CLI filter on synthetic packets, without opening a
    # capture handle. The VM integration test only uses the restricted filter.
    dll = ct.CDLL(str(directory / "WinDivert.dll"))
    evaluate = dll.WinDivertHelperEvalFilter
    evaluate.argtypes = [ct.c_char_p, ct.c_void_p, w.UINT, ct.c_void_p]
    expression = re.search(r"^Filter: (.+)$", plan, re.M).group(1).encode("ascii")

    def matches(src, dst, sport, local=False, outbound=True):
        address = bytearray(80)
        struct.pack_into("<I", address, 8, (int(outbound) << 17) | (int(local) << 18))
        packet = bytearray(40)
        packet[0], packet[3], packet[8], packet[9] = 0x45, 40, 64, 6
        packet[12:20] = socket.inet_aton(src) + socket.inet_aton(dst)
        struct.pack_into("!HH", packet, 20, sport, 443)
        packet[32], packet[33] = 0x50, 2
        return bool(evaluate(expression, bytes(packet), len(packet), bytes(address)))

    check(matches("10.1.2.3", "203.0.113.7", 52013), "test target omitted")
    check(matches("10.1.2.3", "192.0.2.1", 52013) != isolated, "incorrect remote filter scope")
    check(not matches("203.0.113.7", "10.1.2.3", 443, outbound=False), "inbound capture")
    for peer in ["127.0.0.2", "127.0.0.254"]:
        check(matches("127.0.0.1", peer, 34010, local=True), "missing listener replies")
        check(not matches("127.0.0.1", peer, 34011, local=True), "other loopback port captured")
    check(not matches("127.0.0.1", "127.0.0.1", 34010, local=True), "ordinary loopback captured")


def verify_resources(executable, tray):
    kernel = ct.WinDLL("kernel32", use_last_error=True)
    ptr = ct.c_void_p

    def api(name, result, *args):
        fn = getattr(kernel, name)
        fn.argtypes = args
        fn.restype = result
        return fn

    load = api("LoadLibraryExW", ptr, w.LPCWSTR, ptr, w.DWORD)
    release = api("FreeLibrary", w.BOOL, ptr)
    find = api("FindResourceW", ptr, ptr, ptr, ptr)
    size = api("SizeofResource", w.DWORD, ptr, ptr)
    load_resource = api("LoadResource", ptr, ptr, ptr)
    lock = api("LockResource", ptr, ptr)

    def resource(kind, resource_id):
        ref = find(module, resource_id, kind)
        if not ref:
            raise ct.WinError(ct.get_last_error())
        count = size(module, ref)
        address = lock(load_resource(module, ref))
        if not address or not count:
            raise ct.WinError(ct.get_last_error())
        return ct.string_at(address, count)

    # LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE. No entry point runs.
    module = load(str(executable), None, 0x22)
    if not module:
        raise ct.WinError(ct.get_last_error())
    try:
        ico = Path("assets/PinProxy.ico").read_bytes()
        group = resource(14, 101)
        check(ico[:6] == group[:6] == struct.pack("<HHH", 0, 1, 9), "icon directory")
        expected, actual = {}, {}
        for i in range(9):
            width, length, offset = struct.unpack_from("<B7xII", ico, 6 + 16*i)
            expected[width or 256] = ico[offset:offset+length]
            width, length, index = struct.unpack_from("<B7xIH", group, 6 + 14*i)
            actual[width or 256] = resource(3, index)
        check(actual == expected and len(actual) == 9, "icon mismatch")
        check(b"requireAdministrator" in resource(24, 1) if tray else b"asInvoker" in resource(24, 1),
              "UAC manifest mismatch")
        if tray:
            check("选择代理进程".encode("utf-16-le") in resource(5, 102), "selection dialog missing")
    finally:
        release(module)
    print(f"PASS {executable.name} icon frames, resources and UAC manifest")


def verify(archive, destination, commit):
    name = archive.name
    sha = hashlib.sha256(archive.read_bytes()).hexdigest()
    check(Path(str(archive) + ".sha256").read_text().strip() == f"{sha}  {name}", "ZIP digest mismatch")
    contents = {"PinProxy.exe", "PinProxy.WinDivert.exe", "LICENSE", "README.md", "RELEASE.md", "SECURITY-DESIGN.md",
                "WINDIVERT-RUNTIME.txt", "WINDIVERT-LICENSE.txt", "PORTABLE-MANIFEST.txt",
                "WinDivert.dll", "WinDivert64.sys", "WinDivert-runtime-manifest.txt"}
    destination.mkdir(parents=True, exist_ok=False)
    with ZipFile(archive) as package:
        check(sorted(package.namelist()) == sorted(contents), "unexpected ZIP contents")
        check(package.read("LICENSE") == Path("LICENSE").read_bytes(), "PinProxy license mismatch")
        check(package.read("WINDIVERT-LICENSE.txt") == Path("tools/windivert/LICENSE.txt").read_bytes(),
              "WinDivert license mismatch")
        package.extractall(destination)
    manifest = (destination / "PORTABLE-MANIFEST.txt").read_text(encoding="utf-8-sig").splitlines()
    if commit:
        check("Commit=" + commit in manifest, "wrong source commit")
        check("Configuration=Release" in manifest, "debug build")
        version = next(line[8:] for line in manifest if line.startswith("Version="))
        check(name == f"PinProxy-v{version}-win-x64.zip", "version mismatch")
    lock = Path("tools/windivert/runtime.psd1").read_text(encoding="utf-8-sig")
    for binary in ("WinDivert.dll", "WinDivert64.sys"):
        digest = hashlib.sha256((destination / binary).read_bytes()).hexdigest().upper()
        check(f"'{binary}' = '{digest}'" in lock, f"unexpected {binary}")
    print(f"PASS {name} ({len(contents)} files), SHA256 {sha}")
    backend = destination / "PinProxy.WinDivert.exe"
    verify_resources(destination / "PinProxy.exe", True)
    verify_resources(backend, False)

    def run(code, *args):
        proc = subprocess.run([backend, *args], cwd=destination, text=True, capture_output=True,
                              encoding="utf-8", timeout=10, creationflags=subprocess.CREATE_NO_WINDOW)
        check(proc.returncode == code, f"{args}: expected {code}, got {proc.returncode}\n{proc.stdout}{proc.stderr}")
        return proc.stdout

    for scheme in ("http", "socks5"):
        plan = run(0, "--dry-run", "--proxy", scheme + "://127.0.0.1:10808", "--windivert-dir", ".",
                   "--processes", '工具;Editor;"C:\\My Apps\\Build Tool.exe";EDITOR.EXE')
        names = re.search(r"^Processes: (.*)$", plan, re.M).group(1).split(";")
        check(sorted(names) == ["Build Tool.exe", "Editor.exe", "工具.exe"], "process normalization")
    for value in ("", "*.exe", "a;PinProxy.exe", "xray;test", "a;PinProxy.WinDivert.exe"):
        run(2, "--dry-run", "--processes=" + value)
    for flag, bad in [("--proxy-port", "34010bad"), ("--proxy", "127.0.0.1:34010"),
                      ("--proxy", "https://localhost:443"), ("--proxy", "user:password@127.0.0.1:8080")]:
        run(2, "--dry-run", "--processes=one", flag, bad)
    run(10, "--dry-run", "--processes=one", "--windivert-dir", "missing")
    run(2, "--processes", "--dry-run")
    verify_filter(destination, plan, False)
    plan = run(0, "--dry-run", "--test-net", "--processes=--Tool;two")
    check("ip.DstAddr == 203.0.113.7" in plan, "missing test restriction")
    verify_filter(destination, plan, True)
    print("PASS production and restricted driver filter evaluation")
    if not ct.windll.shell32.IsUserAnAdmin():
        run(5, "--test-net", "--processes=one")
    print("PASS CLI, selections, validation and missing driver checks")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("archive", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--commit")
    args = parser.parse_args()
    verify(args.archive, args.output.resolve(), args.commit)
