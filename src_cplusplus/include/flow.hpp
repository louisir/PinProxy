#pragma once

#include "common.hpp"
#include <stop_token>

namespace pinproxy {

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

struct PacketInterface {
    uint32_t index = 0;
    uint32_t sub_index = 0;
};

struct Ipv4TcpPacket {
    uint8_t* data = nullptr;
    uint32_t length = 0;
    uint32_t tcp_offset = 0;
    PacketInterface network{};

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

        auto tcp_length = static_cast<uint32_t>(data[header_length + 12] >> 4) * 4;
        if (tcp_length < 20 || header_length + tcp_length > total_length) {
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
    uint32_t sequence() const { return read_be32(data + tcp_offset + 4); }
    bool syn() const { return (data[tcp_offset + 13] & 0x02) != 0; }
    bool ack() const { return (data[tcp_offset + 13] & 0x10) != 0; }
    FlowTuple tuple() const { return {source_address(), source_port(), destination_address(), destination_port()}; }
};

struct Settings {
    ProxyEndpoint proxy;
    std::set<std::wstring> selected_processes;
    uint16_t reflection_port = 34010;
    std::filesystem::path log_path;
    std::filesystem::path windivert_dir;
    std::wstring stop_event_name;
    std::wstring ready_event_name;
    bool test_net = false;
    bool dry_run = false;
};

inline std::string capture_filter(const Settings& settings) {
    // WinDivert sees both sides of a local exchange as outbound. Capture
    // only our listener's replies, leaving other loopback traffic alone.
    std::string remote = settings.test_net ? "(!loopback and ip.DstAddr == 203.0.113.7)" : "!loopback";
    return "outbound and ip and tcp and (" + remote +
        " or (loopback and ip.SrcAddr == 127.0.0.1 and ip.DstAddr >= 127.0.0.2 and ip.DstAddr <= 127.0.0.254 and tcp.SrcPort == " +
        std::to_string(settings.reflection_port) + "))";
}

inline bool should_bypass_destination(const Settings& settings, uint32_t address, uint16_t port) {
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

struct FlowMapping {
    FlowTuple original;
    FlowTuple reply;
    ProcessOwner owner;
    uint32_t initial_sequence;
    PacketInterface network{};
    std::stop_source lifetime{};
};

enum class Route { direct, reflected, drop };

class FlowMap {
    using Clock = std::chrono::steady_clock;
    struct Entry {
        std::shared_ptr<FlowMapping> mapping;
        Clock::time_point last_activity;
        bool claimed = false;
    };
    struct Retired {
        std::weak_ptr<const FlowMapping> mapping;
        Clock::time_point last_activity;
    };

    std::mutex mutex_;
    std::unordered_map<FlowTuple, Entry, FlowTupleHash> by_original_;
    std::unordered_map<FlowTuple, FlowTuple, FlowTupleHash> by_reply_;
    std::unordered_map<FlowTuple, Retired, FlowTupleHash> retired_;
    // Allocate distinct loopback peers in order. Repeated client port reuse must
    // not cause a linear scan through minutes of recently closed connections.
    static constexpr uint32_t ports_per_peer = 65535;
    static constexpr uint32_t peer_count = 253;
    uint32_t next_peer_ = (GetCurrentProcessId() % peer_count) * ports_per_peer;

    std::optional<FlowTuple> allocate_reply(uint16_t listener) {
        const auto start = next_peer_;
        do {
            const auto id = next_peer_;
            next_peer_ = (id + 1) % (ports_per_peer * peer_count);
            FlowTuple reply{INADDR_LOOPBACK, listener, INADDR_LOOPBACK + 1 + id / ports_per_peer,
                static_cast<uint16_t>(1 + id % ports_per_peer)};
            if (!retired_.contains(reply) && !by_reply_.contains(reply)) {
                return reply;
            }
        } while (next_peer_ != start);
        return {};
    }

public:
    // The accepted socket and packets from the listener have the same local/peer tuple.
    // Only one relay may claim an entry, and it holds the mapping alive even when idle.
    std::shared_ptr<const FlowMapping> claim(const FlowTuple& reply) {
        std::lock_guard lock(mutex_);
        auto it = by_reply_.find(reply);
        if (it == by_reply_.end()) {
            return {};
        }
        auto& entry = by_original_.at(it->second);
        if (entry.claimed) {
            return {};
        }
        entry.claimed = true;
        return entry.mapping;
    }

    void sweep(std::chrono::minutes max_idle, Clock::time_point now = Clock::now()) {
        std::lock_guard lock(mutex_);
        std::erase_if(retired_, [&](const auto& item) {
            return item.second.mapping.expired() && item.second.last_activity < now - max_idle;
        });
        for (auto it = by_original_.begin(); it != by_original_.end();) {
            const auto& entry = it->second;
            if (entry.last_activity < now - max_idle && entry.mapping.use_count() == 1) {
                by_reply_.erase(entry.mapping->reply);
                it = by_original_.erase(it);
            } else {
                ++it;
            }
        }
    }

    template<class ResolveOwner>
    Route route(Ipv4TcpPacket& packet, const Settings& settings, ResolveOwner resolve_owner) {
        const auto tuple = packet.tuple();
        if (!tuple.source_port || !tuple.destination_port) {
            return Route::direct;
        }
        if (tuple.source_address == INADDR_LOOPBACK && tuple.source_port == settings.reflection_port) {
            std::lock_guard lock(mutex_);
            auto it = by_reply_.find(tuple);
            if (it == by_reply_.end()) {
                auto retired = retired_.find(tuple);
                if (retired == retired_.end()) {
                    return Route::direct;
                }
                retired->second.last_activity = Clock::now();
                return Route::drop;
            }
            auto& entry = by_original_.at(it->second);
            entry.last_activity = Clock::now();
            const auto& original = entry.mapping->original;
            packet.network = entry.mapping->network;
            packet.source_address(original.destination_address);
            packet.source_port(original.destination_port);
            packet.destination_address(original.source_address);
            packet.destination_port(original.source_port);
            return Route::reflected;
        }

        const bool opening = packet.syn() && !packet.ack();
        std::optional<ProcessOwner> owner;
        if (opening) {
            if (should_bypass_destination(settings, tuple.destination_address, tuple.destination_port)) {
                return Route::direct;
            }
            // Always resolve a fresh SYN. The OS may have reassigned this tuple to a different process.
            owner = resolve_owner(tuple);
        }

        std::lock_guard lock(mutex_);
        auto it = by_original_.find(tuple);
        if (opening) {
            const bool selected = owner && owner->pid > 4 && owner->pid != GetCurrentProcessId() &&
                settings.selected_processes.contains(to_lower(owner->name)) && !is_direct_process(owner->name);
            if (it != by_original_.end() && (!selected || it->second.mapping->owner.pid != owner->pid ||
                    it->second.mapping->initial_sequence != packet.sequence())) {
                // Late packets can outlive the original TCP tuple. Reserve the old
                // reflected port until the relay is gone and the tuple is quiet.
                const auto& old = it->second.mapping;
                old->lifetime.request_stop();
                retired_.emplace(old->reply, Retired{old, Clock::now()});
                by_reply_.erase(old->reply);
                by_original_.erase(it);
                it = by_original_.end();
            }
            if (!selected) {
                return Route::direct;
            }

            if (it == by_original_.end()) {
                auto reply = allocate_reply(settings.reflection_port);
                if (!reply) return Route::drop;
                auto mapping = std::make_shared<FlowMapping>(tuple, *reply, *owner, packet.sequence(), packet.network);
                it = by_original_.emplace(tuple, Entry{mapping, Clock::now()}).first;
                by_reply_.emplace(*reply, tuple);
            }
        }
        if (it == by_original_.end()) {
            return Route::direct;
        }

        it->second.last_activity = Clock::now();
        const auto& reply = it->second.mapping->reply;
        packet.source_address(reply.destination_address);
        packet.source_port(reply.destination_port);
        packet.destination_address(reply.source_address);
        packet.destination_port(reply.source_port);
        return Route::reflected;
    }
};

} // namespace pinproxy
