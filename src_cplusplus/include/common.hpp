#pragma once

#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>
#include <shlobj.h>

namespace pinproxy {

struct ProxyEndpoint {
    std::wstring scheme = L"socks5";
    std::wstring host = L"127.0.0.1";
    uint16_t port = 10808;
};

struct TrayConfig {
    std::wstring proxy = L"socks5://127.0.0.1:10808";
    bool auto_start_backend = false;
    uint16_t reflection_port = 34010;
    std::set<std::wstring> selected_processes;
};

struct RunningProcess {
    std::wstring name;
    uint32_t count = 0;
};

struct ProcessOwner {
    DWORD pid = 0;
    std::wstring name;
};

std::wstring to_lower(std::wstring value);
std::wstring trim(std::wstring value);
std::wstring normalize_process_name(std::wstring value);
std::vector<std::wstring> split_process_names(const std::wstring& value);
std::wstring join_process_names(const std::set<std::wstring>& names);
std::set<std::wstring> direct_processes();
bool is_direct_process(const std::wstring& name);
bool parse_process_selection(const std::wstring& value, std::set<std::wstring>& names, std::wstring& error);
std::vector<RunningProcess> enumerate_running_processes();

std::filesystem::path app_data_dir();
std::filesystem::path native_config_path();
std::filesystem::path native_backend_log_path();

TrayConfig load_tray_config(const std::filesystem::path& path = native_config_path(), std::wstring* warning = nullptr);
bool save_tray_config(const TrayConfig& config, const std::filesystem::path& path = native_config_path(),
    bool backup_original = false);

bool parse_port(const std::wstring& value, uint16_t& port);
bool parse_proxy_endpoint(const std::wstring& text, ProxyEndpoint& endpoint, std::wstring& error);
bool conflicts_with_listener(const ProxyEndpoint& endpoint, uint16_t port);
std::wstring proxy_to_string(const ProxyEndpoint& endpoint);

bool is_administrator();
std::filesystem::path module_directory();
std::filesystem::path absolute_path_from(const std::filesystem::path& base, const std::wstring& maybe_relative);

std::wstring format_win32_error(DWORD error);
std::string narrow_utf8(const std::wstring& text);
std::wstring widen_utf8(const std::string& text);

uint16_t read_be16(const uint8_t* data);
uint32_t read_be32(const uint8_t* data);
void write_be16(uint8_t* data, uint16_t value);
void write_be32(uint8_t* data, uint32_t value);
std::wstring ipv4_text(uint32_t address_be);
bool parse_ipv4(const std::wstring& text, uint32_t& address_be);

class Log {
public:
    explicit Log(std::filesystem::path path = {});
    void info(const std::wstring& message);
    void warn(const std::wstring& message);
    void error(const std::wstring& message);

private:
    void write(const wchar_t* level, const std::wstring& message);

    std::filesystem::path path_;
    std::mutex mutex_;
};

class WinsockRuntime {
public:
    WinsockRuntime();
    ~WinsockRuntime();
    WinsockRuntime(const WinsockRuntime&) = delete;
    WinsockRuntime& operator=(const WinsockRuntime&) = delete;
};

} // namespace pinproxy
