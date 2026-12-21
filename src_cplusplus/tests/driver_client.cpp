#include "common.hpp"

// The Windows integration test places a lower-priority guard at this TEST-NET
// address to observe the direct control connection without sending it off-host.
int wmain(int argc, wchar_t** argv) {
    uint16_t port{};
    if (argc != 2 || !pinproxy::parse_port(argv[1], port)) return 2;
    pinproxy::WinsockRuntime runtime;
    auto fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return 3;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0xcb007107);
    address.sin_port = htons(port);
    if (connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address))) return 4;

    std::string request = "request-" + std::to_string(port) + std::string(65537, 'q');
    int sent = 0;
    while (sent < static_cast<int>(request.size())) {
        int n = send(fd, request.data() + sent, static_cast<int>(request.size()) - sent, 0);
        if (n <= 0) return 5;
        sent += n;
    }
    if (shutdown(fd, SD_SEND)) return 6;
    std::string response;
    char buffer[16384];
    for (;;) {
        int n = recv(fd, buffer, sizeof(buffer), 0);
        if (n < 0) return 7;
        if (n == 0) break;
        response.append(buffer, n);
        if (response.size() > 100000) return 8;
    }
    closesocket(fd);
    return response == "response-" + std::to_string(port) + std::string(98305, 'r') ? 0 : 9;
}
