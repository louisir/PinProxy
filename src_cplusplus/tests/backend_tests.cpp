#include "upstream.hpp"

#include <array>
#include <stdexcept>

namespace {
using namespace pinproxy;

int checks = 0;
void check(bool pass, const char* description) {
    if (!pass) {
        throw std::runtime_error(description);
    }
    ++checks;
}

constexpr FlowTuple first{0xc0a80105, 51000, 0xcb007109, 443};

struct Packet {
    std::array<uint8_t, 40> bytes{};
    Ipv4TcpPacket packet{bytes.data(), 40, 20};

    explicit Packet(FlowTuple tuple, uint8_t flags = 0x02, uint32_t sequence = 1) {
        bytes[0] = 0x45;
        bytes[9] = 6;
        write_be16(bytes.data() + 2, 40);
        packet.source_address(tuple.source_address);
        packet.source_port(tuple.source_port);
        packet.destination_address(tuple.destination_address);
        packet.destination_port(tuple.destination_port);
        write_be32(bytes.data() + 24, sequence);
        bytes[32] = 0x50;
        bytes[33] = flags;
    }

    auto parse() { return Ipv4TcpPacket::parse(bytes.data(), static_cast<uint32_t>(bytes.size())); }

    FlowTuple reverse() const {
        auto t = packet.tuple();
        return {t.destination_address, t.destination_port, t.source_address, t.source_port};
    }
};

void packet_validation() {
    Settings settings;
    check(capture_filter(settings).starts_with("outbound and ip and tcp and (!loopback or (loopback and "),
        "normal filter includes non-loopback flows and listener replies");
    settings.test_net = true;
    settings.reflection_port = 32123;
    check(capture_filter(settings) ==
        "outbound and ip and tcp and ((!loopback and ip.DstAddr == 203.0.113.7) or "
        "(loopback and ip.SrcAddr == 127.0.0.1 and ip.DstAddr >= 127.0.0.2 and ip.DstAddr <= 127.0.0.254 and tcp.SrcPort == 32123))",
        "test filter restricted to one destination and local listener replies");
    Packet p(first);
    check(p.parse() && p.parse()->tuple() == first, "IPv4 TCP parse");
    p.bytes[32] = 0x40;
    check(!p.parse(), "short TCP header");
    p.bytes[32] = 0x60;
    check(!p.parse(), "TCP options truncated");
    p.bytes[32] = 0x50;
    p.bytes[6] = 0x20;
    check(!p.parse(), "fragment");
    p.bytes[6] = 0;
    p.bytes[9] = 17;
    check(!p.parse(), "UDP is out of scope");
}

void process_routing() {
    FlowMap map;
    Settings settings;
    settings.selected_processes = {L"first.exe", L"other tool.exe", L"pinproxy.exe"};
    settings.proxy.host = L"203.0.113.7";
    const ProcessOwner a{GetCurrentProcessId() + 1, L"First.EXE"};
    const ProcessOwner b{GetCurrentProcessId() + 2, L"Other Tool.exe"};
    const ProcessOwner c{GetCurrentProcessId() + 3, L"Unselected.exe"};
    int lookups = 0;
    auto route = [&](Packet& p, std::optional<ProcessOwner> owner = {}) {
        return map.route(p.packet, settings, [&](const FlowTuple&) { ++lookups; return owner; });
    };

    for (auto bypass : {0x00000001u, 0x7f000001u, 0x0a010203u, 0xac100001u, 0xc0a80101u, 0xa9fe0001u, 0xe1000001u}) {
        Packet p({first.source_address, first.source_port, bypass, 80});
        check(route(p, a) == Route::direct, "local and multicast remain direct");
    }
    Packet proxy({first.source_address, first.source_port, 0xcb007107, settings.proxy.port});
    check(route(proxy, a) == Route::direct, "upstream remains direct");
    Packet established(first, 0x10);
    check(route(established, a) == Route::direct && lookups == 0, "pre-existing traffic untouched");
    Packet direct(first);
    check(route(direct, c) == Route::direct && direct.packet.tuple() == first, "unselected stays direct");
    check(route(direct) == Route::direct, "unresolved owner stays direct");
    check(route(direct, ProcessOwner{a.pid, L"First.exe.exe"}) == Route::direct, "exact basename required");
    check(route(direct, ProcessOwner{a.pid, L"PinProxy.exe"}) == Route::direct, "tray always excluded");
    check(route(direct, ProcessOwner{GetCurrentProcessId(), a.name}) == Route::direct, "backend PID always excluded");
    check(route(direct, ProcessOwner{4, a.name}) == Route::direct, "system PID always excluded");

    Packet one(first);
    one.packet.network = {42, 7};
    check(route(one, a) == Route::reflected && one.packet.destination_port() == settings.reflection_port,
        "first selected process reflected");
    const auto one_reply = one.reverse();
    check(one_reply.source_address == INADDR_LOOPBACK && one_reply.destination_address >= INADDR_LOOPBACK + 1 &&
        one_reply.destination_address <= INADDR_LOOPBACK + 253,
        "reflection stays on loopback");
    Packet answer(one_reply, 0x12);
    check(route(answer) == Route::reflected && answer.reverse() == first &&
        answer.packet.network.index == 42 && answer.packet.network.sub_index == 7,
        "reply uses the original interface");
    Packet retransmit(first);
    check(route(retransmit, a) == Route::reflected && retransmit.reverse() == one_reply, "SYN retransmit");
    FlowTuple second = first;
    second.destination_port = 80;
    Packet two(second);
    check(route(two, b) == Route::reflected, "second selected process reflected");
    const auto two_reply = two.reverse();
    check(one_reply.destination_port != two_reply.destination_port, "reflected source ports never collide");

    auto active = map.claim(one_reply);
    check(active && active->owner.pid == a.pid && active->original == first, "first accepted connection");
    check(!map.claim(one_reply), "connection cannot be claimed twice");
    auto pending = map.claim(two_reply);
    check(pending && pending->owner.pid == b.pid && pending->original == second, "second accepted connection");
    pending.reset();

    const int before = lookups;
    Packet response(two_reply, 0x12);
    check(route(response) == Route::reflected && response.reverse() == second, "reverse NAT restores original ports");
    Packet data(second, 0x18);
    check(route(data) == Route::reflected && data.reverse() == two_reply && before == lookups,
        "continuation packets use existing mapping");
    Packet unknown({first.source_address + 1, settings.reflection_port, first.destination_address, first.source_port}, 0x10);
    check(route(unknown) == Route::direct, "unknown local address cannot claim mapping");

    auto future = std::chrono::steady_clock::now() + std::chrono::hours(2);
    map.sweep(std::chrono::minutes(10), future);
    Packet still_active(first, 0x10);
    check(route(still_active) == Route::reflected, "active relay survives idle sweep");
    Packet expired(second, 0x10);
    check(route(expired) == Route::direct, "inactive relay swept");
    Packet stale_reply(two_reply, 0x10);
    check(route(stale_reply) == Route::direct, "expired reverse entry removed");

    Packet replacement(first, 0x02, 12345);
    check(route(replacement, b) == Route::reflected && replacement.reverse() != one_reply,
        "reused tuple assigned a fresh reflected port");
    check(active->lifetime.stop_requested(), "retired connection cancels its worker");
    Packet reused(first);
    check(route(reused, c) == Route::direct, "reused tuple checked against current owner");
    Packet following(first, 0x10);
    check(route(following) == Route::direct, "unselected process cannot inherit stale mapping");
    check(!map.claim(replacement.reverse()), "stale accepted peer removed");
    Packet selected_again(first);
    check(route(selected_again, a) == Route::reflected && selected_again.reverse() != one_reply &&
        selected_again.reverse() != replacement.reverse(), "retired reflection ports cannot be reassigned");
    Packet delayed(one_reply, 0x10);
    check(route(delayed) == Route::drop, "late packet cannot enter a new connection");
    map.sweep(std::chrono::minutes(10), future);
    check(route(delayed) == Route::drop, "retired port held as long as its relay exists");
    active.reset();
    map.sweep(std::chrono::minutes(10), future);
    check(route(delayed) == Route::direct, "retired port released after inactivity");

    FlowTuple same_port = first;
    same_port.destination_port = settings.reflection_port;
    Packet remote(same_port);
    check(route(remote, a) == Route::reflected, "remote port equal to local listener remains eligible");
}

void many_flows() {
    FlowMap map;
    Settings settings;
    settings.selected_processes = {L"one.exe", L"two.exe"};
    std::set<std::pair<uint32_t, uint16_t>> reflected;
    for (uint32_t i = 0; i != 65536; ++i) {
        FlowTuple t{first.source_address, 65530, first.destination_address + i / 60000,
            static_cast<uint16_t>(1000 + i % 60000)};
        ProcessOwner owner{GetCurrentProcessId() + 1 + (i % 2), i % 2 ? L"one.exe" : L"two.exe"};
        Packet client(t);
        auto resolve = [&](auto) { return std::optional{owner}; };
        check(map.route(client.packet, settings, resolve) == Route::reflected, "concurrent forward mapping");
        auto reply = client.reverse();
        check(reply.destination_port && reflected.emplace(reply.destination_address, reply.destination_port).second,
            "peer remains unique when a single IP runs out of ports");
        auto mapping = map.claim(reply);
        check(mapping && mapping->owner.pid == owner.pid && mapping->original == t, "correct mapping owner");
        Packet response(reply, 0x12);
        check(map.route(response.packet, settings, resolve) == Route::reflected && response.reverse() == t,
            "concurrent response reaches original tuple");
    }
}

struct SimulatedProxy {
    std::vector<uint8_t> response;
    std::vector<uint8_t> request;
    size_t offset = 0;

    bool read(uint8_t* p, int size) {
        if (offset + size > response.size()) {
            return false;
        }
        std::copy_n(response.data() + offset, size, p);
        offset += size;
        return true;
    }
    bool write(const uint8_t* p, int size) {
        request.insert(request.end(), p, p + size);
        return true;
    }
};

void proxy_protocols() {
    Log log;
    FlowMapping mapping{first};
    SimulatedProxy socks{{5, 0, 5, 0, 0, 3, 1, 'x', 0, 80, 42}};
    check(connect_socks5(socks, mapping, log) && socks.offset == 10, "SOCKS domain reply keeps payload");
    check(socks.request == std::vector<uint8_t>{5, 1, 0, 5, 1, 0, 1, 203, 0, 113, 9, 1, 187},
        "SOCKS CONNECT exact destination");
    SimulatedProxy denied{{5, 255}};
    check(!connect_socks5(denied, mapping, log), "SOCKS auth rejected");
    SimulatedProxy truncated{{5, 0, 5, 0, 0, 1, 0}};
    check(!connect_socks5(truncated, mapping, log), "SOCKS truncated address");
    SimulatedProxy zero_length{{5, 0, 5, 0, 0, 3, 0, 0, 80}};
    check(!connect_socks5(zero_length, mapping, log), "SOCKS empty domain rejected");
    SimulatedProxy bad_reserved{{5, 0, 5, 0, 1, 1, 127, 0, 0, 1, 0, 80}};
    check(!connect_socks5(bad_reserved, mapping, log), "SOCKS reserved field rejected");
    std::string ok = "HTTP/1.1 200 Connection established\r\n\r\ndata";
    SimulatedProxy http{{ok.begin(), ok.end()}};
    check(connect_http(http, mapping, log) && http.offset == ok.size() - 4, "HTTP CONNECT keeps payload");
    check(std::string(http.request.begin(), http.request.end()).starts_with(
        "CONNECT 203.0.113.9:443 HTTP/1.1\r\nHost: 203.0.113.9:443\r\n"), "HTTP CONNECT exact destination");
    for (std::string status : {"407", "2xx", "2000"}) {
        std::string bad = "HTTP/1.1 " + status + " Error\r\n\r\n";
        SimulatedProxy rejected{{bad.begin(), bad.end()}};
        check(!connect_http(rejected, mapping, log), "HTTP malformed or denied status");
    }
}
} // namespace

int main() {
    try {
        pinproxy::WinsockRuntime winsock;
        packet_validation();
        process_routing();
        many_flows();
        proxy_protocols();
        std::printf("PinProxy backend: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAILED: %s\n", error.what());
        return 1;
    }
}
