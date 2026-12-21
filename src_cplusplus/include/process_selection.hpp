#pragma once

#include "common.hpp"

namespace pinproxy {

// A dialog owns one draft. Searching and refreshing never change the saved rules.
class ProcessSelection {
public:
    explicit ProcessSelection(const std::set<std::wstring>& saved) {
        for (const auto& name : saved) select(name, true);
    }

    void refresh(const std::vector<RunningProcess>& processes) {
        running_.clear();
        for (const auto& process : processes) {
            if (is_direct_process(process.name)) continue;
            auto& row = running_[to_lower(process.name)];
            row.name = process.name;
            row.count += process.count;
        }
    }

    bool add(const std::wstring& input, std::wstring& error) {
        std::set<std::wstring> names;
        if (!parse_process_selection(input, names, error)) return false;
        if (names.empty()) {
            error = L"请输入至少一个程序文件名。";
            return false;
        }
        for (const auto& name : names) select(name, true);
        return true;
    }

    void select(const std::wstring& name, bool checked) {
        auto key = to_lower(name);
        if (checked) selected_.try_emplace(key, name);
        else selected_.erase(key);
    }

    void clear() { selected_.clear(); }
    size_t count() const { return selected_.size(); }
    bool selected(const std::wstring& name) const { return selected_.contains(to_lower(name)); }

    std::set<std::wstring> names() const {
        std::set<std::wstring> result;
        for (const auto& [key, name] : selected_) result.insert(name);
        return result;
    }

    std::vector<RunningProcess> rows(const std::wstring& query, bool selected_only) const {
        auto filter = to_lower(trim(query));
        std::vector<RunningProcess> result;
        for (const auto& [key, name] : selected_) {
            if (key.find(filter) == std::wstring::npos) continue;
            auto it = running_.find(key);
            result.push_back({name, it == running_.end() ? 0 : it->second.count});
        }
        if (!selected_only) {
            for (const auto& [key, row] : running_) {
                if (!selected_.contains(key) && key.find(filter) != std::wstring::npos) result.push_back(row);
            }
        }
        return result;
    }

private:
    std::map<std::wstring, std::wstring> selected_;
    std::map<std::wstring, RunningProcess> running_;
};

} // namespace pinproxy
