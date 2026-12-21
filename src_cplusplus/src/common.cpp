#include "common.hpp"

namespace pinproxy {
namespace {

constexpr wchar_t kDirectProcesses[] =
    L"v2rayN.exe;wv2ray.exe;v2ray.exe;xray.exe;sing-box.exe;PinProxy.exe;PinProxy.WinDivert.exe";

std::wstring read_text_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }

    std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return widen_utf8(bytes);
}

bool write_text_file(const std::filesystem::path& path, const std::wstring& text) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;
    auto pending = path;
    pending += L".tmp";
    std::ofstream file(pending, std::ios::binary | std::ios::trunc);
    auto bytes = narrow_utf8(text);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (file && MoveFileExW(pending.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    std::filesystem::remove(pending, ec);
    return false;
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
    if (!value.empty()) {
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value.data(),
            static_cast<int>(value.size()), value.data(), static_cast<int>(value.size()), nullptr, nullptr, 0);
    }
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
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') {
        value = value.substr(1, value.size() - 2);
    }
    if (value.find_first_of(L"\";<>|*?") != std::wstring::npos ||
        std::any_of(value.begin(), value.end(), [](wchar_t ch) { return ch < 32; })) {
        return {};
    }
    value = basename_from_path(value);
    auto lower = to_lower(value);
    if (value.empty() || value.front() == L' ' || value.back() == L' ' || value.back() == L'.' ||
        value.find(L':') != std::wstring::npos || lower == L".exe") {
        return {};
    }
    if (!lower.ends_with(L".exe")) value += L".exe";
    return value.size() <= 255 ? value : L"";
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

std::set<std::wstring> direct_processes() {
    auto values = split_process_names(kDirectProcesses);
    return {values.begin(), values.end()};
}

bool is_direct_process(const std::wstring& name) {
    static const auto direct = [] {
        std::set<std::wstring> result;
        for (const auto& item : direct_processes()) result.insert(to_lower(item));
        return result;
    }();
    return direct.contains(to_lower(normalize_process_name(name)));
}

bool parse_process_selection(const std::wstring& value, std::set<std::wstring>& names, std::wstring& error) {
    std::wistringstream input(value);
    std::wstring item;
    std::set<std::wstring> parsed, seen;
    while (std::getline(input, item, L';')) {
        if (trim(item).empty()) continue;
        auto name = normalize_process_name(item);
        if (name.empty()) {
            error = L"进程名无效，请输入程序文件名或路径。";
            return false;
        }
        if (is_direct_process(name)) {
            error = name + L" 必须直连，不能加入代理列表。";
            return false;
        }
        if (seen.insert(to_lower(name)).second) parsed.insert(name);
    }
    names = std::move(parsed);
    return true;
}

std::vector<RunningProcess> enumerate_running_processes() {
    std::map<std::wstring, RunningProcess> counts;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return {};
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            auto name = normalize_process_name(entry.szExeFile);
            if (!name.empty() && !is_direct_process(name) && entry.th32ProcessID > 4) {
                auto& process = counts[to_lower(name)];
                process.name = name;
                ++process.count;
            }
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);

    std::vector<RunningProcess> result;
    result.reserve(counts.size());
    for (const auto& [key, process] : counts) {
        result.push_back(process);
    }
    return result;
}

std::filesystem::path app_data_dir() {
    wchar_t* raw = nullptr;
    std::filesystem::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &raw)) && raw) {
        result = std::filesystem::path(raw) / L"PinProxy";
        CoTaskMemFree(raw);
        return result;
    }

    wchar_t buffer[MAX_PATH]{};
    GetEnvironmentVariableW(L"APPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    return std::filesystem::path(buffer) / L"PinProxy";
}

std::filesystem::path native_config_path() {
    return app_data_dir() / L"native-tray-config.ini";
}

std::filesystem::path native_backend_log_path() {
    return app_data_dir() / L"native-windivert-backend.log";
}

TrayConfig load_tray_config(const std::filesystem::path& path) {
    TrayConfig config;
    auto values = parse_key_values(read_text_file(path));
    if (values.contains(L"proxy")) {
        config.proxy = values[L"proxy"];
    }
    if (values.contains(L"autostartbackend")) {
        config.auto_start_backend = values[L"autostartbackend"] == L"1";
    }
    if (values.contains(L"reflectionport")) {
        parse_port(values[L"reflectionport"], config.reflection_port);
    }
    if (values.contains(L"processes")) {
        std::wstring error;
        parse_process_selection(values[L"processes"], config.selected_processes, error);
    }

    return config;
}

bool save_tray_config(const TrayConfig& config, const std::filesystem::path& path) {
    std::wostringstream output;
    output << L"configVersion=1\n";
    output << L"proxy=" << config.proxy << L"\n";
    output << L"autoStartBackend=" << (config.auto_start_backend ? L"1" : L"0") << L"\n";
    output << L"reflectionPort=" << config.reflection_port << L"\n";
    output << L"processes=" << join_process_names(config.selected_processes) << L"\n";
    return write_text_file(path, output.str());
}

bool parse_port(const std::wstring& value, uint16_t& port) {
    if (value.empty() || value.size() > 5 || value.find_first_not_of(L"0123456789") != std::wstring::npos) return false;
    auto number = std::wcstoul(value.c_str(), nullptr, 10);
    if (number == 0 || number > 65535) return false;
    port = static_cast<uint16_t>(number);
    return true;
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

    uint16_t port;
    if (!parse_port(rest.substr(colon + 1), port)) {
        error = L"Proxy endpoint port is invalid.";
        return false;
    }

    auto host = rest.substr(0, colon);
    if (host.front() == L'[' && host.back() == L']') {
        host = host.substr(1, host.size() - 2);
        IN6_ADDR ipv6{};
        if (InetPtonW(AF_INET6, host.c_str(), &ipv6) != 1) {
            error = L"Invalid IPv6 proxy host.";
            return false;
        }
    } else if (host.find_first_of(L"\"'@:/\\?#[]<>| \t\r\n") != std::wstring::npos ||
               host.find(L'\0') != std::wstring::npos) {
        error = L"Invalid host. Use host:port without credentials or a URL path.";
        return false;
    }
    endpoint = {scheme, host, port};
    return true;
}

std::wstring proxy_to_string(const ProxyEndpoint& endpoint) {
    auto host = endpoint.host.find(L':') == std::wstring::npos ? endpoint.host : L"[" + endpoint.host + L"]";
    return endpoint.scheme + L"://" + host + L":" + std::to_wstring(endpoint.port);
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
        std::error_code ec;
        std::filesystem::create_directories(path_.parent_path(), ec);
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

} // namespace pinproxy
