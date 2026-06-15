#include "common.hpp"

#include <commctrl.h>
#include <psapi.h>

namespace agr {
namespace {

constexpr wchar_t kAntigravityProcesses[] =
    L"Antigravity.exe;Antigravity IDE.exe;language_server.exe;language_server_windows.exe;language_server_windows_x64.exe;node.exe;agy.exe";

constexpr wchar_t kDirectProcesses[] =
    L"v2rayN.exe;wv2ray.exe;v2ray.exe;xray.exe;sing-box.exe;antigravity-redirector-tray.exe;antigravity-redirector-windivert.exe;antigravity-redirector-tray-native.exe;antigravity-redirector-windivert-native.exe";

std::wstring read_text_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }

    std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return widen_utf8(bytes);
}

void write_text_file(const std::filesystem::path& path, const std::wstring& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    auto bytes = narrow_utf8(text);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::map<std::wstring, std::wstring> parse_key_values(const std::wstring& text) {
    std::map<std::wstring, std::wstring> result;
    std::wistringstream input(text);
    std::wstring line;
    while (std::getline(input, line)) {
        line = trim(line);
        if (line.empty() || line[0] == L'#') {
            continue;
        }

        auto eq = line.find(L'=');
        if (eq == std::wstring::npos) {
            continue;
        }

        result[to_lower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1));
    }

    return result;
}

std::wstring basename_from_path(const std::wstring& path) {
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

} // namespace

std::wstring to_lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(towlower(ch));
    });
    return value;
}

std::wstring trim(std::wstring value) {
    auto first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) {
        return {};
    }
    auto last = value.find_last_not_of(L" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::wstring normalize_process_name(std::wstring value) {
    value = trim(value);
    if (value.empty()) {
        return {};
    }

    auto lower = to_lower(value);
    if (lower.size() < 4 || lower.substr(lower.size() - 4) != L".exe") {
        value += L".exe";
    }

    return value;
}

std::vector<std::wstring> split_process_names(const std::wstring& value) {
    std::vector<std::wstring> result;
    std::wistringstream input(value);
    std::wstring item;
    std::set<std::wstring> seen;
    while (std::getline(input, item, L';')) {
        auto normalized = normalize_process_name(item);
        if (normalized.empty()) {
            continue;
        }

        auto key = to_lower(normalized);
        if (seen.insert(key).second) {
            result.push_back(normalized);
        }
    }

    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return to_lower(a) < to_lower(b);
    });
    return result;
}

std::wstring join_process_names(const std::set<std::wstring>& names) {
    std::wstring result;
    for (const auto& name : names) {
        if (!result.empty()) {
            result += L";";
        }
        result += name;
    }
    return result;
}

std::set<std::wstring> default_antigravity_processes() {
    auto values = split_process_names(kAntigravityProcesses);
    return {values.begin(), values.end()};
}

std::set<std::wstring> direct_processes() {
    auto values = split_process_names(kDirectProcesses);
    return {values.begin(), values.end()};
}

std::vector<RunningProcess> enumerate_running_processes() {
    std::map<std::wstring, uint32_t> counts;
    auto excluded = direct_processes();
    std::set<std::wstring> excluded_lower;
    for (const auto& name : excluded) {
        excluded_lower.insert(to_lower(name));
    }

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return {};
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            auto name = normalize_process_name(entry.szExeFile);
            if (!name.empty() && !excluded_lower.contains(to_lower(name))) {
                counts[name]++;
            }
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);

    std::vector<RunningProcess> result;
    result.reserve(counts.size());
    for (const auto& [name, count] : counts) {
        result.push_back({name, count});
    }
    return result;
}

std::filesystem::path app_data_dir() {
    wchar_t* raw = nullptr;
    std::filesystem::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &raw)) && raw) {
        result = std::filesystem::path(raw) / L"AntigravityRedirector";
        CoTaskMemFree(raw);
        return result;
    }

    wchar_t buffer[MAX_PATH]{};
    GetEnvironmentVariableW(L"APPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    return std::filesystem::path(buffer) / L"AntigravityRedirector";
}

std::filesystem::path native_config_path() {
    return app_data_dir() / L"native-tray-config.ini";
}

std::filesystem::path native_backend_log_path() {
    return app_data_dir() / L"native-windivert-backend.log";
}

TrayConfig load_tray_config() {
    TrayConfig config;
    config.selected_processes = default_antigravity_processes();

    auto text = read_text_file(native_config_path());
    if (text.empty()) {
        save_tray_config(config);
        return config;
    }

    auto values = parse_key_values(text);
    auto legacy_config = !values.contains(L"configversion");
    if (values.contains(L"proxy")) {
        config.proxy = values[L"proxy"];
    }
    if (values.contains(L"autostartbackend")) {
        config.auto_start_backend = values[L"autostartbackend"] == L"1";
    }
    if (values.contains(L"reflectionport")) {
        auto port = std::wcstoul(values[L"reflectionport"].c_str(), nullptr, 10);
        if (port > 0 && port <= 65535) {
            config.reflection_port = static_cast<uint16_t>(port);
        }
    }
    if (values.contains(L"backendpath")) {
        config.backend_path = values[L"backendpath"];
    }
    if (values.contains(L"windivertdir")) {
        config.windivert_dir = values[L"windivertdir"];
    }
    if (values.contains(L"processes")) {
        auto names = split_process_names(values[L"processes"]);
        config.selected_processes = {names.begin(), names.end()};
    }

    if (legacy_config) {
        config.auto_start_backend = true;
        save_tray_config(config);
    }

    return config;
}

void save_tray_config(const TrayConfig& config) {
    std::wostringstream output;
    output << L"configVersion=2\n";
    output << L"proxy=" << config.proxy << L"\n";
    output << L"autoStartBackend=" << (config.auto_start_backend ? L"1" : L"0") << L"\n";
    output << L"reflectionPort=" << config.reflection_port << L"\n";
    output << L"backendPath=" << config.backend_path << L"\n";
    output << L"windivertDir=" << config.windivert_dir << L"\n";
    output << L"processes=" << join_process_names(config.selected_processes) << L"\n";
    write_text_file(native_config_path(), output.str());
}

bool parse_proxy_endpoint(const std::wstring& text, ProxyEndpoint& endpoint, std::wstring& error) {
    auto value = trim(text);
    if (value.empty()) {
        error = L"Proxy endpoint is empty.";
        return false;
    }

    auto marker = value.find(L"://");
    auto scheme = marker == std::wstring::npos ? L"socks5" : to_lower(value.substr(0, marker));
    auto rest = marker == std::wstring::npos ? value : value.substr(marker + 3);
    if (scheme == L"socks") {
        scheme = L"socks5";
    }
    if (scheme != L"socks5" && scheme != L"http") {
        error = L"Unsupported proxy scheme. Use socks5 or http.";
        return false;
    }

    auto colon = rest.rfind(L':');
    if (colon == std::wstring::npos || colon == 0 || colon + 1 >= rest.size()) {
        error = L"Proxy endpoint must include host and port.";
        return false;
    }

    auto port = std::wcstoul(rest.substr(colon + 1).c_str(), nullptr, 10);
    if (port == 0 || port > 65535) {
        error = L"Proxy endpoint port is invalid.";
        return false;
    }

    endpoint.scheme = scheme;
    endpoint.host = rest.substr(0, colon);
    if (endpoint.host.size() >= 2 && endpoint.host.front() == L'[' && endpoint.host.back() == L']') {
        endpoint.host = endpoint.host.substr(1, endpoint.host.size() - 2);
    }
    endpoint.port = static_cast<uint16_t>(port);
    return true;
}

std::wstring proxy_to_string(const ProxyEndpoint& endpoint) {
    return endpoint.scheme + L"://" + endpoint.host + L":" + std::to_wstring(endpoint.port);
}

bool is_administrator() {
    BOOL is_member = FALSE;
    SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
    PSID admin_group = nullptr;
    if (AllocateAndInitializeSid(&nt_authority, 2, SECURITY_BUILTIN_DOMAIN_RID,
            DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admin_group)) {
        CheckTokenMembership(nullptr, admin_group, &is_member);
        FreeSid(admin_group);
    }
    return is_member == TRUE;
}

std::filesystem::path module_directory() {
    std::wstring buffer(MAX_PATH, L'\0');
    DWORD copied = 0;
    while (true) {
        copied = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (copied == 0) {
            return std::filesystem::current_path();
        }
        if (copied < buffer.size() - 1) {
            buffer.resize(copied);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::filesystem::path absolute_path_from(const std::filesystem::path& base, const std::wstring& maybe_relative) {
    if (maybe_relative.empty()) {
        return {};
    }
    std::filesystem::path path(maybe_relative);
    if (path.is_absolute()) {
        return path;
    }
    return base / path;
}

std::wstring format_win32_error(DWORD error) {
    wchar_t* buffer = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring text = buffer ? trim(buffer) : L"";
    if (buffer) {
        LocalFree(buffer);
    }
    if (text.empty()) {
        text = L"Win32 error " + std::to_wstring(error);
    }
    return text;
}

std::string narrow_utf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring widen_utf8(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

uint16_t read_be16(const uint8_t* data) {
    return static_cast<uint16_t>((data[0] << 8) | data[1]);
}

uint32_t read_be32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24) |
        (static_cast<uint32_t>(data[1]) << 16) |
        (static_cast<uint32_t>(data[2]) << 8) |
        static_cast<uint32_t>(data[3]);
}

void write_be16(uint8_t* data, uint16_t value) {
    data[0] = static_cast<uint8_t>(value >> 8);
    data[1] = static_cast<uint8_t>(value);
}

void write_be32(uint8_t* data, uint32_t value) {
    data[0] = static_cast<uint8_t>(value >> 24);
    data[1] = static_cast<uint8_t>(value >> 16);
    data[2] = static_cast<uint8_t>(value >> 8);
    data[3] = static_cast<uint8_t>(value);
}

std::wstring ipv4_text(uint32_t address_be) {
    IN_ADDR addr{};
    addr.S_un.S_addr = htonl(address_be);
    wchar_t buffer[INET_ADDRSTRLEN]{};
    InetNtopW(AF_INET, &addr, buffer, static_cast<DWORD>(std::size(buffer)));
    return buffer;
}

bool parse_ipv4(const std::wstring& text, uint32_t& address_be) {
    IN_ADDR addr{};
    if (InetPtonW(AF_INET, text.c_str(), &addr) != 1) {
        return false;
    }
    address_be = ntohl(addr.S_un.S_addr);
    return true;
}

Log::Log(std::filesystem::path path) : path_(std::move(path)) {}

void Log::info(const std::wstring& message) { write(L"INFO", message); }
void Log::warn(const std::wstring& message) { write(L"WARN", message); }
void Log::error(const std::wstring& message) { write(L"ERROR", message); }

void Log::write(const wchar_t* level, const std::wstring& message) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t prefix[128]{};
    swprintf_s(prefix, L"%04u-%02u-%02u %02u:%02u:%02u [%s] ",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, level);

    auto line = std::wstring(prefix) + message + L"\n";
    std::lock_guard lock(mutex_);
    if (!path_.empty()) {
        std::filesystem::create_directories(path_.parent_path());
        std::ofstream file(path_, std::ios::binary | std::ios::app);
        auto bytes = narrow_utf8(line);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    fwprintf(stderr, L"%ls", line.c_str());
}

WinsockRuntime::WinsockRuntime() {
    WSADATA data{};
    WSAStartup(MAKEWORD(2, 2), &data);
}

WinsockRuntime::~WinsockRuntime() {
    WSACleanup();
}

} // namespace agr
