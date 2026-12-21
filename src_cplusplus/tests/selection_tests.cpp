#include "process_selection.hpp"

#include <iostream>
#include <stdexcept>

using namespace pinproxy;

namespace {

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void test_process_names() {
    std::wstring error;
    std::set<std::wstring> names;
    check(parse_process_selection(LR"( "C:\Tools\My App.exe";my app;编辑器; ;API.EXE )", names, error),
        "manual batch");
    check(names == std::set<std::wstring>{L"My App.exe", L"编辑器.exe", L"API.EXE"}, "canonical names");
    check(to_lower(L"Český.EXE") == L"český.exe", "non-ASCII case folding");
    auto before = names;
    for (auto bad : {L"wild*.exe", L"?.exe", L".exe", L"foo\"", L"C:\\dir\\", L"..", L"foo\nbar",
            L"file:stream", L"PiNProxY", L"PinProxy.WinDivert.EXE", L"xray", L"SING-BOX.exe", L"v2rayn.exe"}) {
        check(!parse_process_selection(std::wstring(L"valid;") + bad, names, error), "invalid or direct name");
        check(names == before, "a bad batch must not apply partially");
    }
    check(parse_process_selection(L" ; ", names, error) && names.empty(), "empty list");
}

void test_draft() {
    const std::set<std::wstring> saved{L"offline.exe"};
    ProcessSelection draft(saved);
    draft.refresh({{L"Editor.exe", 2}, {L"EDITOR.EXE", 1}, {L"Build.exe", 1}, {L"PinProxy.exe", 1}});
    auto rows = draft.rows(L"", false);
    check(rows.size() == 3 && rows[0].name == L"offline.exe" && rows[0].count == 0, "offline and excluded");
    check(draft.rows(L" eDit ", false).at(0).count == 3, "search and instance count");
    draft.select(L"Editor.exe", true);
    draft.select(L"Build.exe", true);
    check(draft.rows(L"build", true).size() == 1 && draft.count() == 3, "search must not reset hidden checks");
    draft.refresh({{L"OFFLINE.exe", 1}});
    check(draft.count() == 3 && draft.rows(L"editor", true).at(0).count == 0, "refresh keeps selection");
    std::wstring error;
    check(!draft.add(L"extra;pinproxy", error) && draft.count() == 3, "reject invalid batch");
    check(draft.add(L"extra;editor;EXTRA.exe", error) && draft.count() == 4, "merge batch into existing names");
    draft.select(L"editor.EXE", false);
    check(!draft.selected(L"Editor.exe") && draft.count() == 3, "uncheck");
    check(saved.size() == 1, "cancel keeps original config");
    draft.clear();
    check(draft.rows(L"", true).empty() && draft.names().empty(), "clear all");
}

void test_config() {
    auto dir = std::filesystem::temp_directory_path() /
        (L"PinProxy-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    check(std::filesystem::create_directory(dir), "create test directory");
    auto path = dir / L"native-tray-config.ini";
    auto config = load_tray_config(path);
    check(config.selected_processes.empty() && !config.auto_start_backend, "clean initial state");
    config.selected_processes = {L"App 1.exe", L"编辑器.exe"};
    config.auto_start_backend = true;
    config.proxy = L"http://localhost:8080";
    check(save_tray_config(config, path), "save");
    auto loaded = load_tray_config(path);
    check(loaded.auto_start_backend && loaded.proxy == config.proxy &&
        loaded.selected_processes == config.selected_processes, "restore multi-select");
    config.selected_processes.clear();
    check(save_tray_config(config, path) && load_tray_config(path).selected_processes.empty(), "persist clear");
    std::wstring warning;
    const std::string valid = "configVersion=1\r\nproxy=http://localhost:8080\r\nautoStartBackend=1\r\n"
        "reflectionPort=34010\r\nprocesses=one.exe;Two.exe\r\n";
    std::ofstream(path, std::ios::binary) << "\xef\xbb\xbf" << valid;
    loaded = load_tray_config(path, &warning);
    check(warning.empty() && loaded.auto_start_backend && loaded.selected_processes.size() == 2,
        "UTF-8 BOM and CRLF accepted");
    for (const auto& bad : {valid.substr(valid.find("proxy=")), valid.substr(0, valid.find("processes=")),
            valid + "PrOxY=bad\n", valid + "broken", valid + "\xff", valid + '\0', std::string(300000, 'x')}) {
        std::ofstream(path, std::ios::binary) << bad;
        loaded = load_tray_config(path, &warning);
        check(!warning.empty() && !loaded.auto_start_backend && loaded.selected_processes.empty(),
            "damaged config must not activate");
        check(std::filesystem::file_size(path) == bad.size(), "do not overwrite damaged file on load");
    }
    auto invalid = config;
    invalid.reflection_port = 8080;
    check(!save_tray_config(invalid, path), "reject conflicting port");
    invalid = config;
    invalid.selected_processes = {L"test.exe\nproxy=bad"};
    check(!save_tray_config(invalid, path), "no injected config keys");
    check(save_tray_config(config, path, true), "recover broken file");
    bool found_backup = false;
    for (const auto& entry : std::filesystem::directory_iterator(path.parent_path())) {
        if (entry.path().filename().wstring().starts_with(path.filename().wstring() + L".") &&
            entry.path().extension() == L".bak") {
            check(entry.file_size() == 300000, "backup retains original bytes");
            found_backup = true;
            std::filesystem::remove(entry.path());
        }
    }
    check(found_backup, "original backed up on recovery");
    std::filesystem::remove(path);
    std::filesystem::remove(dir);
}

void test_log() {
    auto path = std::filesystem::temp_directory_path() /
        (L"PinProxy-log-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    auto previous = path;
    previous += L".1";
    auto original = path;
    original += L".original";
    std::ofstream(path, std::ios::binary) << "first";
    Log log(path);
    log.info(L"a\r\nb");
    std::string line;
    std::getline(std::ifstream(path, std::ios::binary), line);
    check(line.starts_with("first") && line.ends_with("a  b"), "append records and escape line breaks");
    std::filesystem::resize_file(path, 5 * 1024 * 1024);
    log.warn(L"second");
    check(std::filesystem::file_size(previous) == 5 * 1024 * 1024 &&
        std::filesystem::file_size(path) < 1024, "rotate before overflow");
    std::error_code ec;
    std::filesystem::create_hard_link(path, original, ec);
    if (!ec) {
        auto size = std::filesystem::file_size(original);
        log.info(L"ignore");
        check(std::filesystem::file_size(original) == size, "ignore hard-linked log file");
        std::filesystem::remove(original);
    }
    std::filesystem::remove(previous);
    std::filesystem::remove(path);
}

void test_endpoint() {
    std::wstring error;
    ProxyEndpoint endpoint;
    check(parse_proxy_endpoint(L"localhost:10808", endpoint, error) &&
        proxy_to_string(endpoint) == L"socks5://localhost:10808", "default scheme");
    check(parse_proxy_endpoint(L"HTTP://[::1]:8000", endpoint, error) &&
        proxy_to_string(endpoint) == L"http://[::1]:8000", "IPv6 proxy round-trip");
    for (auto bad : {L"", L"bad:0", L"localhost:65536", L"localhost:8x", L"bad:80/", L"bad\":80",
            L"http://foo@host:80", L"socks5://a/b:1080", L"https://localhost:443", L"[oops]:80",
            L"127.0.0.999:80", L"foo..bar:80", L"localhost&foo:443", L"bad;host:80"}) {
        check(!parse_proxy_endpoint(bad, endpoint, error), "invalid endpoint");
    }
    check(parse_proxy_endpoint(L"LocalHost.:8080", endpoint, error) && conflicts_with_listener(endpoint, 8080),
        "localhost port conflict");
    check(parse_proxy_endpoint(L"127.0.0.2:8080", endpoint, error) && conflicts_with_listener(endpoint, 8080) &&
        !conflicts_with_listener(endpoint, 8081), "loopback port conflict");
    check(parse_proxy_endpoint(L"http://proxy.example.com:8080", endpoint, error) &&
        !conflicts_with_listener(endpoint, 8080), "remote port can match local port");
}

} // namespace

int main() {
    try {
        test_process_names();
        test_draft();
        test_config();
        test_log();
        test_endpoint();
        std::cout << "Process names, selection, persistence and proxy endpoint passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
