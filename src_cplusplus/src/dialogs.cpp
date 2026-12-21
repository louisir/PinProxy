#include "dialogs.hpp"
#include "process_selection.hpp"
#include "../resources/resource.h"

#include <commctrl.h>

namespace pinproxy {
namespace {

std::wstring field(HWND dialog, int id) {
    auto edit = GetDlgItem(dialog, id);
    std::wstring value(GetWindowTextLengthW(edit) + 1, L'\0');
    int length = GetWindowTextW(edit, value.data(), static_cast<int>(value.size()));
    value.resize(length);
    return value;
}

struct Input {
    const wchar_t* label;
    std::wstring value;

    static INT_PTR CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, DWLP_USER, lp);
            auto input = reinterpret_cast<Input*>(lp);
            SetDlgItemTextW(hwnd, IDC_LABEL, input->label);
            SetDlgItemTextW(hwnd, IDC_INPUT, input->value.c_str());
            return TRUE;
        }
        if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
            auto input = reinterpret_cast<Input*>(GetWindowLongPtrW(hwnd, DWLP_USER));
            if (LOWORD(wp) == IDOK) input->value = trim(field(hwnd, IDC_INPUT));
            EndDialog(hwnd, LOWORD(wp));
            return TRUE;
        }
        return FALSE;
    }
};

struct ProcessDialog {
    ProcessSelection draft;
    HWND dialog{};
    HWND list{};
    bool rendering = false;
    std::vector<RunningProcess> visible;

    static INT_PTR CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, DWLP_USER, lp);
            reinterpret_cast<ProcessDialog*>(lp)->init(hwnd);
            return TRUE;
        }
        auto self = reinterpret_cast<ProcessDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        if (!self) return FALSE;
        if (msg == WM_COMMAND) return self->command(LOWORD(wp), HIWORD(wp));
        if (msg == WM_NOTIFY && !self->rendering) {
            auto header = reinterpret_cast<NMHDR*>(lp);
            if (header->idFrom == IDC_LIST && header->code == LVN_ITEMCHANGED) {
                self->on_change(*reinterpret_cast<NMLISTVIEW*>(lp));
            }
        }
        if (msg == WM_APP + 1) self->render();
        return FALSE;
    }

    void init(HWND hwnd) {
        dialog = hwnd;
        list = GetDlgItem(dialog, IDC_LIST);
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        RECT rect{};
        GetClientRect(list, &rect);
        const int width = rect.right - GetSystemMetrics(SM_CXVSCROLL);
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.pszText = const_cast<wchar_t*>(L"进程名");
        column.cx = width * 3 / 4;
        ListView_InsertColumn(list, 0, &column);
        column.pszText = const_cast<wchar_t*>(L"运行状态");
        column.cx = width / 4;
        ListView_InsertColumn(list, 1, &column);
        draft.refresh(enumerate_running_processes());
        render();
    }

    bool selected_only() const { return IsDlgButtonChecked(dialog, IDC_SELECTED_ONLY) == BST_CHECKED; }

    void update_count() const {
        auto label = L"已选 " + std::to_wstring(draft.count()) + L" 个进程名";
        SetDlgItemTextW(dialog, IDC_COUNT, label.c_str());
        EnableWindow(GetDlgItem(dialog, IDC_CLEAR), draft.count() != 0);
    }

    void render() {
        if (!list) return;
        rendering = true;
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list);
        visible = draft.rows(field(dialog, IDC_SEARCH), selected_only());
        for (auto& row : visible) {
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = ListView_GetItemCount(list);
            item.pszText = row.name.data();
            int index = ListView_InsertItem(list, &item);
            if (index < 0) break;
            auto status = row.count ? std::to_wstring(row.count) + L" 个实例" : std::wstring(L"未运行");
            ListView_SetItemText(list, index, 1, status.data());
            ListView_SetCheckState(list, index, draft.selected(row.name));
        }
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, nullptr, TRUE);
        update_count();
        rendering = false;
    }

    void on_change(const NMLISTVIEW& event) {
        if (!(event.uChanged & LVIF_STATE) || !((event.uOldState ^ event.uNewState) & LVIS_STATEIMAGEMASK) ||
            static_cast<size_t>(event.iItem) >= visible.size()) return;
        const bool checked = (event.uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
        draft.select(visible[event.iItem].name, checked);
        update_count();
        // Rebuild after the notification returns, so the control can finish its state change.
        if (selected_only() && !checked) PostMessageW(dialog, WM_APP + 1, 0, 0);
    }

    bool add_manual() {
        std::wstring error;
        if (!draft.add(field(dialog, IDC_MANUAL), error)) {
            MessageBoxW(dialog, error.c_str(), L"PinProxy", MB_ICONWARNING);
            SetFocus(GetDlgItem(dialog, IDC_MANUAL));
            return false;
        }
        SetDlgItemTextW(dialog, IDC_MANUAL, L"");
        SetDlgItemTextW(dialog, IDC_SEARCH, L"");
        render();
        return true;
    }

    INT_PTR command(WORD id, WORD notification) {
        switch (id) {
        case IDC_SEARCH:
            if (notification == EN_CHANGE) render();
            break;
        case IDC_REFRESH:
            draft.refresh(enumerate_running_processes());
            render();
            break;
        case IDC_SELECTED_ONLY:
            render();
            break;
        case IDC_CLEAR:
            draft.clear();
            SetDlgItemTextW(dialog, IDC_MANUAL, L"");
            render();
            break;
        case IDC_ADD:
            add_manual();
            break;
        case IDOK:
            // Enter in the manual field adds to the draft, without applying all changes.
            if (GetFocus() == GetDlgItem(dialog, IDC_MANUAL)) {
                add_manual();
                break;
            }
            if (!trim(field(dialog, IDC_MANUAL)).empty() && !add_manual()) break;
            EndDialog(dialog, IDOK);
            break;
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            break;
        default:
            return FALSE;
        }
        return TRUE;
    }
};

} // namespace

std::optional<std::wstring> prompt(HWND owner, const wchar_t* label, const std::wstring& initial) {
    Input input{label, initial};
    auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_INPUT), owner,
        Input::proc, reinterpret_cast<LPARAM>(&input));
    if (result == IDOK) return input.value;
    if (result == -1) MessageBoxW(owner, L"无法打开设置窗口。", L"PinProxy", MB_ICONERROR);
    return std::nullopt;
}

std::optional<std::set<std::wstring>> choose_processes(HWND owner, const std::set<std::wstring>& saved) {
    ProcessDialog dialog{ProcessSelection(saved)};
    auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_PROCESSES), owner,
        ProcessDialog::proc, reinterpret_cast<LPARAM>(&dialog));
    if (result == IDOK) return dialog.draft.names();
    if (result == -1) MessageBoxW(owner, L"无法打开进程列表。", L"PinProxy", MB_ICONERROR);
    return std::nullopt;
}

} // namespace pinproxy
