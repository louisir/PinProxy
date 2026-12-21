#pragma once

#include "flow.hpp"
#include <stop_token>

namespace pinproxy {

std::optional<ProcessOwner> find_owner(const FlowTuple& tuple, Log& log);

struct ProxyHandshake {
    SOCKET socket;
    std::stop_token stop{};
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);

    bool write(const uint8_t* data, int length);
    bool read(uint8_t* data, int length);
};

struct RelayResult {
    uint64_t client_to_proxy = 0;
    uint64_t proxy_to_client = 0;
    std::wstring reason;
};

RelayResult relay_bidirectional(SOCKET client, SOCKET upstream, std::stop_token stop);

} // namespace pinproxy
