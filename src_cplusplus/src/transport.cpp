#include "transport.hpp"

namespace pinproxy {
namespace {

uint16_t native_port_to_uint16(DWORD value) {
    uint8_t bytes[4]{};
    memcpy(bytes, &value, sizeof(value));
    return read_be16(bytes);
}

uint32_t native_address_to_be(DWORD value) {
    return ntohl(value);
}

std::optional<ProcessOwner> build_owner(DWORD pid, Log& log) {
    if (pid <= 4 || pid == GetCurrentProcessId()) {
        return std::nullopt;
    }

    // Avoid enumerating every process for each new TCP connection. The snapshot
    // fallback still handles protected processes which deny a query handle.
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        std::wstring image(32768, L'\0');
        DWORD length = static_cast<DWORD>(image.size());
        const bool found = QueryFullProcessImageNameW(process, 0, image.data(), &length) != FALSE;
        CloseHandle(process);
        if (found) {
            image.resize(length);
            auto name = normalize_process_name(image);
            if (!name.empty()) {
                return ProcessOwner{pid, name};
            }
        }
    }

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        log.warn(L"failed to create process snapshot for PID " + std::to_wstring(pid) +
            L": " + format_win32_error(GetLastError()));
        return std::nullopt;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == pid) {
                CloseHandle(snapshot);
                auto name = normalize_process_name(entry.szExeFile);
                if (name.empty()) {
                    log.warn(L"process snapshot returned empty exe name for PID " + std::to_wstring(pid));
                    return std::nullopt;
                }
                return ProcessOwner{pid, name};
            }
        } while (Process32NextW(snapshot, &entry));
    } else {
        log.warn(L"failed to enumerate process snapshot for PID " + std::to_wstring(pid) +
            L": " + format_win32_error(GetLastError()));
    }

    CloseHandle(snapshot);
    log.warn(L"owning PID " + std::to_wstring(pid) + L" was not found in process snapshot");
    return std::nullopt;
}

} // namespace

std::optional<ProcessOwner> find_owner(const FlowTuple& tuple, Log& log) {
    // Keep a per-thread buffer so the common case needs just one table read per SYN.
    thread_local std::vector<uint8_t> buffer(32 * 1024);
    DWORD size = static_cast<DWORD>(buffer.size());
    DWORD result = ERROR_INSUFFICIENT_BUFFER;
    // Other processes may open sockets between the size query and the actual read.
    for (int attempt = 0; result == ERROR_INSUFFICIENT_BUFFER && attempt < 4; ++attempt) {
        if (size > buffer.size()) {
            buffer.resize(static_cast<size_t>(size) + 4096);
            size = static_cast<DWORD>(buffer.size());
        }
        result = GetExtendedTcpTable(buffer.data(), &size,
            FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
    }
    if (result != NO_ERROR || buffer.empty()) {
        log.warn(L"GetExtendedTcpTable failed: " + std::to_wstring(result));
        return std::nullopt;
    }

    auto table = reinterpret_cast<PMIB_TCPTABLE_OWNER_PID>(buffer.data());
    for (DWORD i = 0; i < table->dwNumEntries; i++) {
        auto& row = table->table[i];
        if ((row.dwState == MIB_TCP_STATE_SYN_SENT || row.dwState == MIB_TCP_STATE_ESTAB) &&
            native_address_to_be(row.dwLocalAddr) == tuple.source_address &&
            native_port_to_uint16(row.dwLocalPort) == tuple.source_port &&
            native_address_to_be(row.dwRemoteAddr) == tuple.destination_address &&
            native_port_to_uint16(row.dwRemotePort) == tuple.destination_port) {
            return build_owner(row.dwOwningPid, log);
        }
    }

    return std::nullopt;
}

bool ProxyHandshake::write(const uint8_t* data, int length) {
    for (int offset = 0; offset < length;) {
        if (stop.stop_requested() || std::chrono::steady_clock::now() >= deadline) return false;
        int sent = send(socket, reinterpret_cast<const char*>(data + offset), length - offset, 0);
        if (sent <= 0) return false;
        offset += sent;
    }
    return true;
}

bool ProxyHandshake::read(uint8_t* data, int length) {
    for (int offset = 0; offset < length;) {
        // A trickling proxy must not restart the timeout with every byte.
        using namespace std::chrono;
        auto us = duration_cast<microseconds>(deadline - steady_clock::now()).count();
        if (us <= 0 || stop.stop_requested()) return false;
        // On Windows shutdown(SD_BOTH) need not wake a pending select. Poll
        // cancellation without extending the absolute handshake deadline.
        timeval remaining{0, static_cast<long>(std::min<int64_t>(us, 100000))};
        fd_set reads;
        FD_ZERO(&reads);
        FD_SET(socket, &reads);
        const auto ready = select(0, &reads, nullptr, nullptr, &remaining);
        if (ready == SOCKET_ERROR || stop.stop_requested()) return false;
        if (ready == 0) continue;
        int count = recv(socket, reinterpret_cast<char*>(data + offset), length - offset, 0);
        if (count <= 0) return false;
        offset += count;
    }
    return true;
}

// Keep separate queues so backpressure in one direction cannot stall the other.
// A FIN closes only its own direction, allowing request/response protocols to finish.
RelayResult relay_bidirectional(SOCKET client, SOCKET upstream, std::stop_token stop) {
    struct Direction {
        SOCKET source;
        SOCKET target;
        uint64_t& transferred;
        std::vector<char> buffer = std::vector<char>(32 * 1024);
        int offset = 0;
        int size = 0;
        bool eof = false;
    };

    RelayResult result;
    Direction directions[]{{client, upstream, result.client_to_proxy}, {upstream, client, result.proxy_to_client}};
    u_long nonblocking = 1;
    if (ioctlsocket(client, FIONBIO, &nonblocking) || ioctlsocket(upstream, FIONBIO, &nonblocking)) {
        result.reason = L"cannot set nonblocking mode: " + format_win32_error(WSAGetLastError());
        return result;
    }

    while (!stop.stop_requested() && !(directions[0].eof && directions[1].eof)) {
        fd_set reads, writes;
        FD_ZERO(&reads);
        FD_ZERO(&writes);
        for (auto& dir : directions) {
            if (dir.size > 0) {
                FD_SET(dir.target, &writes);
            } else if (!dir.eof) {
                FD_SET(dir.source, &reads);
            }
        }
        timeval timeout{1, 0};
        int ready = select(0, &reads, &writes, nullptr, &timeout);
        if (ready == 0) {
            continue;
        }
        if (ready == SOCKET_ERROR) {
            result.reason = L"select failed: " + format_win32_error(WSAGetLastError());
            return result;
        }

        for (auto& dir : directions) {
            if (FD_ISSET(dir.source, &reads)) {
                int count = recv(dir.source, dir.buffer.data(), static_cast<int>(dir.buffer.size()), 0);
                if (count == SOCKET_ERROR) {
                    if (WSAGetLastError() == WSAEWOULDBLOCK) {
                        continue;
                    }
                    result.reason = L"recv failed: " + format_win32_error(WSAGetLastError());
                    return result;
                }
                if (count == 0) {
                    dir.eof = true;
                    shutdown(dir.target, SD_SEND);
                }
                dir.offset = 0;
                dir.size = count;
            } else if (FD_ISSET(dir.target, &writes)) {
                int count = send(dir.target, dir.buffer.data() + dir.offset, dir.size, 0);
                if (count <= 0) {
                    if (count == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
                        continue;
                    }
                    result.reason = L"send failed: " + format_win32_error(WSAGetLastError());
                    return result;
                }
                dir.offset += count;
                dir.size -= count;
                dir.transferred += count;
            }
        }
    }
    result.reason = stop.stop_requested() ? L"stopped" : L"eof";
    return result;
}

} // namespace pinproxy
