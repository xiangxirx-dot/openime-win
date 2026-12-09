#pragma once
// shlobj.h 替身：皮肤解析只用 SHGetKnownFolderPath(FOLDERID_LocalAppData) 找 active.openime-skin。
// 非 Windows 上映射到 ~/Library/Application Support（macOS）或 $XDG_DATA_HOME（Linux），
// 和输入法其它数据放在同一处。
#include "windows.h"

#include <cstdlib>
#include <cwchar>
#include <string>

struct OPENIME_KNOWNFOLDERID { int id; };
using REFKNOWNFOLDERID = const OPENIME_KNOWNFOLDERID&;
inline constexpr OPENIME_KNOWNFOLDERID FOLDERID_LocalAppData{1};

inline HRESULT SHGetKnownFolderPath(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR* path) {
    if (!path) return -1;
    *path = nullptr;
    const char* home = std::getenv("HOME");
    std::string base;
#ifdef __APPLE__
    base = std::string(home ? home : "/tmp") + "/Library/Application Support";
#else
    const char* data = std::getenv("XDG_DATA_HOME");
    base = data && *data ? std::string(data) : std::string(home ? home : "/tmp") + "/.local/share";
#endif
    const std::wstring wide = openime_compat::decode_utf8(base);
    auto* out = static_cast<wchar_t*>(std::malloc((wide.size() + 1) * sizeof(wchar_t)));
    if (!out) return -1;
    std::wmemcpy(out, wide.c_str(), wide.size() + 1);
    *path = out;
    return S_OK;
}

inline void CoTaskMemFree(void* memory) { std::free(memory); }
