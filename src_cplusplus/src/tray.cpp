#include "common.hpp"

#include "../resources/resource.h"

#include <commctrl.h>
#include <cstdlib>

namespace {

using namespace agr;

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kTimerBackend = 1;

constexpr UINT kCmdToggleBackend = 100;
constexpr UINT kCmdRestartBackend = 101;
constexpr UINT kCmdRefresh = 102;
constexpr UINT kCmdAddProcess = 103;
constexpr UINT kCmdClearProcesses = 104;
constexpr UINT kCmdSetProxy = 105;
constexpr UINT kCmdToggleAutoStart = 106;
constexpr UINT kCmdSetPort = 107;
constexpr UINT kCmdOpenLog = 108;
constexpr UINT kCmdOpenConfig = 109;
constexpr UINT kCmdRestartAdmin = 110;
constexpr UINT kCmdExit = 111;
constexpr UINT kCmdProcessBase = 1000;
constexpr UINT kMenuGetHmenu = 0x01E1;

struct BackendProcess {
    PROCESS_INFORMATION pi{};
    HANDLE stop_event = nullptr;
    std::wstring stop_event_name;

    bool running() const {
        if (!pi.hProcess) {
            return false;
        }
        DWORD exit_code = 0;
        return GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code == STILL_ACTIVE;
    }

    void close_handles() {
        if (pi.hThread) {
            CloseHandle(pi.hThread);
            pi.hThread = nullptr;
        }
        if (pi.hProcess) {
            CloseHandle(pi.hProcess);
            pi.hProcess = nullptr;
        }
        pi.dwProcessId = 0;
        pi.dwThreadId = 0;
        if (stop_event) {
            CloseHandle(stop_event);
            stop_event = nullptr;
        }
        stop_event_name.clear();
    }

    bool create_stop_event() {
        if (stop_event) {
            CloseHandle(stop_event);
            stop_event = nullptr;
        }
        stop_event_name = L"Local\\AntigravityRedirectorNativeStop_" +
            std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
        stop_event = CreateEventW(nullptr, TRUE, FALSE, stop_event_name.c_str());
        return stop_event != nullptr;
    }

    void stop() {
        if (running()) {
            if (stop_event) {
                SetEvent(stop_event);
            }
            if (WaitForSingleObject(pi.hProcess, 5000) == WAIT_TIMEOUT) {
                TerminateProcess(pi.hProcess, 0);
                WaitForSingleObject(pi.hProcess, 3000);
            }
        }
        close_handles();
    }
};

bool query_service_status(SC_HANDLE service, SERVICE_STATUS_PROCESS& status) {
    DWORD needed = 0;
    return QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<LPBYTE>(&status), sizeof(status), &needed) == TRUE;
}

void stop_windivert_service_if_idle() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        return;
    }
    auto close_scm = std::unique_ptr<void, std::function<void(void*)>>(scm, [](void* h) {
        CloseServiceHandle(reinterpret_cast<SC_HANDLE>(h));
    });

    SC_HANDLE service = OpenServiceW(scm, L"WinDivert", SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!service) {
        return;
    }
    auto close_service = std::unique_ptr<void, std::function<void(void*)>>(service, [](void* h) {
        CloseServiceHandle(reinterpret_cast<SC_HANDLE>(h));
    });

    SERVICE_STATUS_PROCESS status{};
    if (!query_service_status(service, status) || status.dwCurrentState == SERVICE_STOPPED) {
        return;
    }

    if (status.dwCurrentState != SERVICE_STOP_PENDING) {
        SERVICE_STATUS stop_status{};
        if (!ControlService(service, SERVICE_CONTROL_STOP, &stop_status) &&
            GetLastError() != ERROR_SERVICE_NOT_ACTIVE) {
            return;
        }
    }

    auto deadline = GetTickCount64() + 5000;
    do {
        Sleep(100);
        if (!query_service_status(service, status)) {
            return;
        }
        if (status.dwCurrentState == SERVICE_STOPPED) {
            return;
        }
    } while (GetTickCount64() < deadline);
}

class InputDialog {
public:
    static std::optional<std::wstring> show(HWND owner, const std::wstring& title, const std::wstring& label, const std::wstring& initial) {
        InputDialog dialog(owner, title, label, initial);
        return dialog.run();
    }

private:
    InputDialog(HWND owner, std::wstring title, std::wstring label, std::wstring initial)
        : owner_(owner), title_(std::move(title)), label_(std::move(label)), value_(std::move(initial)) {}

    std::optional<std::wstring> run() {
        register_class();
        EnableWindow(owner_, FALSE);
        hwnd_ = CreateWindowExW(WS_EX_DLGMODALFRAME, L"AgrNativeInputDialog", title_.c_str(),
            WS_CAPTION | WS_SYSMENU | WS_POPUP, CW_USEDEFAULT, CW_USEDEFAULT, 440, 150,
            owner_, nullptr, GetModuleHandleW(nullptr), this);
        if (!hwnd_) {
            EnableWindow(owner_, TRUE);
            return std::nullopt;
        }

        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);

        MSG msg{};
        while (!done_ && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(hwnd_, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        EnableWindow(owner_, TRUE);
        SetForegroundWindow(owner_);
        return accepted_ ? std::optional<std::wstring>(value_) : std::nullopt;
    }

    static void register_class() {
        static bool registered = false;
        if (registered) {
            return;
        }
        WNDCLASSW wc{};
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = L"AgrNativeInputDialog";
        RegisterClassW(&wc);
        registered = true;
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<InputDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = reinterpret_cast<InputDialog*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        }
        if (!self) {
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        return self->handle(message, wparam, lparam);
    }

    LRESULT handle(UINT message, WPARAM wparam, LPARAM) {
        switch (message) {
        case WM_CREATE:
            CreateWindowW(L"STATIC", label_.c_str(), WS_CHILD | WS_VISIBLE, 14, 14, 390, 22, hwnd_, nullptr, nullptr, nullptr);
            edit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", value_.c_str(),
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 14, 42, 400, 24, hwnd_, reinterpret_cast<HMENU>(1), nullptr, nullptr);
            CreateWindowW(L"BUTTON", L"确定", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 244, 82, 78, 28, hwnd_, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
            CreateWindowW(L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE, 336, 82, 78, 28, hwnd_, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
            SendMessageW(edit_, EM_SETSEL, 0, -1);
            SetFocus(edit_);
            return 0;
        case WM_COMMAND:
            if (LOWORD(wparam) == IDOK) {
                wchar_t buffer[2048]{};
                GetWindowTextW(edit_, buffer, static_cast<int>(std::size(buffer)));
                value_ = buffer;
                accepted_ = true;
                done_ = true;
                DestroyWindow(hwnd_);
                return 0;
            }
            if (LOWORD(wparam) == IDCANCEL) {
                accepted_ = false;
                done_ = true;
                DestroyWindow(hwnd_);
                return 0;
            }
            break;
        case WM_CLOSE:
            accepted_ = false;
            done_ = true;
            DestroyWindow(hwnd_);
            return 0;
        }
        return DefWindowProcW(hwnd_, message, wparam, 0);
    }

    HWND owner_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    std::wstring title_;
    std::wstring label_;
    std::wstring value_;
    bool accepted_ = false;
    bool done_ = false;
};

class MenuScrollAccelerator {
public:
    MenuScrollAccelerator() {
        previous_ = current_;
        current_ = this;
        hook_ = SetWindowsHookExW(WH_MSGFILTER, hook_proc, nullptr, GetCurrentThreadId());
    }

    ~MenuScrollAccelerator() {
        if (hook_) {
            UnhookWindowsHookEx(hook_);
        }
        current_ = previous_;
    }

    MenuScrollAccelerator(const MenuScrollAccelerator&) = delete;
    MenuScrollAccelerator& operator=(const MenuScrollAccelerator&) = delete;

private:
    static LRESULT CALLBACK hook_proc(int code, WPARAM wparam, LPARAM lparam) {
        if (code >= 0 && wparam == MSGF_MENU && current_) {
            auto* message = reinterpret_cast<MSG*>(lparam);
            if (message && message->message == WM_LBUTTONDOWN) {
                current_->accelerate_at_cursor(false);
            } else if (message && message->message == WM_MOUSEMOVE && (GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
                current_->accelerate_at_cursor(true);
            }
        }
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    void accelerate_at_cursor(bool throttle) {
        auto now = std::chrono::steady_clock::now();
        if (throttle && now - last_accelerated_ < std::chrono::milliseconds(90)) {
            return;
        }

        POINT cursor{};
        if (!GetCursorPos(&cursor)) {
            return;
        }

        HWND menu_window = menu_window_from_point(cursor);
        if (!menu_window) {
            return;
        }

        RECT rect{};
        if (!GetWindowRect(menu_window, &rect)) {
            return;
        }

        auto menu = reinterpret_cast<HMENU>(SendMessageW(menu_window, kMenuGetHmenu, 0, 0));
        if (!menu || MenuItemFromPoint(menu_window, menu, cursor) >= 0) {
            return;
        }

        constexpr LONG kArrowBandPixels = 28;
        const auto key = cursor.y <= rect.top + kArrowBandPixels
            ? VK_UP
            : (cursor.y >= rect.bottom - kArrowBandPixels ? VK_DOWN : 0);
        if (!key) {
            return;
        }

        last_accelerated_ = now;
        for (int i = 0; i < 2; ++i) {
            PostMessageW(menu_window, WM_KEYDOWN, key, 0);
            PostMessageW(menu_window, WM_KEYUP, key, 0);
        }
    }

    static HWND menu_window_from_point(POINT point) {
        HWND hwnd = WindowFromPoint(point);
        while (hwnd) {
            wchar_t class_name[32]{};
            GetClassNameW(hwnd, class_name, static_cast<int>(std::size(class_name)));
            if (wcscmp(class_name, L"#32768") == 0) {
                return hwnd;
            }
            hwnd = GetParent(hwnd);
        }
        return nullptr;
    }

    HHOOK hook_ = nullptr;
    MenuScrollAccelerator* previous_ = nullptr;
    std::chrono::steady_clock::time_point last_accelerated_{};

    static thread_local MenuScrollAccelerator* current_;
};

thread_local MenuScrollAccelerator* MenuScrollAccelerator::current_ = nullptr;

class TrayApp {
public:
    int run(HINSTANCE instance) {
        instance_ = instance;
        config_ = load_tray_config();
        taskbar_created_message_ = RegisterWindowMessageW(L"TaskbarCreated");

        WNDCLASSW wc{};
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = instance_;
        wc.lpszClassName = L"AntigravityRedirectorNativeTray";
        RegisterClassW(&wc);

        hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"Antigravity Redirector Native", 0,
            0, 0, 0, 0, nullptr, nullptr, instance_, this);
        if (!hwnd_) {
            return 1;
        }

        add_tray_icon();
        SetTimer(hwnd_, kTimerBackend, 1000, nullptr);
        if (config_.auto_start_backend) {
            start_backend();
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        backend_.stop();
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        return 0;
    }

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = reinterpret_cast<TrayApp*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        }
        if (!self) {
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        return self->handle(message, wparam, lparam);
    }

    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) {
        if (taskbar_created_message_ != 0 && message == taskbar_created_message_) {
            add_tray_icon();
            return 0;
        }

        if (message == kTrayMessage) {
            if (LOWORD(lparam) == WM_RBUTTONUP || LOWORD(lparam) == WM_CONTEXTMENU) {
                show_menu();
            }
            return 0;
        }

        switch (message) {
        case WM_COMMAND:
            handle_command(LOWORD(wparam));
            return 0;
        case WM_TIMER:
            if (wparam == kTimerBackend && backend_.pi.hProcess && !backend_.running()) {
                DWORD code = 0;
                GetExitCodeProcess(backend_.pi.hProcess, &code);
                backend_.close_handles();
                if (!exiting_) {
                    std::wstring message_text = L"native WinDivert 后端已退出，退出码 " + std::to_wstring(code);
                    nid_.uFlags = NIF_INFO;
                    wcscpy_s(nid_.szInfoTitle, L"Antigravity Redirector");
                    wcscpy_s(nid_.szInfo, message_text.c_str());
                    nid_.dwInfoFlags = NIIF_WARNING;
                    Shell_NotifyIconW(NIM_MODIFY, &nid_);
                    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
                }
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd_, message, wparam, lparam);
    }

    void add_tray_icon() {
        if (!icon_) {
            icon_ = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP));
            if (!icon_) {
                icon_ = LoadIconW(nullptr, IDI_SHIELD);
            }
        }

        nid_ = {};
        nid_.cbSize = sizeof(nid_);
        nid_.hWnd = hwnd_;
        nid_.uID = 1;
        nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid_.uCallbackMessage = kTrayMessage;
        nid_.hIcon = icon_;
        wcscpy_s(nid_.szTip, L"Antigravity Redirector Native");
        if (!Shell_NotifyIconW(NIM_ADD, &nid_)) {
            Shell_NotifyIconW(NIM_MODIFY, &nid_);
        }
        nid_.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid_);
    }

    void show_menu() {
        process_commands_.clear();
        HMENU menu = CreatePopupMenu();

        auto status = backend_.running() ? L"Native WinDivert 后端运行中" : L"Native WinDivert 后端未运行";
        AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, status);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (backend_.running() ? MF_CHECKED : 0), kCmdToggleBackend, L"启用 native WinDivert 后端");
        AppendMenuW(menu, MF_STRING | (backend_.running() ? 0 : MF_GRAYED), kCmdRestartBackend, L"重启 native WinDivert 后端");
        if (!is_administrator()) {
            AppendMenuW(menu, MF_STRING, kCmdRestartAdmin, L"以管理员身份重启托盘程序");
        }

        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(build_process_menu()), L"走代理的进程");
        AppendMenuW(menu, MF_STRING, kCmdRefresh, L"刷新进程列表");
        AppendMenuW(menu, MF_STRING, kCmdAddProcess, L"手动添加进程名...");
        AppendMenuW(menu, MF_STRING | (config_.selected_processes.empty() ? MF_GRAYED : 0), kCmdClearProcesses, L"清空代理进程选择");

        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        auto proxy_item = L"代理端点: " + config_.proxy;
        AppendMenuW(menu, MF_STRING, kCmdSetProxy, proxy_item.c_str());
        AppendMenuW(menu, MF_STRING | (config_.auto_start_backend ? MF_CHECKED : 0), kCmdToggleAutoStart, L"启动托盘时自动启用 native 后端");
        auto port_item = L"本地反射端口: " + std::to_wstring(config_.reflection_port);
        AppendMenuW(menu, MF_STRING, kCmdSetPort, port_item.c_str());
        AppendMenuW(menu, MF_STRING, kCmdOpenLog, L"打开 native 后端日志");
        AppendMenuW(menu, MF_STRING, kCmdOpenConfig, L"打开配置目录");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdExit, L"退出");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd_);
        MenuScrollAccelerator scroll_accelerator;
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
    }

    void handle_command(UINT id) {
        if (id >= kCmdProcessBase) {
            auto found = process_commands_.find(id);
            if (found != process_commands_.end()) {
                toggle_process(found->second);
            }
            return;
        }

        switch (id) {
        case kCmdToggleBackend:
            backend_.running() ? stop_backend() : start_backend();
            break;
        case kCmdRestartBackend:
            stop_backend();
            start_backend();
            break;
        case kCmdRefresh:
            break;
        case kCmdAddProcess:
            add_process();
            break;
        case kCmdClearProcesses:
            config_.selected_processes.clear();
            save_tray_config(config_);
            restart_if_running();
            break;
        case kCmdSetProxy:
            set_proxy();
            break;
        case kCmdToggleAutoStart:
            config_.auto_start_backend = !config_.auto_start_backend;
            save_tray_config(config_);
            break;
        case kCmdSetPort:
            set_port();
            break;
        case kCmdOpenLog:
            open_path(native_backend_log_path());
            break;
        case kCmdOpenConfig:
            std::filesystem::create_directories(app_data_dir());
            open_path(app_data_dir());
            break;
        case kCmdRestartAdmin:
            restart_as_admin();
            break;
        case kCmdExit:
            exiting_ = true;
            backend_.stop();
            DestroyWindow(hwnd_);
            break;
        }
    }

    void add_process() {
        auto value = InputDialog::show(hwnd_, L"添加进程名", L"进程 exe 名:", L"Antigravity.exe");
        if (!value) {
            return;
        }
        auto name = normalize_process_name(*value);
        if (!name.empty()) {
            config_.selected_processes.insert(name);
            save_tray_config(config_);
            restart_if_running();
        }
    }

    HMENU build_process_menu() {
        HMENU menu = CreatePopupMenu();
        auto running = enumerate_running_processes();
        std::set<std::wstring> running_lower;
        for (const auto& process : running) {
            running_lower.insert(to_lower(process.name));
        }

        bool added_unavailable_selection = false;
        for (const auto& process_name : config_.selected_processes) {
            if (!running_lower.contains(to_lower(process_name))) {
                add_process_item(menu, process_name, true, L"未运行");
                added_unavailable_selection = true;
            }
        }

        if (added_unavailable_selection && !running.empty()) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }

        for (const auto& process : running) {
            add_process_item(menu, process.name, is_process_selected(process.name),
                std::to_wstring(process.count) + L" 个实例");
        }

        if (process_commands_.empty()) {
            AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, L"未发现运行进程");
        }

        return menu;
    }

    void add_process_item(HMENU menu, const std::wstring& process_name, bool selected, const std::wstring& suffix) {
        UINT id = kCmdProcessBase + static_cast<UINT>(process_commands_.size());
        process_commands_[id] = process_name;
        auto label = process_name + L" (" + suffix + L")";
        AppendMenuW(menu, MF_STRING | (selected ? MF_CHECKED : 0), id, label.c_str());
    }

    bool is_process_selected(const std::wstring& process_name) const {
        auto normalized = to_lower(normalize_process_name(process_name));
        return std::find_if(config_.selected_processes.begin(), config_.selected_processes.end(),
            [&](const auto& value) { return to_lower(value) == normalized; }) != config_.selected_processes.end();
    }

    void toggle_process(const std::wstring& process_name) {
        auto normalized = normalize_process_name(process_name);
        auto existing = std::find_if(config_.selected_processes.begin(), config_.selected_processes.end(),
            [&](const auto& value) { return to_lower(value) == to_lower(normalized); });
        if (existing == config_.selected_processes.end()) {
            config_.selected_processes.insert(normalized);
        } else {
            config_.selected_processes.erase(existing);
        }

        save_tray_config(config_);
        restart_if_running();
    }

    void set_proxy() {
        auto value = InputDialog::show(hwnd_, L"设置代理端点", L"SOCKS/HTTP 代理:", config_.proxy);
        if (!value) {
            return;
        }
        ProxyEndpoint endpoint;
        std::wstring error;
        if (!parse_proxy_endpoint(*value, endpoint, error)) {
            MessageBoxW(hwnd_, error.c_str(), L"Antigravity Redirector", MB_ICONERROR);
            return;
        }
        config_.proxy = proxy_to_string(endpoint);
        save_tray_config(config_);
        restart_if_running();
    }

    void set_port() {
        auto value = InputDialog::show(hwnd_, L"设置本地反射端口", L"本地 TCP 反射端口:", std::to_wstring(config_.reflection_port));
        if (!value) {
            return;
        }
        auto port = std::wcstoul(value->c_str(), nullptr, 10);
        if (port == 0 || port > 65535) {
            MessageBoxW(hwnd_, L"端口必须是 1-65535 的数字。", L"Antigravity Redirector", MB_ICONERROR);
            return;
        }
        config_.reflection_port = static_cast<uint16_t>(port);
        save_tray_config(config_);
        restart_if_running();
    }

    void restart_if_running() {
        if (backend_.running()) {
            stop_backend();
            start_backend();
        }
    }

    std::filesystem::path resolve_backend_path() const {
        if (!config_.backend_path.empty() && std::filesystem::exists(config_.backend_path)) {
            return config_.backend_path;
        }
        auto path = module_directory() / L"antigravity-redirector-windivert-native.exe";
        return std::filesystem::exists(path) ? path : std::filesystem::path{};
    }

    std::filesystem::path resolve_windivert_dir() const {
        if (!config_.windivert_dir.empty() &&
            std::filesystem::exists(std::filesystem::path(config_.windivert_dir) / L"WinDivert.dll") &&
            std::filesystem::exists(std::filesystem::path(config_.windivert_dir) / L"WinDivert64.sys")) {
            return config_.windivert_dir;
        }
        auto dir = module_directory();
        return std::filesystem::exists(dir / L"WinDivert.dll") && std::filesystem::exists(dir / L"WinDivert64.sys")
            ? dir
            : std::filesystem::path{};
    }

    void start_backend() {
        if (config_.selected_processes.empty()) {
            MessageBoxW(hwnd_, L"至少勾选一个需要走代理的进程。", L"Antigravity Redirector", MB_ICONERROR);
            return;
        }
        if (!is_administrator()) {
            MessageBoxW(hwnd_, L"native WinDivert 后端需要管理员权限。", L"Antigravity Redirector", MB_ICONERROR);
            return;
        }

        auto backend_path = resolve_backend_path();
        if (backend_path.empty()) {
            MessageBoxW(hwnd_, L"未找到 antigravity-redirector-windivert-native.exe。", L"Antigravity Redirector", MB_ICONERROR);
            return;
        }
        auto windivert_dir = resolve_windivert_dir();
        if (windivert_dir.empty()) {
            MessageBoxW(hwnd_, L"未找到 WinDivert.dll 和 WinDivert64.sys。", L"Antigravity Redirector", MB_ICONERROR);
            return;
        }

        std::filesystem::create_directories(app_data_dir());
        backend_.close_handles();
        if (!backend_.create_stop_event()) {
            MessageBoxW(hwnd_, (L"创建 native 后端停止事件失败: " + format_win32_error(GetLastError())).c_str(),
                L"Antigravity Redirector", MB_ICONERROR);
            backend_.close_handles();
            return;
        }
        auto command_line =
            L"\"" + backend_path.wstring() + L"\"" +
            L" --proxy \"" + config_.proxy + L"\"" +
            L" --processes \"" + join_process_names(config_.selected_processes) + L"\"" +
            L" --proxy-port " + std::to_wstring(config_.reflection_port) +
            L" --log \"" + native_backend_log_path().wstring() + L"\"" +
            L" --windivert-dir \"" + windivert_dir.wstring() + L"\"" +
            L" --stop-event \"" + backend_.stop_event_name + L"\"";

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        std::wstring mutable_command = command_line;
        if (!CreateProcessW(backend_path.c_str(), mutable_command.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW, nullptr, backend_path.parent_path().c_str(), &si, &backend_.pi)) {
            MessageBoxW(hwnd_, (L"启动 native 后端失败: " + format_win32_error(GetLastError())).c_str(), L"Antigravity Redirector", MB_ICONERROR);
            backend_.close_handles();
        }
    }

    void stop_backend() {
        backend_.stop();
    }

    void restart_as_admin() {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.lpVerb = L"runas";
        info.lpFile = exe;
        info.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&info)) {
            exiting_ = true;
            DestroyWindow(hwnd_);
        }
    }

    static void open_path(const std::filesystem::path& path) {
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    NOTIFYICONDATAW nid_{};
    TrayConfig config_;
    BackendProcess backend_;
    std::map<UINT, std::wstring> process_commands_;
    UINT taskbar_created_message_ = 0;
    bool exiting_ = false;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    InitCommonControls();
    TrayApp app;
    return app.run(instance);
}
