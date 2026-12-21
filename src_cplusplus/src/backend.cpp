#include "upstream.hpp"
#include "transport.hpp"

#include <atomic>
#include <fcntl.h>
#include <future>
#include <io.h>
#include <stop_token>

namespace {

using namespace pinproxy;

constexpr int kLayerNetwork = 0;
constexpr int kWinDivertShutdownRecv = 0x1;
constexpr size_t kMtuMax = 40 + 0xFFFF;
constexpr size_t kMaxWorkers = 512;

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

    static bool check_files(const std::filesystem::path& directory, std::wstring& error) {
        for (const auto* file : {L"WinDivert.dll", L"WinDivert64.sys"}) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(directory / file, ec)) {
                error = L"Missing or inaccessible file: " + (directory / file).wstring();
                return false;
            }
        }
        return true;
    }

    bool load(const std::filesystem::path& directory, std::wstring& error) {
        if (!check_files(directory, error)) return false;
        auto dll_path = directory / L"WinDivert.dll";
        module = LoadLibraryExW(dll_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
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

bool connect_with_timeout(SOCKET socket, const ADDRINFOW& addr, std::stop_token stop) {
    u_long nonblocking = 1;
    if (ioctlsocket(socket, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        return false;
    }
    int result = connect(socket, addr.ai_addr, static_cast<int>(addr.ai_addrlen));
    if (result == SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) {
            return false;
        }
        for (int i = 0; ; ++i) {
            if (i >= 100 || stop.stop_requested()) {
                WSASetLastError(stop.stop_requested() ? WSAEINTR : WSAETIMEDOUT);
                return false;
            }
            fd_set writes, failures;
            FD_ZERO(&writes);
            FD_ZERO(&failures);
            FD_SET(socket, &writes);
            FD_SET(socket, &failures);
            timeval timeout{0, 100000};
            int ready = select(0, nullptr, &writes, &failures, &timeout);
            if (ready == SOCKET_ERROR) {
                return false;
            }
            if (ready == 0) {
                continue;
            }
            int error = 0;
            int size = sizeof(error);
            if (getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0) {
                return false;
            }
            if (error || FD_ISSET(socket, &failures)) {
                WSASetLastError(error ? error : WSAECONNREFUSED);
                return false;
            }
            break;
        }
    }

    nonblocking = 0;
    const DWORD handshake_timeout = 10000;
    const auto timeout = reinterpret_cast<const char*>(&handshake_timeout);
    return ioctlsocket(socket, FIONBIO, &nonblocking) == 0 &&
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, timeout, sizeof(handshake_timeout)) == 0 &&
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, timeout, sizeof(handshake_timeout)) == 0;
}

SOCKET connect_tcp(const std::wstring& host, uint16_t port, Log& log, std::stop_token stop) {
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
    for (auto* item = results; item && !stop.stop_requested(); item = item->ai_next) {
        socket = WSASocketW(item->ai_family, item->ai_socktype, item->ai_protocol, nullptr, 0, WSA_FLAG_OVERLAPPED);
        if (socket == INVALID_SOCKET) {
            continue;
        }
        if (connect_with_timeout(socket, *item, stop)) {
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

class RelayServer {
public:
    RelayServer(Settings settings, FlowMap& flow_map, Log& log)
        : settings_(std::move(settings)), flow_map_(flow_map), log_(log) {}

    bool start() {
        workers_.reserve(kMaxWorkers);
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) {
            return false;
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(settings_.reflection_port);
        const BOOL exclusive = TRUE;
        if (setsockopt(listener_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0 ||
            bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener_, SOMAXCONN) != 0) {
            auto error = WSAGetLastError();
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            WSASetLastError(error);
            return false;
        }

        thread_ = std::thread([this] { run(); });
        return true;
    }

    ~RelayServer() { stop(); }

    void stop() {
        if (!stop_.request_stop()) return;
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        for (auto& worker : workers_) worker.wait();
        workers_.clear();
    }

private:
    void run() {
        log_.info(L"local reflection listener started on 127.0.0.1:" + std::to_wstring(settings_.reflection_port));
        while (!stop_.stop_requested()) {
            sockaddr_in peer{};
            int peer_len = sizeof(peer);
            SOCKET client = accept(listener_, reinterpret_cast<sockaddr*>(&peer), &peer_len);
            if (client == INVALID_SOCKET) {
                if (!stop_.stop_requested()) {
                    Sleep(50);
                }
                continue;
            }
            sockaddr_in local{};
            int local_len = sizeof(local);
            if (getsockname(client, reinterpret_cast<sockaddr*>(&local), &local_len) != 0) {
                closesocket(client);
                continue;
            }
            FlowTuple reply{ntohl(local.sin_addr.s_addr), ntohs(local.sin_port),
                ntohl(peer.sin_addr.s_addr), ntohs(peer.sin_port)};
            auto mapping = flow_map_.claim(reply);
            if (!mapping) {
                closesocket(client);
                continue;
            }

            // Each task is joined before the server, its log or its map is destroyed.
            std::erase_if(workers_, [](auto& task) {
                return task.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            });
            if (workers_.size() >= kMaxWorkers) {
                closesocket(client);
                log_.warn(L"relay connection limit reached; closing new connection");
                continue;
            }
            try {
                workers_.emplace_back(std::async(std::launch::async, [this, client, mapping] {
                    try {
                        handle_client(client, *mapping);
                    } catch (const std::exception& ex) {
                        log_.warn(L"relay worker failed: " + widen_utf8(ex.what()));
                    }
                }));
            } catch (const std::exception&) {
                closesocket(client);
                log_.warn(L"failed to start relay worker");
            }
        }
    }

    void handle_client(SOCKET client, const FlowMapping& mapping) {
        SocketGuard close_client(client);
        // End just this relay when its tuple is reused. Forward a global stop to the same token.
        auto lifetime = mapping.lifetime;
        std::stop_callback global_stop(stop_.get_token(), [&] { lifetime.request_stop(); });
        auto stop = lifetime.get_token();
        std::stop_callback stop_client(stop, [client] {
            // Abort retired sockets instead of retransmitting FIN after the mapping is gone.
            linger reset{1, 0};
            setsockopt(client, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&reset), sizeof(reset));
        });
        if (stop.stop_requested()) {
            return;
        }
        log_.info(L"proxy flow PID=" + std::to_wstring(mapping.owner.pid) + L" " + mapping.owner.name +
            L" " + tuple_text(mapping.original));

        SOCKET upstream = connect_tcp(settings_.proxy.host, settings_.proxy.port, log_, stop);
        if (upstream == INVALID_SOCKET) {
            log_.warn(L"failed to connect upstream proxy " + proxy_to_string(settings_.proxy) +
                L": " + format_win32_error(WSAGetLastError()));
            return;
        }
        SocketGuard close_upstream(upstream);
        std::stop_callback stop_upstream(stop, [upstream] { shutdown(upstream, SD_BOTH); });
        log_.info(L"upstream proxy TCP connected " + proxy_to_string(settings_.proxy) +
            L" for flow " + tuple_text(mapping.original));

        ProxyHandshake handshake{upstream, stop};
        bool connected = settings_.proxy.scheme == L"socks5"
            ? connect_socks5(handshake, mapping, log_)
            : connect_http(handshake, mapping, log_);
        if (!connected) {
            return;
        }

        log_.info(L"relay connected " + mapping.owner.name + L" " + tuple_text(mapping.original) +
            L" via " + proxy_to_string(settings_.proxy));
        auto relay = relay_bidirectional(client, upstream, stop);
        log_.info(L"relay closed " + mapping.owner.name + L" " + tuple_text(mapping.original) +
            L" client->proxy=" + std::to_wstring(relay.client_to_proxy) + L" bytes, " +
            L"proxy->client=" + std::to_wstring(relay.proxy_to_client) + L" bytes (" + relay.reason + L")");
    }

    Settings settings_;
    FlowMap& flow_map_;
    Log& log_;
    SOCKET listener_ = INVALID_SOCKET;
    std::stop_source stop_;
    std::vector<std::future<void>> workers_;
    std::thread thread_;
};

class Redirector {
public:
    Redirector(Settings settings, Log& log, WinDivertApi& api, HANDLE stop_event)
        : settings_(std::move(settings)), log_(log), api_(api), stop_event_(stop_event) {}

    int run() {
        RelayServer relay(settings_, flow_map_, log_);
        if (!relay.start()) {
            auto error = WSAGetLastError();
            log_.error(L"failed to start local reflection listener on port " +
                std::to_wstring(settings_.reflection_port) + L": " + format_win32_error_with_code(error));
            return 20;
        }

        const auto filter = capture_filter(settings_);
        DWORD open_error = 0;
        HANDLE handle = INVALID_HANDLE_VALUE;
        for (int attempt = 1; attempt <= 8; ++attempt) {
            if (stop_event_ && WaitForSingleObject(stop_event_, 0) == WAIT_OBJECT_0) return 0;
            handle = api_.open(filter.c_str(), kLayerNetwork, 123, 0);
            if (handle != INVALID_HANDLE_VALUE) {
                break;
            }

            open_error = GetLastError();
            if (!should_retry_windivert_open(open_error) || attempt == 8) {
                break;
            }

            log_.warn(L"WinDivertOpen failed, retrying: " + format_win32_error_with_code(open_error));
            if (stop_event_) {
                if (WaitForSingleObject(stop_event_, 750) == WAIT_OBJECT_0) {
                    return 0;
                }
            } else {
                Sleep(750);
            }
        }

        if (handle == INVALID_HANDLE_VALUE) {
            log_.error(L"WinDivertOpen failed: " + format_win32_error_with_code(open_error));
            return open_error == ERROR_ACCESS_DENIED ? 5 : 11;
        }
        auto close_handle = std::unique_ptr<void, std::function<void(void*)>>(handle, [this](void* h) {
            api_.close(reinterpret_cast<HANDLE>(h));
        });

        log_.info(L"WinDivert opened with filter: " + widen_utf8(filter));
        std::vector<uint8_t> packet(kMtuMax);
        std::atomic_bool stopping = false;
        // If the receive loop exits on a driver error, do not block on an unsignaled tray event.
        std::jthread stop_thread;
        if (stop_event_) {
            stop_thread = std::jthread([this, handle, &stopping, &relay](std::stop_token cancel) {
                while (!cancel.stop_requested()) {
                    auto wait = WaitForSingleObject(stop_event_, 100);
                    if (wait == WAIT_TIMEOUT) continue;
                    if (wait != WAIT_OBJECT_0) {
                        log_.warn(L"stop event wait failed: " + format_win32_error(GetLastError()));
                    }
                    stopping = true;
                    // The reflected sockets' final packets still need reverse translation.
                    relay.stop();
                    log_.info(L"stopping relay; shutting down WinDivert handle");
                    // Keep sends available to reinject packets already received or queued.
                    if (!api_.shutdown(handle, kWinDivertShutdownRecv)) {
                        log_.warn(L"WinDivertShutdown failed during stop: " + format_win32_error(GetLastError()));
                    }
                    return;
                }
            });
        }

        if (!settings_.ready_event_name.empty()) {
            HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, settings_.ready_event_name.c_str());
            bool signaled = ready && SetEvent(ready);
            DWORD error = signaled ? 0 : GetLastError();
            if (ready) CloseHandle(ready);
            if (!signaled) {
                log_.error(L"failed to signal ready event: " + format_win32_error_with_code(error));
                return 12;
            }
        }
        auto last_sweep = std::chrono::steady_clock::now();

        while (true) {
            WinDivertAddress address{};
            UINT length = 0;
            if (!api_.recv(handle, packet.data(), static_cast<UINT>(packet.size()), &length, &address)) {
                if (stopping) {
                    log_.info(L"WinDivertRecv stopped after shutdown request");
                    break;
                }
                log_.error(L"WinDivertRecv failed: " + format_win32_error_with_code(GetLastError()));
                return 11;
            }

            auto parsed = Ipv4TcpPacket::parse(packet.data(), length);
            if (!parsed) {
                send(handle, packet.data(), length, address);
                continue;
            }

            parsed->network = {address.if_idx, address.sub_if_idx};
            auto original_tuple = parsed->tuple();
            auto route = address.outbound() && !address.ipv6()
                ? flow_map_.route(*parsed, settings_, [this, &stopping](const FlowTuple& tuple) {
                    if (stopping) return std::optional<ProcessOwner>{};
                    auto owner = find_owner(tuple, log_);
                    if (settings_.test_net) {
                        log_.info(L"TEST-NET owner " + tuple_text(tuple) + L" " +
                            (owner ? owner->name : L"unresolved"));
                    }
                    return owner;
                })
                : Route::direct;
            if (settings_.test_net && parsed->syn()) {
                log_.info(std::wstring(parsed->ack() ? L"TEST-NET SYN-ACK " : L"TEST-NET SYN ") +
                    tuple_text(original_tuple) + (route == Route::reflected ? L" reflected " :
                    route == Route::direct ? L" direct " : L" dropped ") + tuple_text(parsed->tuple()));
            }
            if (route == Route::drop) {
                continue;
            }
            if (route == Route::reflected) {
                // The listener lives on loopback. Deliver replies to the original
                // socket as inbound packets on its own network interface.
                const bool to_listener = parsed->destination_address() == INADDR_LOOPBACK;
                address.set_outbound(to_listener);
                if (!to_listener) {
                    address.if_idx = parsed->network.index;
                    address.sub_if_idx = parsed->network.sub_index;
                }
                if (!api_.calc_checksums(packet.data(), parsed->length, &address, 0)) {
                    log_.warn(L"checksum calculation failed for " + tuple_text(original_tuple) +
                        L": " + format_win32_error(GetLastError()));
                    continue;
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
    std::wstring ready_event_name;
    bool test_net = false;
    bool dry_run = false;
    bool help = false;
    std::vector<std::wstring> errors;
};

std::optional<std::wstring> read_value(const wchar_t* name, int& i, int argc, wchar_t** argv, std::vector<std::wstring>& errors) {
    if (i + 1 >= argc || !*argv[i + 1] || std::wstring_view(argv[i + 1]).starts_with(L"--")) {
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
        } else if (arg == L"--test-net") {
            options.test_net = true;
        } else if (arg == L"--proxy") {
            if (auto value = read_value(L"--proxy", i, argc, argv, options.errors)) options.proxy = *value;
        } else if (arg == L"--processes") {
            if (auto value = read_value(L"--processes", i, argc, argv, options.errors)) options.processes = *value;
        } else if (arg.starts_with(L"--processes=")) {
            options.processes = arg.substr(std::wstring_view(L"--processes=").size());
        } else if (arg == L"--proxy-port") {
            if (auto value = read_value(L"--proxy-port", i, argc, argv, options.errors)) {
                if (!parse_port(*value, options.proxy_port)) {
                    options.errors.push_back(L"Invalid --proxy-port value.");
                }
            }
        } else if (arg == L"--log") {
            if (auto value = read_value(L"--log", i, argc, argv, options.errors)) options.log_path = *value;
        } else if (arg == L"--windivert-dir") {
            if (auto value = read_value(L"--windivert-dir", i, argc, argv, options.errors)) options.windivert_dir = *value;
        } else if (arg == L"--stop-event") {
            if (auto value = read_value(L"--stop-event", i, argc, argv, options.errors)) options.stop_event_name = *value;
        } else if (arg == L"--ready-event") {
            if (auto value = read_value(L"--ready-event", i, argc, argv, options.errors)) options.ready_event_name = *value;
        } else {
            options.errors.push_back(L"Unknown option: " + arg);
        }
    }
    return options;
}

void print_help() {
    fwprintf(stdout, LR"(PinProxy.WinDivert.exe

Usage:
  PinProxy.WinDivert.exe --proxy <endpoint> --processes <exe1;exe2> [options]

Options:
  --proxy <endpoint>       Upstream SOCKS5/HTTP proxy.
  --processes <list>       Semicolon-separated process names to proxy.
  --proxy-port <port>      Local TCP reflection port. Default: 34010
  --log <path>             Log file path.
  --windivert-dir <dir>    Directory containing WinDivert.dll and WinDivert64.sys.
  --stop-event <name>      Named event signaled by the tray for graceful shutdown.
  --ready-event <name>     Named event signaled after the listener and driver open.
  --test-net               Test only. Restrict interception to destination 203.0.113.7.
  --dry-run                Print configuration without opening WinDivert.
  -h, --help               Show help.

Scope:
  TCP IPv4 only.
)");
}

} // namespace

int wmain(int argc, wchar_t** argv) try {
    // Keep non-ASCII process names readable in redirected CLI output.
    for (FILE* stream : {stdout, stderr}) {
        const int fd = _fileno(stream);
        if (fd >= 0) {
            _setmode(fd, _O_U8TEXT);
        }
    }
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
    if (conflicts_with_listener(proxy, options.proxy_port)) {
        fwprintf(stderr, L"error: Local upstream and reflection ports must be different.\n");
        return 2;
    }
    if (!options.stop_event_name.empty() && options.stop_event_name == options.ready_event_name) {
        fwprintf(stderr, L"error: Stop and ready events must be different.\n");
        return 2;
    }

    std::set<std::wstring> process_list;
    std::wstring process_error;
    if (!parse_process_selection(options.processes, process_list, process_error)) {
        fwprintf(stderr, L"error: %ls\n", process_error.c_str());
        return 2;
    }
    if (process_list.empty()) {
        fwprintf(stderr, L"error: At least one process name must be selected.\n");
        return 2;
    }

    Settings settings;
    settings.proxy = proxy;
    for (const auto& name : process_list) {
        settings.selected_processes.insert(to_lower(name));
    }
    settings.reflection_port = options.proxy_port;
    if (!options.log_path.empty()) {
        settings.log_path = std::filesystem::absolute(options.log_path);
    }
    settings.windivert_dir = options.windivert_dir.empty() ? module_directory() : std::filesystem::absolute(options.windivert_dir);
    settings.stop_event_name = options.stop_event_name;
    settings.ready_event_name = options.ready_event_name;
    settings.test_net = options.test_net;
    settings.dry_run = options.dry_run;

    Log log(settings.log_path);
    if (settings.dry_run) {
        std::wstring error;
        if (!options.windivert_dir.empty() && !WinDivertApi::check_files(settings.windivert_dir, error)) {
            fwprintf(stderr, L"error: %ls\n", error.c_str());
            return 10;
        }
        fwprintf(stdout, L"PinProxy native WinDivert backend plan\n");
        fwprintf(stdout, L"Filter: %ls\n", widen_utf8(capture_filter(settings)).c_str());
        fwprintf(stdout, L"Proxy: %ls\n", proxy_to_string(settings.proxy).c_str());
        fwprintf(stdout, L"Local reflection port: %u\n", settings.reflection_port);
        fwprintf(stdout, L"Processes: %ls\n", join_process_names(process_list).c_str());
        fwprintf(stdout, L"WinDivert dir: %ls\n", settings.windivert_dir.wstring().c_str());
        fwprintf(stdout, L"Stop event: %ls\n", settings.stop_event_name.empty() ? L"(none)" : settings.stop_event_name.c_str());
        fwprintf(stdout, L"Ready event: %ls\n", settings.ready_event_name.empty() ? L"(none)" : settings.ready_event_name.c_str());
        return 0;
    }

    if (!is_administrator()) {
        log.error(L"PinProxy requires Administrator privileges.");
        return 5;
    }
    log.info(L"starting PinProxy native WinDivert backend");
    log.info(L"proxy=" + proxy_to_string(settings.proxy));
    log.info(L"reflectionPort=" + std::to_wstring(settings.reflection_port));
    log.info(L"processes=" + join_process_names(process_list));
    log.info(L"directProcesses=" + join_process_names(direct_processes()));
    log.info(L"windivertDir=" + settings.windivert_dir.wstring());
    log.info(L"stopEvent=" + (settings.stop_event_name.empty() ? L"(none)" : settings.stop_event_name));

    HANDLE stop_event = nullptr;
    if (!settings.stop_event_name.empty()) {
        stop_event = OpenEventW(SYNCHRONIZE, FALSE, settings.stop_event_name.c_str());
        if (!stop_event) {
            log.error(L"failed to open stop event " + settings.stop_event_name + L": " + format_win32_error(GetLastError()));
            return 12;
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
} catch (const std::exception& ex) {
    fwprintf(stderr, L"PinProxy backend failure: %hs\n", ex.what());
    return 13;
}
