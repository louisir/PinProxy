"""Integration test for a disposable, elevated Windows CI runner, never a developer desktop."""
import ctypes as ct
from ctypes import wintypes as w
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import os
from pathlib import Path
from queue import Queue
import shutil
import socket
import socketserver
import struct
import subprocess
import sys
import threading
import time
import uuid

from verify_package import check


TARGET = "203.0.113.7"
kernel = ct.WinDLL("kernel32", use_last_error=True)
kernel.CreateEventW.argtypes = [ct.c_void_p, w.BOOL, w.BOOL, w.LPCWSTR]
kernel.CreateEventW.restype = w.HANDLE
kernel.CloseHandle.argtypes = [w.HANDLE]
kernel.SetEvent.argtypes = [w.HANDLE]
kernel.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]


@contextmanager
def guard(directory):
    # Below PinProxy's priority. No test SYN can leave the VM. Observing an
    # unselected SYN here proves it was passed through, not redirected or dropped.
    dll = ct.CDLL(str(directory / "WinDivert.dll"), use_last_error=True)
    dll.WinDivertOpen.argtypes = [ct.c_char_p, ct.c_int, ct.c_short, ct.c_uint64]
    dll.WinDivertOpen.restype = w.HANDLE
    dll.WinDivertRecv.argtypes = [w.HANDLE, ct.c_void_p, w.UINT, ct.POINTER(w.UINT), ct.c_void_p]
    dll.WinDivertShutdown.argtypes = [w.HANDLE, ct.c_int]
    dll.WinDivertClose.argtypes = [w.HANDLE]
    handle = dll.WinDivertOpen(b"outbound and ip and tcp and ip.DstAddr == 203.0.113.7", 0, -500, 0)
    if handle in (None, w.HANDLE(-1).value):
        raise ct.WinError(ct.get_last_error())
    direct = Queue()

    def receive():
        packet, address, size = ct.create_string_buffer(65575), ct.create_string_buffer(80), w.UINT()
        while dll.WinDivertRecv(handle, packet, len(packet), ct.byref(size), address):
            data = packet[:size.value]
            tcp = (data[0] & 15) * 4
            if data[tcp + 13] & 0x12 == 2:
                print("TEST-NET direct SYN to port", struct.unpack_from("!H", data, tcp + 2)[0], flush=True)
                direct.put(struct.unpack_from("!H", data, tcp + 2)[0])

    worker = threading.Thread(target=receive, daemon=True)
    worker.start()
    try:
        yield direct
    finally:
        dll.WinDivertShutdown(handle, 1)
        worker.join(timeout=3)
        dll.WinDivertClose(handle)


class Proxy(socketserver.StreamRequestHandler):
    def handle(self):
        self.connection.settimeout(10)
        try:
            if self.server.scheme == "socks5":
                check(self.rfile.read(3) == b"\x05\x01\x00", "SOCKS negotiation")
                self.wfile.write(b"\x05\x00")
                request = self.rfile.read(10)
                check(request[:8] == b"\x05\x01\x00\x01" + socket.inet_aton(TARGET), "SOCKS target")
                port = int.from_bytes(request[8:], "big")
                self.wfile.write(b"\x05\x00\x00\x01\x7f\x00\x00\x01\x00\x01")
            else:
                first = self.rfile.readline(512).decode("ascii").strip()
                port = int(first.split()[1].split(":")[1])
                check(first == f"CONNECT {TARGET}:{port} HTTP/1.1", "CONNECT target")
                for _ in range(10):
                    if self.rfile.readline(512) == b"\r\n":
                        break
                else:
                    raise RuntimeError("malformed CONNECT")
                self.wfile.write(b"HTTP/1.1 200 OK\r\n\r\n")
            payload = self.rfile.read(70000)
            check(payload == f"request-{port}".encode() + b"q"*65537, "payload or FIN mismatch")
            self.wfile.write(f"response-{port}".encode() + b"r"*98305)
            self.connection.shutdown(socket.SHUT_WR)
            self.server.completed.put(port)
        except Exception as error:
            self.server.completed.put(repr(error))
            raise


@contextmanager
def backend(directory, scheme, endpoint, reflect_port, selected):
    stop_name, ready_name = ["Local\\PinProxyQA_" + uuid.uuid4().hex for _ in range(2)]
    stop, ready = [kernel.CreateEventW(None, True, False, name) for name in (stop_name, ready_name)]
    check(stop and ready, "control events")
    command = [directory / "PinProxy.WinDivert.exe", "--test-net",
               "--processes=" + ";".join(x.name for x in selected), "--proxy", f"{scheme}://127.0.0.1:{endpoint}",
               "--proxy-port", str(reflect_port), "--stop-event", stop_name, "--ready-event", ready_name]
    log = directory.parent / (scheme + ".log")
    try:
        with log.open("wb") as output, subprocess.Popen(command, cwd=directory, stderr=output,
                                                       creationflags=subprocess.CREATE_NO_WINDOW) as process:
            try:
                deadline = time.monotonic() + 15
                while kernel.WaitForSingleObject(ready, 100) != 0:
                    check(process.poll() is None and time.monotonic() < deadline, "backend not ready")
                yield
            finally:
                kernel.SetEvent(stop)
                try:
                    check(process.wait(timeout=5) == 0, f"backend exit {process.returncode}")
                except subprocess.TimeoutExpired:
                    process.kill()
                    raise
        text = log.read_text(encoding="utf-8")
        check("ip.DstAddr == 203.0.113.7" in text, "wrong capture filter")
        check(all(x.name in text for x in selected), "missing selected process")
    except Exception:
        print(log.read_text(encoding="utf-8", errors="replace")[:5000])
        raise
    finally:
        kernel.CloseHandle(stop)
        kernel.CloseHandle(ready)


def test(directory, probe):
    check(os.getenv("GITHUB_ACTIONS") == "true" and os.getenv("RUNNER_ENVIRONMENT") == "github-hosted",
          "run only on a disposable GitHub-hosted Windows runner")
    check(ct.windll.shell32.IsUserAnAdmin(), "runner is not elevated")
    clients = []
    for name in ["QA Client A.exe", "应用B.exe", "Control.exe"]:
        clients.append(Path(shutil.copyfile(probe, directory.parent / name)))
    with socket.socket() as temp:
        temp.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        temp.bind(("127.0.0.1", 0))
        temp.listen()
        reflect_port = temp.getsockname()[1]
        # The backend must fail before opening a new driver handle and must
        # leave the occupied port and the next startup attempt unaffected.
        failed = subprocess.run([directory / "PinProxy.WinDivert.exe", "--test-net",
                                 "--processes", clients[0].name, "--proxy-port", str(reflect_port)],
                                cwd=directory, timeout=5, capture_output=True,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        check(failed.returncode == 20 and b"failed to start local reflection listener" in failed.stderr and
              b"WinDivert opened" not in failed.stderr, "listener conflict was not reported")
        print("PASS occupied reflection port rejected before capture")
    with guard(directory) as direct:
        # Keep the upstream handshake open while stopping, then immediately
        # reuse the listener below. A hung worker would keep the backend alive.
        with socket.socket() as stalled:
            stalled.bind(("127.0.0.1", 0))
            stalled.listen()
            stalled.settimeout(8)
            child = connection = None
            try:
                with backend(directory, "socks5", stalled.getsockname()[1], reflect_port, clients[:2]):
                    child = subprocess.Popen([clients[0], "23999"], creationflags=subprocess.CREATE_NO_WINDOW)
                    connection, _ = stalled.accept()
                    connection.settimeout(3)
                    with connection.makefile("rb") as reader:
                        check(reader.read(3) == b"\x05\x01\x00", "stalled proxy did not receive greeting")
                    check(child.poll() is None, "client exited before the stop event")
                try:
                    check(connection.recv(1) == b"", "upstream socket not closed at stop")
                except ConnectionResetError:
                    pass  # Stop can abort a pending handshake.
                check(direct.empty(), "stalled connection fell back to direct")
                print("PASS stop during upstream handshake")
            finally:
                if connection is not None:
                    connection.close()
                if child is not None:
                    if child.poll() is None:
                        child.kill()
                    child.wait(timeout=5)
        for i, scheme in enumerate(["socks5", "http", "socks5"]):
            selected = [clients[i % 3], clients[(i + 1) % 3]]
            control = clients[(i + 2) % 3]
            start = 24000 + i*100
            with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Proxy) as proxy:
                proxy.scheme, proxy.completed = scheme, Queue()
                server = threading.Thread(target=proxy.serve_forever, daemon=True)
                server.start()
                try:
                    with backend(directory, scheme, proxy.server_address[1], reflect_port, selected):
                        with subprocess.Popen([control, str(start)], creationflags=subprocess.CREATE_NO_WINDOW) as child:
                            try:
                                check(direct.get(timeout=5) == start, "unselected flow not passed through")
                            finally:
                                child.kill()
                        ports = list(range(start + 1, start + 17))

                        def send(port):
                            subprocess.run([selected[port % 2], str(port)], timeout=15, check=True,
                                           creationflags=subprocess.CREATE_NO_WINDOW)
                        send(ports[0])
                        with ThreadPoolExecutor(max_workers=8) as pool:
                            list(pool.map(send, ports[1:]))
                        replies = [proxy.completed.get(timeout=2) for _ in ports]
                        check(set(replies) == set(ports), f"wrong target or payload {replies}")
                        check(direct.empty(), "selected connection unexpectedly went direct")
                    print(f"PASS {scheme}, round {i+1}: 16 full TCP exchanges, 1 direct control, graceful exit")
                finally:
                    proxy.shutdown()
                    server.join(timeout=3)


if __name__ == "__main__":
    test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
