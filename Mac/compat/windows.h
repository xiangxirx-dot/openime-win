#pragma once
// macOS 上的 windows.h 替身。
//
// 目的只有一个：让 App/src/engine.cpp 保持单一来源、原样编译。引擎里真正用到 Win32
// 的地方很少——UTF-8 与 wstring 互转、取环境变量、拿一个毫秒计数、以及词频学习用的
// 注册表（mac 上这版先不实现，退回 phrases.txt 那条路）。
//
// 编译时把 Mac/compat 放在 include 路径最前面，`#include <windows.h>` 就会命中这里。

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

using DWORD = unsigned long;
using LONG = long;
using HKEY = void*;
using HANDLE = void*;
using LPCWSTR = const wchar_t*;
using LPWSTR = wchar_t*;

#define CP_UTF8 65001
#define MAX_PATH 260
#define ERROR_SUCCESS 0L
#define ERROR_FILE_NOT_FOUND 2L
#define ERROR_MORE_DATA 234L
#define HKEY_CURRENT_USER ((HKEY) nullptr)
#define KEY_QUERY_VALUE 0x0001
#define KEY_READ 0x00020019
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

namespace openime_compat {

// UTF-8 -> UTF-32（mac 上 wchar_t 是 32 位，正好一对一）
inline std::wstring decode_utf8(const std::string& text) {
    std::wstring out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        uint32_t point = 0;
        size_t extra = 0;
        if (lead < 0x80) { point = lead; }
        else if ((lead & 0xE0) == 0xC0) { point = lead & 0x1F; extra = 1; }
        else if ((lead & 0xF0) == 0xE0) { point = lead & 0x0F; extra = 2; }
        else if ((lead & 0xF8) == 0xF0) { point = lead & 0x07; extra = 3; }
        else { ++i; continue; }             // 非法首字节：丢掉，别把整条路径搞成空
        if (i + extra >= text.size()) break;
        for (size_t k = 1; k <= extra; ++k) {
            const unsigned char cont = static_cast<unsigned char>(text[i + k]);
            if ((cont & 0xC0) != 0x80) { point = 0xFFFD; break; }
            point = (point << 6) | (cont & 0x3F);
        }
        i += extra + 1;
        out.push_back(static_cast<wchar_t>(point));
    }
    return out;
}

inline std::string encode_utf8(const std::wstring& text) {
    std::string out;
    out.reserve(text.size() * 3);
    for (wchar_t ch : text) {
        uint32_t point = static_cast<uint32_t>(ch);
        if (point < 0x80) {
            out.push_back(static_cast<char>(point));
        } else if (point < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (point >> 6)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
        } else if (point < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (point >> 12)));
            out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (point >> 18)));
            out.push_back(static_cast<char>(0x80 | ((point >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
        }
    }
    return out;
}

}  // namespace openime_compat

inline int MultiByteToWideChar(unsigned, DWORD, const char* input, int length, wchar_t* output, int capacity) {
    if (!input || length <= 0) return 0;
    const std::wstring wide = openime_compat::decode_utf8(std::string(input, static_cast<size_t>(length)));
    if (!output || capacity <= 0) return static_cast<int>(wide.size());
    const int copy = static_cast<int>(wide.size()) < capacity ? static_cast<int>(wide.size()) : capacity;
    std::memcpy(output, wide.data(), static_cast<size_t>(copy) * sizeof(wchar_t));
    return copy;
}

inline int WideCharToMultiByte(unsigned, DWORD, const wchar_t* input, int length, char* output, int capacity,
                               const char*, int*) {
    if (!input || length <= 0) return 0;
    const std::string narrow = openime_compat::encode_utf8(std::wstring(input, static_cast<size_t>(length)));
    if (!output || capacity <= 0) return static_cast<int>(narrow.size());
    const int copy = static_cast<int>(narrow.size()) < capacity ? static_cast<int>(narrow.size()) : capacity;
    std::memcpy(output, narrow.data(), static_cast<size_t>(copy));
    return copy;
}

inline DWORD GetEnvironmentVariableW(const wchar_t* name, wchar_t* buffer, DWORD capacity) {
    const std::string key = openime_compat::encode_utf8(name ? name : L"");
    const char* value = std::getenv(key.c_str());
    if (!value) return 0;
    const std::wstring wide = openime_compat::decode_utf8(value);
    const DWORD needed = static_cast<DWORD>(wide.size() + 1);
    if (!buffer || capacity == 0) return needed;
    if (needed > capacity) return needed;      // 与 Win32 一致：空间不足返回所需长度
    std::memcpy(buffer, wide.c_str(), needed * sizeof(wchar_t));
    return static_cast<DWORD>(wide.size());
}

inline DWORD GetTickCount() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<DWORD>(static_cast<uint64_t>(now.tv_sec) * 1000u + static_cast<uint64_t>(now.tv_nsec) / 1000000u);
}

// 词频学习在 mac 这版走 phrases.txt，不碰注册表：一律当作“没有这个键”。
inline LONG RegOpenKeyExW(HKEY, const wchar_t*, DWORD, DWORD, HKEY*) { return ERROR_FILE_NOT_FOUND; }
inline LONG RegCloseKey(HKEY) { return ERROR_SUCCESS; }
inline LONG RegQueryValueExW(HKEY, const wchar_t*, DWORD*, DWORD*, unsigned char*, DWORD*) {
    return ERROR_FILE_NOT_FOUND;
}
inline LONG RegSetValueExW(HKEY, const wchar_t*, DWORD, DWORD, const unsigned char*, DWORD) {
    return ERROR_FILE_NOT_FOUND;
}

inline HANDLE CreateFileW(const wchar_t*, DWORD, DWORD, void*, DWORD, DWORD, HANDLE) { return INVALID_HANDLE_VALUE; }
inline int ReadFile(HANDLE, void*, DWORD, DWORD*, void*) { return 0; }
inline DWORD GetFileSize(HANDLE, DWORD*) { return 0; }
inline int CloseHandle(HANDLE) { return 1; }
