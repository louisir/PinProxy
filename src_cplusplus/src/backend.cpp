#include "common.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>

namespace {

using namespace agr;

constexpr int kLayerNetwork = 0;
constexpr int kWinDivertShutdownBoth = 0x3;
constexpr size_t kMtuMax = 40 + 0xFFFF;

std::wstring format_win32_error_with_code(DWORD error) {
    return format_win32_error(error) + L" (" + std::to_wstring(error) + L")";
}

bool should_retry_windivert_open(DWORD error) {
    return error == ERROR_SERVICE_DISABLED ||
        error == ERROR_SERVICE_MARKED_FOR_DELETE ||
        error == ERROR_SERVICE_REQUEST_TIMEOUT ||
        error == ERROR_SERVICE_DATABASE_LOCKED;
}

struct WinDivertAddress {
    int64_t timestamp;
    uint32_t flags;
    uint32_t reserved2;
    uint32_t if_idx;
    uint32_t sub_if_idx;
    uint8_t reserved[56];

    bool outbound() const { return (flags & (1u << 17)) != 0; }
    bool ipv6() const { return (flags & (1u << 20)) != 0; }
    void set_outbound(bool value) {
        if (value) {
            flags |= (1u << 17);
        } else {
            flags &= ~(1u << 17);
        }
    }
};

static_assert(sizeof(WinDivertAddress) == 80);

using WinDivertOpenFn = HANDLE(__cdecl*)(const char*, int, int16_t, uint64_t);
using WinDivertRecvFn = BOOL(__cdecl*)(HANDLE, void*, UINT, UINT*, WinDivertAddress*);
using WinDivertSendFn = BOOL(__cdecl*)(HANDLE, const void*, UINT, UINT*, WinDivertAddress*);
using WinDivertShutdownFn = BOOL(__cdecl*)(HANDLE, int);
using WinDivertCloseFn = BOOL(__cdecl*)(HANDLE);
using WinDivertCalcChecksumsFn = BOOL(__cdecl*)(void*, UINT, WinDivertAddress*, uint64_t);

struct WinDivertApi {
    HMODULE module = nullptr;
    WinDivertOpenFn open = nullptr;
    WinDivertRecvFn recv = nullptr;
    WinDivertSendFn send = nullptr;
    WinDivertShutdownFn shutdown = nullptr;
    WinDivertCloseFn close = nullptr;
    WinDivertCalcChecksumsFn calc_checksums = nullptr;

    ~WinDivertApi() {
        if (module) {
            FreeLibrary(module);
        }
    }

    bool load(const std::filesystem::path& directory, std::wstring& error) {
        if (!directory.empty()) {
            SetDllDirectoryW(directory.c_str());
        }

        auto dll_path = directory.empty() ? std::filesystem::path(L"WinDivert.dll") : directory / L"WinDivert.dll";
        auto sys_path = directory.empty() ? std::filesystem::path(L"WinDivert64.sys") : directory / L"WinDivert64.sys";
        if (!directory.empty() && !std::filesystem::exists(dll_path)) {
            error = L"WinDivert.dll was not found in " + directory.wstring();
            return false;
        }
        if (!directory.empty() && !std::filesystem::exists(sys_path)) {
            error = L"WinDivert64.sys was not found in " + directory.wstring();
            return false;
        }

        module = LoadLibraryW(dll_path.c_str());
        if (!module) {
            error = L"Failed to load WinDivert.dll: " + format_win32_error(GetLastError());
            return false;
        }

        open = reinterpret_cast<WinDivertOpenFn>(GetProcAddress(module, "WinDivertOpen"));
        recv = reinterpret_cast<WinDivertRecvFn>(GetProcAddress(module, "WinDivertRecv"));
        send = reinterpret_cast<WinDivertSendFn>(GetProcAddress(module, "WinDivertSend"));
        shutdown = reinterpret_cast<WinDivertShutdownFn>(GetProcAddress(module, "WinDivertShutdown"));
        close = reinterpret_cast<WinDivertCloseFn>(GetProcAddress(module, "WinDivertClose"));
        calc_checksums = reinterpret_cast<WinDivertCalcChecksumsFn>(GetProcAddress(module, "WinDivertHelperCalcChecksums"));
        if (!open || !recv || !send || !shutdown || !close || !calc_checksums) {
            error = L"WinDivert.dll is missing required exports.";
            return false;
        }

        return true;
    }
};

struct FlowTuple {
    uint32_t source_address = 0;
    uint16_t source_port = 0;
    uint32_t destination_address = 0;
    uint16_t destination_port = 0;

    bool operator==(const FlowTuple& other) const = default;
};

struct FlowTupleHash {
    size_t operator()(const FlowTuple& value) const {
        size_t h = value.source_address;
        h = (h * 1315423911u) ^ value.destination_address;
        h = (h * 2654435761u) ^ value.source_port;
        h = (h * 2654435761u) ^ value.destination_port;
        return h;
    }
};

struct AcceptedKey {
    uint32_t remote_address = 0;
    uint16_t remote_port = 0;

    bool operator==(const AcceptedKey& other) const = default;
};

struct AcceptedKeyHash {
    size_t operator()(const AcceptedKey& value) const {
        return (static_cast<size_t>(value.remote_address) << 16) ^ value.remote_port;
    }
};

struct FlowMapping {
    FlowTuple original;
    ProcessOwner owner;
    std::chrono::steady_clock::time_point created_at;
};

struct FlowMap {
    std::mutex mutex;
    std::unordered_map<FlowTuple, FlowMapping, FlowTupleHash> by_original;
    std::unordered_map<AcceptedKey, FlowMapping, AcceptedKeyHash> by_accepted;

    FlowMapping add_or_update(const FlowTuple& tuple, const ProcessOwner& owner) {
        std::lock_guard lock(mutex);
        FlowMapping mapping{tuple, owner, std::chrono::steady_clock::now()};
        by_original[tuple] = mapping;
        by_accepted[{tuple.destination_address, tuple.source_port}] = mapping;
        return mapping;
    }

    std::optional<FlowMapping> original(const FlowTuple& tuple) {
        std::lock_guard lock(mutex);
        auto it = by_original.find(tuple);
        if (it == by_original.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    std::optional<FlowMapping> accepted(uint32_t remote_address, uint16_t remote_port) {
        std::lock_guard lock(mutex);
        auto it = by_accepted.find({remote_address, remote_port});
        if (it == by_accepted.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    void sweep(std::chrono::minutes max_age) {
        std::lock_guard lock(mutex);
        auto cutoff = std::chrono::steady_clock::now() - max_age;
        for (auto it = by_original.begin(); it != by_original.end();) {
            if (it->second.created_at < cutoff) {
                by_accepted.erase({it->first.destination_address, it->first.source_port});
                it = by_original.erase(it);
            } else {
                ++it;
            }
        }
    }
};

struct Ipv4TcpPacket {
    uint8_t* data = nullptr;
    uint32_t length = 0;
    uint32_t tcp_offset = 0;

    static std::optional<Ipv4TcpPacket> parse(uint8_t* data, uint32_t packet_length) {
        if (packet_length < 40) {
            return std::nullopt;
        }

        auto version = data[0] >> 4;
        auto header_length = static_cast<uint32_t>((data[0] & 0x0F) * 4);
        if (version != 4 || header_length < 20 || packet_length < header_length + 20 || data[9] != 6) {
            return std::nullopt;
        }

        auto frag = read_be16(data + 6);
        if ((frag & 0x1FFF) != 0 || (frag & 0x2000) != 0) {
            return std::nullopt;
        }

        auto total_length = read_be16(data + 2);
        if (total_length > packet_length || total_length < header_length + 20) {
            return std::nullopt;
        }

        return Ipv4TcpPacket{data, total_length, header_length};
    }

    uint32_t source_address() const { return read_be32(data + 12); }
    uint32_t destination_address() const { return read_be32(data + 16); }
    uint16_t source_port() const { return read_be16(data + tcp_offset); }
    uint16_t destination_port() const { return read_be16(data + tcp_offset + 2); }
    void source_address(uint32_t value) { write_be32(data + 12, value); }
    void destination_address(uint32_t value) { write_be32(data + 16, value); }
    void source_port(uint16_t value) { write_be16(data + tcp_offset, value); }
    void destination_port(uint16_t value) { write_be16(data + tcp_offset + 2, value); }
    bool syn() const { return (data[tcp_offset + 13] & 0x02) != 0; }
    bool ack() const { return (data[tcp_offset + 13] & 0x10) != 0; }
    FlowTuple tuple() const { return {source_address(), source_port(), destination_address(), destination_port()}; }
};

std::wstring tuple_text(const FlowTuple& tuple) {
    return ipv4_text(tuple.source_address) + L":" + std::to_wstring(tuple.source_port) +
        L"->" + ipv4_text(tuple.destination_address) + L":" + std::to_wstring(tuple.destination_port);
}

std::wstring target_text(uint32_t address, uint16_t port) {
    return ipv4_text(address) + L":" + std::to_wstring(port);
}

std::wstring join_names(const std::vector<std::wstring>& names) {
    std::wstring result;
    for (const auto& name : names) {
        if (!result.empty()) {
            result += L";";
        }
        result += name;
    }
    return result;
}

uint16_t native_port_to_uint16(DWORD value) {
    uint8_t bytes[4]{};
    memcpy(bytes, &value, sizeof(value));
    return read_be16(bytes);
}

uint32_t native_address_to_be(DWORD value) {
    return ntohl(value);
}

std::optional<ProcessOwner> build_owner(DWORD pid, Log& log) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        log.warn(L"failed to create process snapshot for PID " + std::to_wstring(pid) +
            L": " + format_win32_error(GetLastError()));
        return ProcessOwner{pid, L"pid:" + std::to_wstring(pid)};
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
                    return ProcessOwner{pid, L"pid:" + std::to_wstring(pid)};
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
    return ProcessOwner{pid, L"pid:" + std::to_wstring(pid)};
}

std::optional<ProcessOwner> find_owner(const FlowTuple& tuple, Log& log) {
    DWORD size = 0;
    auto result = GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    if (result != ERROR_INSUFFICIENT_BUFFER) {
        log.warn(L"GetExtendedTcpTable size query failed: " + std::to_wstring(result));
        return std::nullopt;
    }

    std::vector<uint8_t> buffer(size);
    result = GetExtendedTcpTable(buffer.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    if (result != NO_ERROR) {
        log.warn(L"GetExtendedTcpTable failed: " + std::to_wstring(result));
        return std::nullopt;
    }

    auto table = reinterpret_cast<PMIB_TCPTABLE_OWNER_PID>(buffer.data());
    for (DWORD i = 0; i < table->dwNumEntries; i++) {
        auto& row = table->table[i];
        if (native_address_to_be(row.dwLocalAddr) == tuple.source_address &&
            native_port_to_uint16(row.dwLocalPort) == tuple.source_port &&
            native_address_to_be(row.dwRemoteAddr) == tuple.destination_address &&
            native_port_to_uint16(row.dwRemotePort) == tuple.destination_port) {
            return build_owner(row.dwOwningPid, log);
        }
    }

    return std::nullopt;
}

bool contains_name(const std::set<std::wstring>& names, const std::wstring& name) {
    auto key = to_lower(name);
    return names.contains(name) || names.contains(key);
}

bool is_interesting_owner_name(const std::wstring& name) {
    auto lower = to_lower(name);
    return lower.find(L"antigravity") != std::wstring::npos ||
        lower.find(L"language_server") != std::wstring::npos ||
        lower == L"node.exe" ||
        lower == L"agy.exe" ||
        lower.rfind(L"pid:", 0) == 0;
}

struct Settings {
    ProxyEndpoint proxy;
    std::set<std::wstring> selected_processes;
    std::set<std::wstring> direct_processes;
    uint16_t reflection_port = 34010;
    std::filesystem::path log_path;
    std::filesystem::path windivert_dir;
    std::wstring stop_event_name;
    bool dry_run = false;
};

bool should_bypass_destination(const Settings& settings, uint32_t address, uint16_t port) {
    if (port == settings.reflection_port) {
        return true;
    }

    uint32_t proxy_address = 0;
    if (port == settings.proxy.port && parse_ipv4(settings.proxy.host, proxy_address) && proxy_address == address) {
        return true;
    }

    auto first = static_cast<uint8_t>(address >> 24);
    auto second = static_cast<uint8_t>(address >> 16);
    if (first == 0 || first == 10 || first == 127 || first >= 224) {
        return true;
    }
    if (first == 169 && second == 254) {
        return true;
    }
    if (first == 172 && second >= 16 && second <= 31) {
        return true;
    }
    if (first == 192 && second == 168) {
        return true;
    }
    return false;
}

SOCKET connect_tcp(const std::wstring& host, uint16_t port, Log& log) {
    ADDRINFOW hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    std::wstring port_text = std::to_wstring(port);
    ADDRINFOW* results = nullptr;
    int gai = GetAddrInfoW(host.c_str(), port_text.c_str(), &hints, &results);
    if (gai != 0) {
        log.warn(L"proxy DNS resolve failed host=" + host + L" port=" + port_text + L" code=" + std::to_wstring(gai));
        return INVALID_SOCKET;
    }

    SOCKET socket = INVALID_SOCKET;
    for (auto* item = results; item; item = item->ai_next) {
        socket = WSASocketW(item->ai_family, item->ai_socktype, item->ai_protocol, nullptr, 0, 0);
        if (socket == INVALID_SOCKET) {
            continue;
        }
        if (connect(socket, item->ai_addr, static_cast<int>(item->ai_addrlen)) == 0) {
            break;
        }
        auto error = WSAGetLastError();
        log.warn(L"proxy TCP connect attempt failed host=" + host + L" port=" + port_text +
            L" family=" + std::to_wstring(item->ai_family) + L": " + format_win32_error(error));
        closesocket(socket);
        socket = INVALID_SOCKET;
    }

    FreeAddrInfoW(results);
    return socket;
}

bool send_all(SOCKET socket, const uint8_t* data, int length) {
    int offset = 0;
    while (offset < length) {
        int sent = send(socket, reinterpret_cast<const char*>(data + offset), length - offset, 0);
        if (sent <= 0) {
            return false;
        }
        offset += sent;
    }
    return true;
}

bool recv_exact(SOCKET socket, uint8_t* data, int length) {
    int offset = 0;
    while (offset < length) {
        int read = recv(socket, reinterpret_cast<char*>(data + offset), length - offset, 0);
        if (read <= 0) {
            return false;
        }
        offset += read;
    }
    return true;
}

bool connect_socks5(SOCKET upstream, const FlowMapping& mapping, Log& log) {
    auto target = target_text(mapping.original.destination_address, mapping.original.destination_port);
    log.info(L"SOCKS5 handshake start target=" + target + L" flow=" + tuple_text(mapping.original));

    uint8_t hello[]{0x05, 0x01, 0x00};
    if (!send_all(upstream, hello, sizeof(hello))) {
        log.warn(L"SOCKS5 proxy hello send failed target=" + target + L": " + format_win32_error(WSAGetLastError()));
        return false;
    }
    uint8_t response[2]{};
    if (!recv_exact(upstream, response, 2) || response[0] != 0x05 || response[1] != 0x00) {
        log.warn(L"SOCKS5 proxy rejected no-auth negotiation target=" + target + L"; response=" +
            std::to_wstring(response[0]) + L"," + std::to_wstring(response[1]));
        return false;
    }

    uint8_t request[10]{};
    request[0] = 0x05;
    request[1] = 0x01;
    request[2] = 0x00;
    request[3] = 0x01;
    write_be32(request + 4, mapping.original.destination_address);
    write_be16(request + 8, mapping.original.destination_port);

    if (!send_all(upstream, request, sizeof(request))) {
        log.warn(L"SOCKS5 proxy request send failed target=" + target + L": " + format_win32_error(WSAGetLastError()));
        return false;
    }

    uint8_t header[4]{};
    if (!recv_exact(upstream, header, 4) || header[0] != 0x05 || header[1] != 0x00) {
        log.warn(L"SOCKS5 proxy connect failed target=" + target + L"; code=" + std::to_wstring(header[1]));
        return false;
    }

    int address_length = header[3] == 0x01 ? 4 : (header[3] == 0x04 ? 16 : -1);
    if (header[3] == 0x03) {
        uint8_t length = 0;
        if (!recv_exact(upstream, &length, 1)) {
            log.warn(L"SOCKS5 proxy closed while reading domain reply length target=" + target);
            return false;
        }
        address_length = length;
    }
    if (address_length < 0) {
        log.warn(L"SOCKS5 proxy returned invalid address type target=" + target +
            L"; addressType=" + std::to_wstring(header[3]));
        return false;
    }
    std::vector<uint8_t> ignored(address_length + 2);
    if (!recv_exact(upstream, ignored.data(), static_cast<int>(ignored.size()))) {
        log.warn(L"SOCKS5 proxy closed while reading connect reply target=" + target);
        return false;
    }
    log.info(L"SOCKS5 CONNECT accepted target=" + target + L" flow=" + tuple_text(mapping.original));
    return true;
}

bool connect_http(SOCKET upstream, const FlowMapping& mapping, Log& log) {
    auto host = ipv4_text(mapping.original.destination_address);
    auto target = target_text(mapping.original.destination_address, mapping.original.destination_port);
    log.info(L"HTTP CONNECT start target=" + target + L" flow=" + tuple_text(mapping.original));
    auto request_w = L"CONNECT " + host + L":" + std::to_wstring(mapping.original.destination_port) +
        L" HTTP/1.1\r\nHost: " + host + L":" + std::to_wstring(mapping.original.destination_port) +
        L"\r\nProxy-Connection: keep-alive\r\n\r\n";
    auto request = narrow_utf8(request_w);
    if (!send_all(upstream, reinterpret_cast<const uint8_t*>(request.data()), static_cast<int>(request.size()))) {
        log.warn(L"HTTP CONNECT request send failed target=" + target + L": " + format_win32_error(WSAGetLastError()));
        return false;
    }

    std::string header;
    char ch = 0;
    while (header.size() < 8192) {
        int read = recv(upstream, &ch, 1, 0);
        if (read <= 0) {
            log.warn(L"HTTP proxy closed during CONNECT response target=" + target);
            return false;
        }
        header.push_back(ch);
        if (header.size() >= 4 && header.ends_with("\r\n\r\n")) {
            if (!header.starts_with("HTTP/1.1 2") && !header.starts_with("HTTP/1.0 2")) {
                auto first_line = header.substr(0, header.find("\r\n"));
                log.warn(L"HTTP proxy CONNECT failed: " + widen_utf8(first_line));
                return false;
            }
            log.info(L"HTTP CONNECT accepted target=" + target + L" flow=" + tuple_text(mapping.original));
            return true;
        }
    }
    log.warn(L"HTTP CONNECT response header too large target=" + target);
    return false;
}

struct SocketGuard {
    SOCKET socket = INVALID_SOCKET;

    explicit SocketGuard(SOCKET value) : socket(value) {}
    ~SocketGuard() {
        close();
    }

    void close() {
        if (socket != INVALID_SOCKET) {
            closesocket(socket);
            socket = INVALID_SOCKET;
        }
    }

    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
};

struct RelayResult {
    uint64_t client_to_proxy = 0;
    uint64_t proxy_to_client = 0;
    std::wstring reason;
};

bool relay_send_all(SOCKET destination, const char* data, int length, std::wstring& reason) {
    int offset = 0;
    while (offset < length) {
        int sent = send(destination, data + offset, length - offset, 0);
        if (sent <= 0) {
            reason = L"send failed: " + format_win32_error(WSAGetLastError());
            return false;
        }
        offset += sent;
    }
    return true;
}

RelayResult relay_bidirectional(SOCKET client, SOCKET upstream) {
    RelayResult result;
    std::vector<char> buffer(64 * 1024);
    while (true) {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(client, &read_set);
        FD_SET(upstream, &read_set);

        int ready = select(0, &read_set, nullptr, nullptr, nullptr);
        if (ready <= 0) {
            result.reason = ready == 0
                ? L"select returned 0"
                : L"select failed: " + format_win32_error(WSAGetLastError());
            break;
        }

        if (FD_ISSET(client, &read_set)) {
            int read = recv(client, buffer.data(), static_cast<int>(buffer.size()), 0);
            if (read <= 0) {
                result.reason = read == 0
                    ? L"client eof"
                    : L"client recv failed: " + format_win32_error(WSAGetLastError());
                break;
            }
            std::wstring reason;
            if (!relay_send_all(upstream, buffer.data(), read, reason)) {
                result.reason = L"client->proxy " + reason;
                break;
            }
            result.client_to_proxy += static_cast<uint64_t>(read);
        }

        if (FD_ISSET(upstream, &read_set)) {
            int read = recv(upstream, buffer.data(), static_cast<int>(buffer.size()), 0);
            if (read <= 0) {
                result.reason = read == 0
                    ? L"proxy eof"
                    : L"proxy recv failed: " + format_win32_error(WSAGetLastError());
                break;
            }
            std::wstring reason;
            if (!relay_send_all(client, buffer.data(), read, reason)) {
                result.reason = L"proxy->client " + reason;
                break;
            }
            result.proxy_to_client += static_cast<uint64_t>(read);
        }
    }
    return result;
}

class RelayServer {
public:
    RelayServer(Settings settings, FlowMap& flow_map, Log& log)
        : settings_(std::move(settings)), flow_map_(flow_map), log_(log) {}

    bool start() {
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) {
            return false;
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons(settings_.reflection_port);
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener_, SOMAXCONN) != 0) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return false;
        }

        thread_ = std::thread([this] { run(); });
        return true;
    }

    ~RelayServer() {
        stop_ = true;
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
    }

private:
    void run() {
        log_.info(L"local reflection listener started on 0.0.0.0:" + std::to_wstring(settings_.reflection_port));
        while (!stop_) {
            sockaddr_in peer{};
            int peer_len = sizeof(peer);
            SOCKET client = accept(listener_, reinterpret_cast<sockaddr*>(&peer), &peer_len);
            if (client == INVALID_SOCKET) {
                if (!stop_) {
                    Sleep(50);
                }
                continue;
            }
            std::thread([this, client, peer] { handle_client(client, peer); }).detach();
        }
    }

    void handle_client(SOCKET client, sockaddr_in peer) {
        SocketGuard close_client(client);

        uint32_t remote_address = ntohl(peer.sin_addr.s_addr);
        uint16_t remote_port = ntohs(peer.sin_port);
        std::optional<FlowMapping> mapping;
        for (int i = 0; i < 40; i++) {
            mapping = flow_map_.accepted(remote_address, remote_port);
            if (mapping) {
                break;
            }
            Sleep(25);
        }

        if (!mapping) {
            log_.warn(L"no mapping for reflected peer " + ipv4_text(remote_address) + L":" + std::to_wstring(remote_port));
            return;
        }

        log_.info(L"accepted reflected peer " + target_text(remote_address, remote_port) +
            L" mapped to " + mapping->owner.name + L" " + tuple_text(mapping->original));

        SOCKET upstream = connect_tcp(settings_.proxy.host, settings_.proxy.port, log_);
        if (upstream == INVALID_SOCKET) {
            log_.warn(L"failed to connect upstream proxy " + proxy_to_string(settings_.proxy) +
                L": " + format_win32_error(WSAGetLastError()));
            return;
        }
        SocketGuard close_upstream(upstream);
        log_.info(L"upstream proxy TCP connected " + proxy_to_string(settings_.proxy) +
            L" for flow " + tuple_text(mapping->original));

        bool connected = settings_.proxy.scheme == L"socks5"
            ? connect_socks5(upstream, *mapping, log_)
            : connect_http(upstream, *mapping, log_);
        if (!connected) {
            return;
        }

        log_.info(L"relay connected " + mapping->owner.name + L" " + tuple_text(mapping->original) +
            L" via " + proxy_to_string(settings_.proxy));
        auto relay = relay_bidirectional(client, upstream);
        log_.info(L"relay closed " + mapping->owner.name + L" " + tuple_text(mapping->original) +
            L" client->proxy=" + std::to_wstring(relay.client_to_proxy) + L" bytes, " +
            L"proxy->client=" + std::to_wstring(relay.proxy_to_client) + L" bytes (" + relay.reason + L")");
    }

    Settings settings_;
    FlowMap& flow_map_;
    Log& log_;
    SOCKET listener_ = INVALID_SOCKET;
    std::atomic_bool stop_ = false;
    std::thread thread_;
};

class Redirector {
public:
    Redirector(Settings settings, Log& log, WinDivertApi& api, HANDLE stop_event)
        : settings_(std::move(settings)), log_(log), api_(api), stop_event_(stop_event) {}

    int run() {
        RelayServer relay(settings_, flow_map_, log_);
        if (!relay.start()) {
            log_.error(L"failed to start local reflection listener");
            return 20;
        }

        DWORD open_error = 0;
        HANDLE handle = INVALID_HANDLE_VALUE;
        for (int attempt = 1; attempt <= 8; ++attempt) {
            handle = api_.open("outbound and ip and tcp", kLayerNetwork, 123, 0);
            if (handle != INVALID_HANDLE_VALUE) {
                break;
            }

            open_error = GetLastError();
            if (!should_retry_windivert_open(open_error) || attempt == 8) {
                break;
            }

            log_.warn(L"WinDivertOpen failed, retrying: " + format_win32_error_with_code(open_error));
            Sleep(750);
        }

        if (handle == INVALID_HANDLE_VALUE) {
            log_.error(L"WinDivertOpen failed: " + format_win32_error_with_code(open_error));
            return open_error == ERROR_ACCESS_DENIED ? 5 : 11;
        }
        auto close_handle = std::unique_ptr<void, std::function<void(void*)>>(handle, [this](void* h) {
            api_.close(reinterpret_cast<HANDLE>(h));
        });

        log_.info(L"WinDivert opened with filter: outbound and ip and tcp");
        std::atomic_bool stopping = false;
        std::thread stop_thread;
        if (stop_event_) {
            stop_thread = std::thread([this, handle, &stopping] {
                auto wait = WaitForSingleObject(stop_event_, INFINITE);
                if (wait == WAIT_OBJECT_0) {
                    stopping = true;
                    log_.info(L"stop event signaled; shutting down WinDivert handle");
                    if (!api_.shutdown(handle, kWinDivertShutdownBoth)) {
                        log_.warn(L"WinDivertShutdown failed during stop: " + format_win32_error(GetLastError()));
                    }
                } else {
                    log_.warn(L"stop event wait failed: " + format_win32_error(GetLastError()));
                }
            });
        }

        std::vector<uint8_t> packet(kMtuMax);
        auto last_sweep = std::chrono::steady_clock::now();

        while (!stopping) {
            WinDivertAddress address{};
            UINT length = 0;
            if (!api_.recv(handle, packet.data(), static_cast<UINT>(packet.size()), &length, &address)) {
                if (stopping) {
                    log_.info(L"WinDivertRecv stopped after shutdown request");
                    break;
                }
                log_.warn(L"WinDivertRecv failed: " + format_win32_error(GetLastError()));
                continue;
            }

            auto parsed = Ipv4TcpPacket::parse(packet.data(), length);
            if (!parsed) {
                send(handle, packet.data(), length, address);
                continue;
            }

            auto original_tuple = parsed->tuple();
            bool modified = try_rewrite(*parsed, address);
            if (modified) {
                if (!api_.calc_checksums(packet.data(), parsed->length, &address, 0)) {
                    log_.warn(L"checksum calculation failed for " + tuple_text(original_tuple) +
                        L": " + format_win32_error(GetLastError()));
                }
            }

            send(handle, packet.data(), parsed->length, address);

            if (std::chrono::steady_clock::now() - last_sweep > std::chrono::minutes(1)) {
                flow_map_.sweep(std::chrono::minutes(10));
                last_sweep = std::chrono::steady_clock::now();
            }
        }

        if (stop_thread.joinable()) {
            stop_thread.join();
        }
        log_.info(L"WinDivert handle closing");
        return 0;
    }

private:
    bool try_rewrite(Ipv4TcpPacket& packet, WinDivertAddress& address) {
        if (!address.outbound() || address.ipv6()) {
            return false;
        }

        auto tuple = packet.tuple();
        if (tuple.source_port == settings_.reflection_port) {
            auto mapping = flow_map_.accepted(tuple.destination_address, tuple.destination_port);
            if (mapping) {
                rewrite_proxy_to_client(packet, *mapping, address);
                return true;
            }
        }

        auto existing = flow_map_.original(tuple);
        if (existing) {
            rewrite_client_to_proxy(packet, *existing, address);
            return true;
        }

        if (!packet.syn() || packet.ack()) {
            return false;
        }

        if (should_bypass_destination(settings_, tuple.destination_address, tuple.destination_port)) {
            return false;
        }

        auto owner = find_owner(tuple, log_);
        if (!owner) {
            log_.warn(L"no owning process found for SYN " + tuple_text(tuple) + L"; allowing direct");
            return false;
        }

        if (contains_name(settings_.direct_processes, owner->name)) {
            if (is_interesting_owner_name(owner->name)) {
                log_.info(L"allow direct direct-process PID=" + std::to_wstring(owner->pid) +
                    L" " + owner->name + L" " + tuple_text(tuple));
            }
            return false;
        }
        if (!contains_name(settings_.selected_processes, owner->name)) {
            if (is_interesting_owner_name(owner->name)) {
                log_.warn(L"allow direct unselected interesting process PID=" + std::to_wstring(owner->pid) +
                    L" " + owner->name + L" " + tuple_text(tuple));
            }
            return false;
        }

        auto mapping = flow_map_.add_or_update(tuple, *owner);
        log_.info(L"proxy flow PID=" + std::to_wstring(owner->pid) + L" " + owner->name + L" " + tuple_text(tuple));
        rewrite_client_to_proxy(packet, mapping, address);
        return true;
    }

    void rewrite_client_to_proxy(Ipv4TcpPacket& packet, const FlowMapping& mapping, WinDivertAddress& address) {
        packet.source_address(mapping.original.destination_address);
        packet.destination_address(mapping.original.source_address);
        packet.destination_port(settings_.reflection_port);
        address.set_outbound(false);
    }

    void rewrite_proxy_to_client(Ipv4TcpPacket& packet, const FlowMapping& mapping, WinDivertAddress& address) {
        packet.source_address(mapping.original.destination_address);
        packet.destination_address(mapping.original.source_address);
        packet.source_port(mapping.original.destination_port);
        address.set_outbound(false);
    }

    void send(HANDLE handle, uint8_t* data, uint32_t length, WinDivertAddress& address) {
        UINT sent = 0;
        if (!api_.send(handle, data, length, &sent, &address)) {
            log_.warn(L"WinDivertSend failed: " + format_win32_error(GetLastError()));
        }
    }

    Settings settings_;
    Log& log_;
    WinDivertApi& api_;
    HANDLE stop_event_ = nullptr;
    FlowMap flow_map_;
};

struct Options {
    std::wstring proxy = L"socks5://127.0.0.1:10808";
    std::wstring processes;
    uint16_t proxy_port = 34010;
    std::filesystem::path log_path;
    std::filesystem::path windivert_dir;
    std::wstring stop_event_name;
    bool dry_run = false;
    bool help = false;
    std::vector<std::wstring> errors;
};

std::optional<std::wstring> read_value(const wchar_t* name, int& i, int argc, wchar_t** argv, std::vector<std::wstring>& errors) {
    if (i + 1 >= argc) {
        errors.push_back(L"Missing value for " + std::wstring(name));
        return std::nullopt;
    }
    return argv[++i];
}

Options parse_options(int argc, wchar_t** argv) {
    Options options;
    for (int i = 1; i < argc; i++) {
        std::wstring arg = argv[i];
        if (arg == L"-h" || arg == L"--help") {
            options.help = true;
        } else if (arg == L"--dry-run") {
            options.dry_run = true;
        } else if (arg == L"--proxy") {
            if (auto value = read_value(L"--proxy", i, argc, argv, options.errors)) options.proxy = *value;
        } else if (arg == L"--processes") {
            if (auto value = read_value(L"--processes", i, argc, argv, options.errors)) options.processes = *value;
        } else if (arg == L"--proxy-port") {
            if (auto value = read_value(L"--proxy-port", i, argc, argv, options.errors)) {
                auto port = std::wcstoul(value->c_str(), nullptr, 10);
                if (port == 0 || port > 65535) {
                    options.errors.push_back(L"Invalid --proxy-port value.");
                } else {
                    options.proxy_port = static_cast<uint16_t>(port);
                }
            }
        } else if (arg == L"--log") {
            if (auto value = read_value(L"--log", i, argc, argv, options.errors)) options.log_path = *value;
        } else if (arg == L"--windivert-dir") {
            if (auto value = read_value(L"--windivert-dir", i, argc, argv, options.errors)) options.windivert_dir = *value;
        } else if (arg == L"--stop-event") {
            if (auto value = read_value(L"--stop-event", i, argc, argv, options.errors)) options.stop_event_name = *value;
        } else {
            options.errors.push_back(L"Unknown option: " + arg);
        }
    }
    return options;
}

void print_help() {
    fwprintf(stdout, LR"(antigravity-redirector-windivert-native

Usage:
  antigravity-redirector-windivert-native --proxy <endpoint> --processes <exe1;exe2> [options]

Options:
  --proxy <endpoint>       Upstream SOCKS5/HTTP proxy.
  --processes <list>       Semicolon-separated process names to proxy.
  --proxy-port <port>      Local TCP reflection port. Default: 34010
  --log <path>             Log file path.
  --windivert-dir <dir>    Directory containing WinDivert.dll and WinDivert64.sys.
  --stop-event <name>      Named event signaled by the tray for graceful shutdown.
  --dry-run                Print configuration without opening WinDivert.
  -h, --help               Show help.

Scope:
  TCP IPv4 only.
)");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    WinsockRuntime winsock;
    auto options = parse_options(argc, argv);
    if (options.help) {
        print_help();
        return 0;
    }

    for (const auto& error : options.errors) {
        fwprintf(stderr, L"error: %ls\n", error.c_str());
    }
    if (!options.errors.empty()) {
        return 2;
    }

    ProxyEndpoint proxy;
    std::wstring proxy_error;
    if (!parse_proxy_endpoint(options.proxy, proxy, proxy_error)) {
        fwprintf(stderr, L"error: %ls\n", proxy_error.c_str());
        return 2;
    }

    auto process_list = split_process_names(options.processes);
    if (process_list.empty()) {
        fwprintf(stderr, L"error: At least one process name must be selected.\n");
        return 2;
    }

    Settings settings;
    settings.proxy = proxy;
    for (const auto& name : process_list) {
        settings.selected_processes.insert(name);
        settings.selected_processes.insert(to_lower(name));
    }
    auto direct_process_list = direct_processes();
    settings.direct_processes = direct_process_list;
    for (const auto& name : direct_process_list) {
        settings.direct_processes.insert(to_lower(name));
    }
    settings.reflection_port = options.proxy_port;
    settings.log_path = options.log_path;
    settings.windivert_dir = options.windivert_dir;
    settings.stop_event_name = options.stop_event_name;
    settings.dry_run = options.dry_run;

    Log log(settings.log_path);
    if (settings.dry_run) {
        fwprintf(stdout, L"Native WinDivert backend plan\n");
        fwprintf(stdout, L"Proxy: %ls\n", proxy_to_string(settings.proxy).c_str());
        fwprintf(stdout, L"Local reflection port: %u\n", settings.reflection_port);
        fwprintf(stdout, L"Processes: %ls\n", join_names(process_list).c_str());
        fwprintf(stdout, L"WinDivert dir: %ls\n", settings.windivert_dir.wstring().c_str());
        fwprintf(stdout, L"Stop event: %ls\n", settings.stop_event_name.empty() ? L"(none)" : settings.stop_event_name.c_str());
        return 0;
    }

    log.info(L"starting native WinDivert backend");
    log.info(L"proxy=" + proxy_to_string(settings.proxy));
    log.info(L"reflectionPort=" + std::to_wstring(settings.reflection_port));
    log.info(L"processes=" + join_names(process_list));
    log.info(L"directProcesses=" + join_process_names(direct_process_list));
    log.info(L"windivertDir=" + (settings.windivert_dir.empty() ? L"(default DLL search path)" : settings.windivert_dir.wstring()));
    log.info(L"stopEvent=" + (settings.stop_event_name.empty() ? L"(none)" : settings.stop_event_name));

    HANDLE stop_event = nullptr;
    if (!settings.stop_event_name.empty()) {
        stop_event = OpenEventW(SYNCHRONIZE, FALSE, settings.stop_event_name.c_str());
        if (!stop_event) {
            log.warn(L"failed to open stop event " + settings.stop_event_name + L": " + format_win32_error(GetLastError()));
        }
    }
    auto close_stop_event = std::unique_ptr<void, std::function<void(void*)>>(stop_event, [](void* h) {
        if (h) {
            CloseHandle(reinterpret_cast<HANDLE>(h));
        }
    });

    WinDivertApi api;
    std::wstring load_error;
    if (!api.load(settings.windivert_dir, load_error)) {
        log.error(load_error);
        return 10;
    }
    log.info(L"WinDivert runtime loaded");

    Redirector redirector(settings, log, api, stop_event);
    return redirector.run();
}
