#pragma once

#include "flow.hpp"

namespace pinproxy {

inline std::wstring tuple_text(const FlowTuple& tuple) {
    return ipv4_text(tuple.source_address) + L":" + std::to_wstring(tuple.source_port) +
        L"->" + ipv4_text(tuple.destination_address) + L":" + std::to_wstring(tuple.destination_port);
}

inline std::wstring target_text(uint32_t address, uint16_t port) {
    return ipv4_text(address) + L":" + std::to_wstring(port);
}

template<class Connection>
bool connect_socks5(Connection& upstream, const FlowMapping& mapping, Log& log) {
    auto target = target_text(mapping.original.destination_address, mapping.original.destination_port);
    log.info(L"SOCKS5 handshake start target=" + target + L" flow=" + tuple_text(mapping.original));

    uint8_t hello[]{0x05, 0x01, 0x00};
    if (!upstream.write(hello, sizeof(hello))) {
        log.warn(L"SOCKS5 proxy hello send failed target=" + target + L": " + format_win32_error(WSAGetLastError()));
        return false;
    }
    uint8_t response[2]{};
    if (!upstream.read(response, 2) || response[0] != 0x05 || response[1] != 0x00) {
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

    if (!upstream.write(request, sizeof(request))) {
        log.warn(L"SOCKS5 proxy request send failed target=" + target + L": " + format_win32_error(WSAGetLastError()));
        return false;
    }

    uint8_t header[4]{};
    if (!upstream.read(header, 4) || header[0] != 0x05 || header[1] != 0x00 || header[2] != 0x00) {
        log.warn(L"SOCKS5 proxy connect failed target=" + target + L"; code=" + std::to_wstring(header[1]));
        return false;
    }

    int address_length = header[3] == 0x01 ? 4 : (header[3] == 0x04 ? 16 : -1);
    if (header[3] == 0x03) {
        uint8_t length = 0;
        if (!upstream.read(&length, 1)) {
            log.warn(L"SOCKS5 proxy closed while reading domain reply length target=" + target);
            return false;
        }
        address_length = length;
    }
    if (address_length <= 0) {
        log.warn(L"SOCKS5 proxy returned invalid address type target=" + target +
            L"; addressType=" + std::to_wstring(header[3]));
        return false;
    }
    std::vector<uint8_t> ignored(address_length + 2);
    if (!upstream.read(ignored.data(), static_cast<int>(ignored.size()))) {
        log.warn(L"SOCKS5 proxy closed while reading connect reply target=" + target);
        return false;
    }
    log.info(L"SOCKS5 CONNECT accepted target=" + target + L" flow=" + tuple_text(mapping.original));
    return true;
}

template<class Connection>
bool connect_http(Connection& upstream, const FlowMapping& mapping, Log& log) {
    auto host = ipv4_text(mapping.original.destination_address);
    auto target = target_text(mapping.original.destination_address, mapping.original.destination_port);
    log.info(L"HTTP CONNECT start target=" + target + L" flow=" + tuple_text(mapping.original));
    auto request_w = L"CONNECT " + host + L":" + std::to_wstring(mapping.original.destination_port) +
        L" HTTP/1.1\r\nHost: " + host + L":" + std::to_wstring(mapping.original.destination_port) +
        L"\r\nProxy-Connection: keep-alive\r\n\r\n";
    auto request = narrow_utf8(request_w);
    if (!upstream.write(reinterpret_cast<const uint8_t*>(request.data()), static_cast<int>(request.size()))) {
        log.warn(L"HTTP CONNECT request send failed target=" + target + L": " + format_win32_error(WSAGetLastError()));
        return false;
    }

    std::string header;
    char ch = 0;
    while (header.size() < 8192) {
        if (!upstream.read(reinterpret_cast<uint8_t*>(&ch), 1)) {
            log.warn(L"HTTP proxy closed during CONNECT response target=" + target);
            return false;
        }
        header.push_back(ch);
        if (header.size() >= 4 && header.ends_with("\r\n\r\n")) {
            if (header.size() < 16 ||
                (!header.starts_with("HTTP/1.1 2") && !header.starts_with("HTTP/1.0 2")) ||
                header[10] < '0' || header[10] > '9' || header[11] < '0' || header[11] > '9' ||
                (header[12] != ' ' && header[12] != '\r')) {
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

} // namespace pinproxy
