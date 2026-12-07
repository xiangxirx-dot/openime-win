// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <windows.h>
#include <algorithm>
#include <string>
#include <vector>

namespace openime::skins {
inline constexpr wchar_t settings[] = L"Software\\XiangLocalPinyinSettings";
inline constexpr wchar_t history_value[] = L"recentSkins";
inline constexpr wchar_t seen_value[] = L"seenSkinPaths";
inline constexpr wchar_t libraries_value[] = L"skinLibraries";
inline constexpr size_t history_limit = 3;

struct Entry {
    std::wstring path;
    std::wstring label;
};

inline std::vector<std::wstring> read_list(const wchar_t* key) {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, settings, key, RRF_RT_REG_MULTI_SZ,
            nullptr, nullptr, &size) != ERROR_SUCCESS || size > 1048576) return {};
    std::vector<wchar_t> data(size / sizeof(wchar_t) + 2);
    if (RegGetValueW(HKEY_CURRENT_USER, settings, key, RRF_RT_REG_MULTI_SZ,
            nullptr, data.data(), &size) != ERROR_SUCCESS) return {};
    std::vector<std::wstring> values;
    for (const wchar_t* cursor = data.data(); *cursor; cursor += values.back().size() + 1)
        values.emplace_back(cursor);
    return values;
}

inline void write_list(const wchar_t* key, const std::vector<std::wstring>& values) {
    std::wstring data;
    for (const auto& value : values) data.append(value).push_back(L'\0');
    if (data.empty()) data.push_back(L'\0');
    RegSetKeyValueW(HKEY_CURRENT_USER, settings, key, REG_MULTI_SZ,
        data.c_str(), static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
}

inline std::wstring normalized_path(const std::wstring& path) {
    wchar_t full[MAX_PATH]{};
    const DWORD length = GetFullPathNameW(path.c_str(), ARRAYSIZE(full), full, nullptr);
    return length && length < ARRAYSIZE(full) ? std::wstring(full, length) : path;
}

inline bool same_path(const std::wstring& left, const std::wstring& right) {
    return _wcsicmp(left.c_str(), right.c_str()) == 0;
}

inline std::vector<Entry> recent() {
    const auto values = read_list(history_value);
    std::vector<Entry> result;
    for (size_t i = 0; i + 1 < values.size() && result.size() < history_limit; i += 2) {
        const DWORD attributes = GetFileAttributesW(values[i].c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
            result.push_back({normalized_path(values[i]), values[i + 1]});
    }
    return result;
}

inline void remember(const Entry& skin) {
    const auto path = normalized_path(skin.path);
    auto entries = recent();
    std::erase_if(entries, [&path](const Entry& old) { return same_path(old.path, path); });
    entries.insert(entries.begin(), {path, skin.label});
    if (entries.size() > history_limit) entries.resize(history_limit);
    std::vector<std::wstring> values;
    for (const auto& entry : entries) {
        values.push_back(entry.path);
        values.push_back(entry.label);
    }
    write_list(history_value, values);
    auto seen = read_list(seen_value);
    if (std::none_of(seen.begin(), seen.end(), [&path](const auto& old) { return same_path(old, path); })) {
        seen.push_back(path);
        write_list(seen_value, seen);
    }
}

inline Entry next_new(const std::wstring& active, const std::vector<Entry>& history) {
    auto dirs = read_list(libraries_value);
    const auto slash = active.find_last_of(L'\\');
    if (slash != std::wstring::npos) {
        dirs.push_back(active.substr(0, slash));
        dirs.push_back(active.substr(0, slash) + L"\\skins");
    }
    const auto seen = read_list(seen_value);
    Entry next;
    FILETIME earliest{};
    for (const auto& dir : dirs) {
        WIN32_FIND_DATAW file{};
        const HANDLE scan = FindFirstFileW((dir + L"\\*.openime-skin").c_str(), &file);
        if (scan == INVALID_HANDLE_VALUE) continue;
        do {
            if (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY
                || !_wcsicmp(file.cFileName, L"active.openime-skin")) continue;
            auto path = normalized_path(dir + L"\\" + file.cFileName);
            if (std::any_of(seen.begin(), seen.end(), [&path](const auto& old) { return same_path(old, path); })
                || std::any_of(history.begin(), history.end(), [&path](const auto& old) { return same_path(old.path, path); }))
                continue;
            const auto order = CompareFileTime(&file.ftCreationTime, &earliest);
            if (!next.path.empty() && (order > 0 || (order == 0 && _wcsicmp(path.c_str(), next.path.c_str()) >= 0)))
                continue;
            std::wstring label(file.cFileName);
            label.erase(label.find_last_of(L'.'));
            next = {std::move(path), std::move(label)};
            earliest = file.ftCreationTime;
        } while (FindNextFileW(scan, &file));
        FindClose(scan);
    }
    return next;
}

inline bool apply(const Entry& skin, const std::wstring& active) {
    if (active.empty()) return false;
    const auto slash = active.find_last_of(L'\\');
    if (slash == std::wstring::npos) return false;
    const auto directory = active.substr(0, slash);
    CreateDirectoryW(directory.c_str(), nullptr);
    wchar_t pending[MAX_PATH]{};
    if (!GetTempFileNameW(directory.c_str(), L"ime", 0, pending)) return false;
    const bool applied = CopyFileW(skin.path.c_str(), pending, FALSE)
        && MoveFileExW(pending, active.c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!applied) {
        DeleteFileW(pending);
        return false;
    }
    RegSetKeyValueW(HKEY_CURRENT_USER, settings, L"skin", REG_SZ, skin.label.c_str(),
        static_cast<DWORD>((skin.label.size() + 1) * sizeof(wchar_t)));
    remember(skin);
    return true;
}
}
