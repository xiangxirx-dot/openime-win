#pragma once
// macOS / Linux 上的 windows.h 替身。
//
// 目的只有一个：让 App/src/engine.cpp 保持单一来源、原样编译。引擎里真正用到 Win32 的
// 地方不多——UTF-8 与 wstring 互转、取环境变量、毫秒计数、找模块目录、读整份文件、以及
// 词频学习用的注册表。注册表一律返回"没有这个键"，非 Windows 版的词典学习退回
// phrases.txt 那条路（读写都由真正的文件句柄完成）。

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using DWORD = unsigned long;
using LONG = long;
using HKEY = void*;
using HANDLE = void*;
using HMODULE = void*;
using BYTE = unsigned char;
#ifndef __OBJC__
using BOOL = int;   // Objective-C 自己有 BOOL（signed char / bool），.mm 里引这个头时让给它
#endif
using ULONGLONG = unsigned long long;
using LPCWSTR = const wchar_t*;
using LPWSTR = wchar_t*;

struct LARGE_INTEGER {
    union {
        struct { DWORD LowPart; LONG HighPart; };
        long long QuadPart;
    };
};
using PLARGE_INTEGER = LARGE_INTEGER*;

#ifndef FALSE
#define FALSE 0
#endif
#ifndef TRUE
#define TRUE 1
#endif

#define CP_UTF8 65001
#define MAX_PATH 260
#define ERROR_SUCCESS 0L
#define ERROR_FILE_NOT_FOUND 2L
#define ERROR_MORE_DATA 234L
#define ERROR_ALREADY_EXISTS 183L
#define HKEY_CURRENT_USER ((HKEY) nullptr)
#define KEY_QUERY_VALUE 0x0001
#define KEY_SET_VALUE 0x0002
#define KEY_READ 0x00020019
#define REG_DWORD 4
#define REG_SZ 1
#define RRF_RT_REG_DWORD 0x00000010
#define RRF_RT_REG_SZ 0x00000002
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

#define GENERIC_READ 0x80000000L
#define FILE_SHARE_READ 0x00000001
#define FILE_SHARE_WRITE 0x00000002
#define FILE_SHARE_DELETE 0x00000004
#define OPEN_EXISTING 3
#define FILE_ATTRIBUTE_NORMAL 0x00000080
#define FILE_FLAG_SEQUENTIAL_SCAN 0x08000000

#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 0x00000004
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 0x00000002

#define WAIT_OBJECT_0 0x00000000L
#define WAIT_ABANDONED 0x00000080L
#define WAIT_TIMEOUT 0x00000102L
#define WAIT_FAILED 0xFFFFFFFFL

namespace openime_compat {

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

inline unsigned long long GetTickCount64() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<unsigned long long>(now.tv_sec) * 1000ull +
           static_cast<unsigned long long>(now.tv_nsec) / 1000000ull;
}

inline DWORD GetTickCount() { return static_cast<DWORD>(GetTickCount64()); }

inline int QueryPerformanceFrequency(LARGE_INTEGER* freq) {
    freq->QuadPart = 1000000000LL;
    return 1;
}

inline int QueryPerformanceCounter(LARGE_INTEGER* counter) {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    counter->QuadPart = static_cast<long long>(now.tv_sec) * 1000000000LL + now.tv_nsec;
    return 1;
}

inline void Sleep(DWORD milliseconds) { usleep(static_cast<useconds_t>(milliseconds) * 1000u); }

// 模块目录：宿主是 .inputmethod 包，这里交给 OPENIME_MODULE_PATH；没设就用家目录。
inline int GetModuleHandleExW(DWORD, const wchar_t*, HMODULE* module) {
    if (module) *module = reinterpret_cast<HMODULE>(static_cast<intptr_t>(1));
    return 1;
}

inline DWORD GetModuleFileNameW(HMODULE, wchar_t* buffer, DWORD capacity) {
    const char* value = std::getenv("OPENIME_MODULE_PATH");
    std::string fallback;
    if (!value || !*value) {
        const char* home = std::getenv("HOME");
        fallback = std::string(home ? home : "/tmp") + "/Library/Application Support/OpenIME/OpenIME";
        value = fallback.c_str();
    }
    const std::wstring wide = openime_compat::decode_utf8(value);
    const DWORD needed = static_cast<DWORD>(wide.size() + 1);
    if (!buffer || capacity == 0) return needed;
    const DWORD copy = needed < capacity ? needed : capacity;
    std::memcpy(buffer, wide.c_str(), copy * sizeof(wchar_t));
    buffer[copy - 1] = L'\0';
    return copy - 1;
}

// 互斥量：引擎只用来保护 phrases.txt 的读改写，进程内串行化就够了。
inline HANDLE CreateMutexW(void*, int, const wchar_t*) {
    return reinterpret_cast<HANDLE>(static_cast<intptr_t>(2));
}
inline DWORD WaitForSingleObject(HANDLE, DWORD) { return WAIT_OBJECT_0; }
inline int ReleaseMutex(HANDLE) { return 1; }

// 极简文件句柄：引擎只读整份文件（phrases.txt / base-phrases.txt），一个 fd 够用。
struct OpenFileSlot {
    uint32_t magic;      // 区分真正的句柄与 CreateMutexW 那种伪句柄
    int fd;
    long long size;
};
constexpr uint32_t kFileMagic = 0x4F494D45u;   // "OIME"

inline HANDLE CreateFileW(const char* path, DWORD, DWORD, void*, DWORD, DWORD, HANDLE) {
    if (!path || !*path) return INVALID_HANDLE_VALUE;
    const int fd = ::open(path, O_RDONLY);
    if (fd < 0) return INVALID_HANDLE_VALUE;
    auto* slot = new OpenFileSlot{kFileMagic, fd, 0};
    struct stat info {};
    if (::fstat(fd, &info) == 0) slot->size = static_cast<long long>(info.st_size);
    return static_cast<HANDLE>(slot);
}

inline HANDLE CreateFileW(const wchar_t* path, DWORD access, DWORD share, void* security, DWORD disposition,
                          DWORD flags, HANDLE existing) {
    const std::string narrow = openime_compat::encode_utf8(path ? path : L"");
    return CreateFileW(narrow.c_str(), access, share, security, disposition, flags, existing);
}

inline int ReadFile(HANDLE handle, void* buffer, DWORD bytes, DWORD* read, void*) {
    if (!handle || handle == INVALID_HANDLE_VALUE) return 0;
    if (reinterpret_cast<intptr_t>(handle) < 4096) return 0;          // 伪句柄
    auto* slot = static_cast<OpenFileSlot*>(handle);
    if (slot->magic != kFileMagic) return 0;
    const ssize_t got = ::read(slot->fd, buffer, bytes);
    if (got < 0) return 0;
    if (read) *read = static_cast<DWORD>(got);
    return 1;
}

inline DWORD GetFileSize(HANDLE handle, DWORD*) {
    if (!handle || handle == INVALID_HANDLE_VALUE || reinterpret_cast<intptr_t>(handle) < 4096) return 0;
    auto* slot = static_cast<OpenFileSlot*>(handle);
    return slot->magic == kFileMagic ? static_cast<DWORD>(slot->size) : 0;
}

inline int GetFileSizeEx(HANDLE handle, LARGE_INTEGER* size) {
    if (!handle || handle == INVALID_HANDLE_VALUE || !size) return 0;
    if (reinterpret_cast<intptr_t>(handle) < 4096) return 0;
    auto* slot = static_cast<OpenFileSlot*>(handle);
    if (slot->magic != kFileMagic) return 0;
    size->QuadPart = slot->size;
    return 1;
}

inline int CloseHandle(HANDLE handle) {
    if (!handle || handle == INVALID_HANDLE_VALUE) return 1;
    if (reinterpret_cast<intptr_t>(handle) < 4096) return 0;          // 伪句柄不关
    auto* slot = static_cast<OpenFileSlot*>(handle);
    if (slot->magic != kFileMagic) return 0;
    ::close(slot->fd);
    delete slot;
    return 1;
}

// 词频学习在非 Windows 上走 phrases.txt，不碰注册表：一律当作"没有这个键"。
inline LONG RegOpenKeyExW(HKEY, const wchar_t*, DWORD, DWORD, HKEY*) { return ERROR_FILE_NOT_FOUND; }
inline LONG RegCloseKey(HKEY) { return ERROR_SUCCESS; }
inline LONG RegQueryValueExW(HKEY, const wchar_t*, DWORD*, DWORD*, unsigned char*, DWORD*) {
    return ERROR_FILE_NOT_FOUND;
}
inline LONG RegGetValueW(HKEY, const wchar_t*, const wchar_t*, DWORD, DWORD*, void*, DWORD*) {
    return ERROR_FILE_NOT_FOUND;
}
inline LONG RegCreateKeyExW(HKEY, const wchar_t*, DWORD, const wchar_t*, DWORD, DWORD, void*, HKEY*, DWORD*) {
    return ERROR_FILE_NOT_FOUND;
}
inline LONG RegSetValueExW(HKEY, const wchar_t*, DWORD, DWORD, const unsigned char*, DWORD) {
    return ERROR_FILE_NOT_FOUND;
}

// ---- 皮肤解析（App/src/candidate_skin.*）用到的 GDI 颜色类型 ----
// COLORREF 的内存布局和 Windows 一致：0x00BBGGRR。
using COLORREF = DWORD;
using HRESULT = long;
using PWSTR = wchar_t*;
#ifndef RGB
#define RGB(r, g, b) ((COLORREF)(((BYTE)(r) | ((DWORD)((BYTE)(g)) << 8)) | (((DWORD)(BYTE)(b)) << 16)))
#endif
#define GetRValue(rgb) ((BYTE)(rgb))
#define GetGValue(rgb) ((BYTE)(((DWORD)(rgb)) >> 8))
#define GetBValue(rgb) ((BYTE)(((DWORD)(rgb)) >> 16))
#define CLR_INVALID 0xFFFFFFFF
#ifndef S_OK
#define S_OK ((HRESULT)0L)
#endif
#ifndef FAILED
#define FAILED(hr) (((HRESULT)(hr)) < 0)
#endif
#ifndef SUCCEEDED
#define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#endif
inline int MulDiv(int number, int numerator, int denominator) {
    if (denominator == 0) return -1;
    const long long product = static_cast<long long>(number) * numerator;
    // 与 Win32 一致：四舍五入（远离零）
    const long long half = (denominator > 0 ? denominator : -denominator) / 2;
    const long long adjusted = (product >= 0) == (denominator > 0) ? product + half : product - half;
    return static_cast<int>(adjusted / denominator);
}
#ifndef ARRAYSIZE
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
