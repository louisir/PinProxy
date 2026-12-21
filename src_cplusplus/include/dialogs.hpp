#pragma once

#include "common.hpp"

namespace pinproxy {

std::optional<std::wstring> prompt(HWND owner, const wchar_t* label, const std::wstring& initial);
std::optional<std::set<std::wstring>> choose_processes(HWND owner, const std::set<std::wstring>& saved);

} // namespace pinproxy
