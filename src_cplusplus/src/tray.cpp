#include "common.hpp"

#include "../resources/resource.h"

#include <commctrl.h>
#include "dialogs.hpp"

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

using namespace pinproxy;

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kTimerBackend = 1;

constexpr UINT kCmdToggleBackend = 100;
constexpr UINT kCmdRestartBackend = 101;
constexpr UINT kCmdSelectProcesses = 102;
constexpr UINT kCmdClearProcesses = 104;
constexpr UINT kCmdSetProxy = 105;
constexpr UINT kCmdToggleAutoStart = 106;
constexpr UINT kCmdSetPort = 107;
constexpr UINT kCmdOpenLog = 108;
constexpr UINT kCmdOpenConfig = 109;
constexpr UINT kCmdExit = 111;

struct BackendProcess {
    PROCESS_INFORMATION pi{};
    HANDLE job = nullptr;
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
        if (job) {
            CloseHandle(job);
            job = nullptr;
        }
        stop_event_name.clear();
    }

    bool prepare() {
        close_handles();
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            return false;
        }
        stop_event_name = L"Local\\PinProxyNativeStop_" +
            std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
        stop_event = CreateEventW(nullptr, TRUE, FALSE, stop_event_name.c_str());
        return stop_event != nullptr && GetLastError() != ERROR_ALREADY_EXISTS;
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

class TrayApp {
public:
    int run(HINSTANCE instance) {
        instance_ = instance;
        config_ = load_tray_config();
        taskbar_created_message_ = RegisterWindowMessageW(L"TaskbarCreated");

        WNDCLASSW wc{};
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = instance_;
        wc.lpszClassName = L"PinProxyNativeTray";
        RegisterClassW(&wc);

        hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"PinProxy", 0,
            0, 0, 0, 0, nullptr, nullptr, instance_, this);
        if (!hwnd_) {
            return 1;
        }

        add_tray_icon();
        SetTimer(hwnd_, kTimerBackend, 1000, nullptr);
        if (config_.auto_start_backend && !config_.selected_processes.empty()) {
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

        if (message == kTrayMessage && IsWindowEnabled(hwnd_)) {
            if (LOWORD(lparam) == WM_RBUTTONUP || LOWORD(lparam) == WM_CONTEXTMENU || LOWORD(lparam) == NIN_KEYSELECT) {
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
                    std::wstring message_text = L"代理后端已退出，退出码 " + std::to_wstring(code);
                    nid_.uFlags = NIF_INFO;
                    wcscpy_s(nid_.szInfoTitle, L"PinProxy");
                    wcscpy_s(nid_.szInfo, message_text.c_str());
                    nid_.dwInfoFlags = NIIF_WARNING;
                    Shell_NotifyIconW(NIM_MODIFY, &nid_);
                    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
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
            icon_ = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
            if (!icon_) {
                icon_ = LoadIconW(nullptr, IDI_SHIELD);
            }
        }

        nid_ = {};
        nid_.cbSize = sizeof(nid_);
        nid_.hWnd = hwnd_;
        nid_.uID = 1;
        nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        nid_.uCallbackMessage = kTrayMessage;
        nid_.hIcon = icon_;
        wcscpy_s(nid_.szTip, L"PinProxy");
        if (!Shell_NotifyIconW(NIM_ADD, &nid_)) {
            Shell_NotifyIconW(NIM_MODIFY, &nid_);
        }
        nid_.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid_);
    }

    void show_menu() {
        HMENU menu = CreatePopupMenu();
        bool running = backend_.running();
        bool empty = config_.selected_processes.empty();
        auto status = std::wstring(running ? L"PinProxy · 代理运行中" : L"PinProxy · 代理未启用") +
            L" · 已选 " + std::to_wstring(config_.selected_processes.size()) + L" 项";
        AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, status.c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdSelectProcesses, L"选择代理进程…");
        AppendMenuW(menu, MF_STRING | (empty ? MF_GRAYED : 0), kCmdClearProcesses, L"清空代理进程选择");
        AppendMenuW(menu, MF_STRING | (running ? MF_CHECKED : (empty ? MF_GRAYED : 0)), kCmdToggleBackend, L"启用代理");
        AppendMenuW(menu, MF_STRING | (running ? 0 : MF_GRAYED), kCmdRestartBackend, L"重启代理");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        auto proxy = L"代理端点  " + config_.proxy;
        auto port = L"本地反射端口  " + std::to_wstring(config_.reflection_port);
        AppendMenuW(menu, MF_STRING, kCmdSetProxy, proxy.c_str());
        AppendMenuW(menu, MF_STRING, kCmdSetPort, port.c_str());
        AppendMenuW(menu, MF_STRING | (config_.auto_start_backend ? MF_CHECKED : 0), kCmdToggleAutoStart, L"启动托盘时自动启用代理");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdOpenLog, L"打开后端日志");
        AppendMenuW(menu, MF_STRING, kCmdOpenConfig, L"打开配置目录");
        AppendMenuW(menu, MF_STRING, kCmdExit, L"退出");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd_);
        auto id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
        PostMessageW(hwnd_, WM_NULL, 0, 0);
        if (id) handle_command(id);
    }

    void error(const std::wstring& message) const {
        MessageBoxW(hwnd_, message.c_str(), L"PinProxy", MB_ICONERROR);
    }

    void handle_command(UINT id) {
        TrayConfig next = config_;
        switch (id) {
        case kCmdToggleBackend:
            backend_.running() ? backend_.stop() : start_backend();
            break;
        case kCmdRestartBackend:
            backend_.stop();
            start_backend();
            break;
        case kCmdSelectProcesses:
            if (auto names = choose_processes(hwnd_, config_.selected_processes)) {
                next.selected_processes = std::move(*names);
                apply(next);
            }
            break;
        case kCmdClearProcesses:
            next.selected_processes.clear();
            apply(next);
            break;
        case kCmdSetProxy:
            if (auto value = prompt(hwnd_, L"SOCKS5 / HTTP 代理端点", config_.proxy)) {
                ProxyEndpoint endpoint;
                std::wstring reason;
                if (!parse_proxy_endpoint(*value, endpoint, reason)) return error(reason);
                next.proxy = proxy_to_string(endpoint);
                apply(next);
            }
            break;
        case kCmdToggleAutoStart:
            next.auto_start_backend = !config_.auto_start_backend;
            apply(next);
            break;
        case kCmdSetPort:
            if (auto value = prompt(hwnd_, L"本地 TCP 反射端口", std::to_wstring(config_.reflection_port))) {
                if (!parse_port(*value, next.reflection_port)) return error(L"端口必须是 1 到 65535 的数字。");
                apply(next);
            }
            break;
        case kCmdOpenLog:
            open_path(native_backend_log_path());
            break;
        case kCmdOpenConfig: {
            std::error_code ec;
            std::filesystem::create_directories(app_data_dir(), ec);
            open_path(app_data_dir());
            break;
        }
        case kCmdExit:
            exiting_ = true;
            backend_.stop();
            DestroyWindow(hwnd_);
            break;
        }
    }

    void apply(const TrayConfig& next) {
        bool changed = next.selected_processes != config_.selected_processes ||
            next.proxy != config_.proxy || next.reflection_port != config_.reflection_port;
        if (!changed && next.auto_start_backend == config_.auto_start_backend) return;
        if (!save_tray_config(next)) return error(L"保存配置失败，继续使用原配置。请检查配置目录权限。");
        config_ = next;
        if (changed && backend_.running()) {
            backend_.stop();
            if (!config_.selected_processes.empty()) start_backend();
        }
    }

    void start_backend() {
        if (config_.selected_processes.empty() || backend_.running()) return;
        if (!is_administrator()) return error(L"请以管理员身份启动 PinProxy。");

        ProxyEndpoint endpoint;
        std::wstring reason;
        if (!parse_proxy_endpoint(config_.proxy, endpoint, reason)) return error(reason);
        auto dir = module_directory();
        auto backend_path = dir / L"PinProxy.WinDivert.exe";
        for (auto name : {L"PinProxy.WinDivert.exe", L"WinDivert.dll", L"WinDivert64.sys"}) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(dir / name, ec)) {
                return error(std::wstring(L"程序目录缺少 ") + name + L"，请解压完整的 PinProxy 软件包。");
            }
        }

        if (!backend_.prepare()) {
            auto code = GetLastError();
            backend_.close_handles();
            return error(L"初始化代理后端失败，" + format_win32_error(code));
        }
        auto command =
            L"\"" + backend_path.wstring() + L"\"" +
            L" --proxy \"" + proxy_to_string(endpoint) + L"\"" +
            L" --processes=\"" + join_process_names(config_.selected_processes) + L"\"" +
            L" --proxy-port " + std::to_wstring(config_.reflection_port) +
            L" --log \"" + native_backend_log_path().wstring() + L"\"" +
            L" --windivert-dir \"" + (dir / L".").wstring() + L"\"" +
            L" --stop-event \"" + backend_.stop_event_name + L"\"";

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        auto& pi = backend_.pi;
        // Bind the suspended child before it can start intercepting traffic.
        if (!CreateProcessW(backend_path.c_str(), command.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, dir.c_str(), &si, &pi) ||
            !AssignProcessToJobObject(backend_.job, pi.hProcess) || ResumeThread(pi.hThread) == DWORD(-1)) {
            auto code = GetLastError();
            if (pi.hProcess) TerminateProcess(pi.hProcess, 1);
            backend_.close_handles();
            error(L"启动代理失败，" + format_win32_error(code));
        }
    }

    void open_path(const std::filesystem::path& path) {
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
            error(L"无法打开，请检查文件或目录是否存在。\n" + path.wstring());
        }
    }

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    NOTIFYICONDATAW nid_{};
    TrayConfig config_;
    BackendProcess backend_;
    UINT taskbar_created_message_ = 0;
    bool exiting_ = false;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\PinProxyTray");
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    TrayApp app;
    int result = app.run(instance);
    CloseHandle(mutex);
    return result;
}
