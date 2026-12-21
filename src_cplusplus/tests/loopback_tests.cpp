#include "transport.hpp"
#include "upstream.hpp"

#include <array>
#include <future>
#include <iostream>
#include <stdexcept>

using namespace pinproxy;

namespace {
void check(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
}

struct Socket {
    SOCKET fd;
    explicit Socket(SOCKET value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) : fd(value) {
        check(fd != INVALID_SOCKET, "loopback socket");
        int timeout = 5000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    }
    ~Socket() { closesocket(fd); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
};

sockaddr_in loopback(uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    return address;
}

void dial(SOCKET fd, sockaddr_in address) {
    check(connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "loopback connect");
}

sockaddr_in listen_local(SOCKET fd) {
    auto address = loopback(0);
    int len = sizeof(address);
    check(bind(fd, reinterpret_cast<sockaddr*>(&address), len) == 0 && listen(fd, 4) == 0, "loopback bind");
    check(getsockname(fd, reinterpret_cast<sockaddr*>(&address), &len) == 0, "local endpoint");
    return address;
}

struct Client {
    PROCESS_INFORMATION pi{};
    Client(const wchar_t* name, uint16_t port) {
        auto path = module_directory() / name;
        auto command = L"\"" + path.wstring() + L"\" --client " + std::to_wstring(port);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        check(CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &si, &pi), "start loopback client");
    }
    ~Client() {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
};

void test_process_owners() {
    Socket server;
    auto address = listen_local(server.fd);
    const auto port = ntohs(address.sin_port);
    Client a(L"PinProxy.Test.SelectedA.exe", port);
    Client b(L"PinProxy.Test.SelectedB.exe", port);
    Client c(L"PinProxy.Test.Unselected.exe", port);
    std::map<DWORD, std::wstring> expected{
        {a.pi.dwProcessId, L"pinproxy.test.selecteda.exe"},
        {b.pi.dwProcessId, L"pinproxy.test.selectedb.exe"},
        {c.pi.dwProcessId, L"pinproxy.test.unselected.exe"}};
    Settings settings;
    settings.selected_processes = {expected.at(a.pi.dwProcessId), expected.at(b.pi.dwProcessId)};
    Log log;
    FlowMap map;
    for (int i = 0; i < 3; ++i) {
        sockaddr_in peer{};
        int size = sizeof(peer);
        Socket connection(accept(server.fd, reinterpret_cast<sockaddr*>(&peer), &size));
        FlowTuple tuple{INADDR_LOOPBACK, ntohs(peer.sin_port), INADDR_LOOPBACK, port};
        auto owner = find_owner(tuple, log);
        check(owner && expected.contains(owner->pid) && expected.at(owner->pid) == to_lower(owner->name),
            "Windows TCP table must resolve the correct client PID and executable");
        expected.erase(owner->pid);

        // Real loopback is exempt. Replay the observed owner on a synthetic public SYN in memory.
        std::array<uint8_t, 40> buffer{};
        Ipv4TcpPacket syn{buffer.data(), 40, 20};
        syn.source_address(0xc0000201);
        syn.destination_address(0xcb007107);
        syn.source_port(tuple.source_port);
        syn.destination_port(443);
        buffer[33] = 0x02;
        auto decision = map.route(syn, settings, [&](auto) { return owner; });
        check(decision == (owner->pid == c.pi.dwProcessId ? Route::direct : Route::reflected),
            "only two selected executables should be reflected");
    }
    for (auto child : {&a, &b, &c}) {
        DWORD code{};
        check(WaitForSingleObject(child->pi.hProcess, 5000) == WAIT_OBJECT_0 &&
            GetExitCodeProcess(child->pi.hProcess, &code) && code == 0, "client exit");
    }
    std::cout << "Resolved three real Windows clients. In-memory SYN replay: two selected, one direct.\n";
}

void exchange(SOCKET source, SOCKET target, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
        int sent = send(source, data.data() + offset, static_cast<int>(data.size() - offset), 0);
        check(sent > 0, "send");
        offset += sent;
    }
    check(shutdown(source, SD_SEND) == 0, "half-close");
    std::string received;
    char buf[8192];
    for (;;) {
        int n = recv(target, buf, sizeof(buf), 0);
        check(n >= 0, "receive");
        if (n == 0) break;
        received.append(buf, n);
    }
    check(received == data, "relay payload");
}

void test_half_close() {
    Socket server, client, upstream;
    auto address = listen_local(server.fd);
    dial(client.fd, address);
    Socket left(accept(server.fd, nullptr, nullptr));
    dial(upstream.fd, address);
    Socket right(accept(server.fd, nullptr, nullptr));
    auto relay = std::async(std::launch::async, [&] { return relay_bidirectional(left.fd, right.fd, {}); });
    exchange(client.fd, upstream.fd, std::string(65537, 'A'));
    exchange(upstream.fd, client.fd, std::string(98305, 'B'));
    auto result = relay.get();
    check(result.client_to_proxy == 65537 && result.proxy_to_client == 98305 && result.reason == L"eof",
        "relay must preserve reverse data after request EOF");
    std::cout << "Loopback relay preserved 65537 request and 98305 response bytes across half-close.\n";
}

void test_handshake(bool socks) {
    Socket server, client;
    auto address = listen_local(server.fd);
    dial(client.fd, address);
    Socket proxy(accept(server.fd, nullptr, nullptr));
    FlowMapping mapping{{0xc0000201, 55000, 0xcb007107, 443}};
    Log log;
    auto responder = std::async(std::launch::async, [&] {
        ProxyHandshake peer{proxy.fd};
        if (socks) {
            std::array<uint8_t, 3> hello{};
            check(peer.read(hello.data(), 3) && hello == std::array<uint8_t, 3>{5, 1, 0}, "SOCKS greeting");
            uint8_t auth[]{5, 0};
            check(peer.write(auth, 2), "SOCKS authentication");
            std::array<uint8_t, 10> request{};
            check(peer.read(request.data(), 10) && request ==
                std::array<uint8_t, 10>{5, 1, 0, 1, 203, 0, 113, 7, 1, 187}, "SOCKS request");
            uint8_t response[]{5, 0, 0, 1, 127, 0, 0, 1, 0, 80, 0xac};
            return peer.write(response, sizeof(response));
        }
        std::string request;
        uint8_t ch;
        while (request.size() < 512 && !request.ends_with("\r\n\r\n")) {
            check(peer.read(&ch, 1), "HTTP request");
            request += static_cast<char>(ch);
        }
        check(request.starts_with("CONNECT 203.0.113.7:443 HTTP/1.1\r\nHost: 203.0.113.7:443\r\n"),
            "HTTP target");
        std::string response = "HTTP/1.1 200 OK\r\n\r\n\xac";
        return peer.write(reinterpret_cast<const uint8_t*>(response.data()), static_cast<int>(response.size()));
    });
    ProxyHandshake connection{client.fd};
    check(socks ? connect_socks5(connection, mapping, log) : connect_http(connection, mapping, log),
        "loopback proxy negotiation");
    check(responder.get(), "send proxy response");
    uint8_t byte{};
    check(connection.read(&byte, 1) && byte == 0xac, "first forwarded byte");
    auto start = std::chrono::steady_clock::now();
    connection.deadline = start + std::chrono::milliseconds(30);
    check(!connection.read(&byte, 1) && std::chrono::steady_clock::now() - start < std::chrono::seconds(1),
        "read deadline on stalled proxy");
    std::stop_source stop;
    ProxyHandshake blocked{client.fd, stop.get_token()};
    auto pending = std::async(std::launch::async, [&] { return blocked.read(&byte, 1); });
    check(pending.wait_for(std::chrono::milliseconds(30)) == std::future_status::timeout,
        "proxy handshake should be pending");
    stop.request_stop();
    check(pending.wait_for(std::chrono::seconds(1)) == std::future_status::ready && !pending.get(),
        "stop interrupts a stalled handshake before its deadline");
    check(!blocked.write(&byte, 1), "stopped handshake must not write another byte");
    std::cout << (socks ? "SOCKS5" : "HTTP CONNECT") << " handshake, payload and timeout passed.\n";
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        WinsockRuntime runtime;
        if (argc == 3 && std::wstring_view(argv[1]) == L"--client") {
            uint16_t port = 0;
            check(parse_port(argv[2], port), "port");
            Socket client;
            dial(client.fd, loopback(port));
            char byte;
            return recv(client.fd, &byte, 1, 0) == 0 ? 0 : 1;
        }
        test_process_owners();
        test_half_close();
        test_handshake(true);
        test_handshake(false);
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
    return 0;
}
