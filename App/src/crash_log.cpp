// SPDX-License-Identifier: GPL-3.0-or-later
#include "crash_log.h"
#include "version.h"

#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// 这里的代码在「进程正在出事」时运行：堆可能已经坏了、锁可能被别的线程攥着。
// 所以整条记录路径不 new、不用 std::string、不用 CRT 的 FILE*，只用栈上的缓冲和 Win32 文件 API。
namespace crash {
namespace {

constexpr LONG kMaxPerProcess = 3;          // 同一个进程连环出事时只留前几条，免得刷屏
constexpr LONGLONG kMaxBytes = 256 * 1024;  // 超过就把旧的挪成 crash.old.log
constexpr int kMaxFrames = 32;

HMODULE g_module = nullptr;
uintptr_t g_base = 0;
uintptr_t g_end = 0;
PVOID g_handler = nullptr;
wchar_t g_folder[MAX_PATH] = {};
char g_host[MAX_PATH] = {};
char g_os[64] = {};
char g_renderer[192] = {};
DWORD g_stamp = 0;  // PE 时间戳 + 映像大小：配对 PDB 用
DWORD g_image = 0;
volatile LONG g_written = 0;
volatile LONG g_purecall = 0;
thread_local bool t_busy = false;

bool ours(uintptr_t pc) { return pc >= g_base && pc < g_end; }

void utf8(const wchar_t* text, char* out, int size) {
    if (!WideCharToMultiByte(CP_UTF8, 0, text, -1, out, size, nullptr, nullptr)) out[0] = 0;
}

const wchar_t* base_name(const wchar_t* path) {
    const wchar_t* name = path;
    for (const wchar_t* p = path; *p; ++p) if (*p == L'\\' || *p == L'/') name = p + 1;
    return name;
}

struct Text {
    char data[8192];
    int used = 0;
    void add(const char* format, ...) {
        if (used >= static_cast<int>(sizeof(data)) - 1) return;
        va_list args;
        va_start(args, format);
        const int n = _vsnprintf_s(data + used, sizeof(data) - used, _TRUNCATE, format, args);
        va_end(args);
        used = n < 0 ? static_cast<int>(sizeof(data)) - 1 : used + n;
    }
};

// 「LocalPinyin.dll+0x1a2b3」：系统 DLL 也写模块名，方便看出是不是传错参数给了别人。
void describe(Text& text, uintptr_t pc) {
    if (ours(pc)) {
        text.add("LocalPinyin.dll+0x%llx", static_cast<unsigned long long>(pc - g_base));
        return;
    }
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH] = {};
    char name[MAX_PATH] = {};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(pc), &module)
        && GetModuleFileNameW(module, path, MAX_PATH)) {
        utf8(base_name(path), name, sizeof(name));
        text.add("%s+0x%llx", name, static_cast<unsigned long long>(pc - reinterpret_cast<uintptr_t>(module)));
    } else {
        text.add("0x%llx", static_cast<unsigned long long>(pc));
    }
}

// 从异常现场的寄存器往回走栈。x64 的每个非叶函数都有展开信息，系统自己派发异常也是这么走的。
int walk(const CONTEXT& start, uintptr_t* frames, int limit) {
    int count = 0;
#if defined(_M_X64)
    CONTEXT context = start;
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    while (count < limit) {
        frames[count++] = context.Rip;
        DWORD64 image = 0;
        PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
        const DWORD64 before = context.Rsp;
        if (function) {
            void* handler_data = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context,
                &handler_data, &establisher, nullptr);
        } else {
            // 叶函数，或者 call 了个野指针（Rip 是垃圾）：返回地址就在栈顶。
            if (context.Rsp < low || context.Rsp + sizeof(DWORD64) > high) break;
            context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
            context.Rsp += sizeof(DWORD64);
        }
        if (!context.Rip || context.Rsp <= before || context.Rsp < low || context.Rsp >= high) break;
    }
#else
    (void)start;
    count = static_cast<int>(RtlCaptureStackBackTrace(0, static_cast<DWORD>(limit),
        reinterpret_cast<void**>(frames), nullptr));
#endif
    return count;
}

const char* code_name(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "ACCESS_VIOLATION";
    case EXCEPTION_IN_PAGE_ERROR: return "IN_PAGE_ERROR";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_PRIV_INSTRUCTION: return "PRIV_INSTRUCTION";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_INT_OVERFLOW: return "INT_OVERFLOW";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "DATATYPE_MISALIGNMENT";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "NONCONTINUABLE_EXCEPTION";
    default: return nullptr;
    }
}

void header(Text& text, const char* kind) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    text.add("=== %04u-%02u-%02u %02u:%02u:%02u  %s\r\n", now.wYear, now.wMonth, now.wDay,
        now.wHour, now.wMinute, now.wSecond, kind);
    text.add("openime: %s  build %08lx-%lx\r\n", OPENIME_VERSION_UTF8, g_stamp, g_image);
    text.add("host: %s  pid %lu  tid %lu\r\n", g_host, GetCurrentProcessId(), GetCurrentThreadId());
    text.add("os: %s\r\n", g_os);
    if (g_renderer[0]) text.add("renderer: %s\r\n", g_renderer);
}

void stack(Text& text, const uintptr_t* frames, int count) {
    text.add("stack:\r\n");
    for (int i = 0; i < count; ++i) {
        text.add("  %2d  ", i);
        describe(text, frames[i]);
        text.add("\r\n");
    }
}

void save(const Text& text) {
    if (InterlockedIncrement(&g_written) > kMaxPerProcess) return;
    if (!g_folder[0]) return;
    CreateDirectoryW(g_folder, nullptr);
    wchar_t path[MAX_PATH + 32] = {};
    wchar_t old[MAX_PATH + 32] = {};
    if (swprintf_s(path, L"%s\\crash.log", g_folder) < 0) return;
    if (swprintf_s(old, L"%s\\crash.old.log", g_folder) < 0) return;
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &info)
        && (static_cast<LONGLONG>(info.nFileSizeHigh) << 32 | info.nFileSizeLow) > kMaxBytes) {
        MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
    }
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD done = 0;
    WriteFile(file, text.data, static_cast<DWORD>(text.used), &done, nullptr);
    WriteFile(file, "\r\n", 2, &done, nullptr);
    CloseHandle(file);
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    const char* name = code_name(record->ExceptionCode);
    // 栈溢出时剩下的栈连记日志都不够用，只能放过；C++ 异常（0xE06D7363）多半被自己接住了，也不记。
    if (!name || t_busy || g_written >= kMaxPerProcess) return EXCEPTION_CONTINUE_SEARCH;
    t_busy = true;

    uintptr_t frames[kMaxFrames];
    const int count = walk(*info->ContextRecord, frames, kMaxFrames);
    const uintptr_t pc = reinterpret_cast<uintptr_t>(record->ExceptionAddress);
    bool involved = ours(pc);
    // 故障在别的模块里、但上面几层是我们调进去的（比如给 GDI/D2D 传了坏指针）：也记，但标出来，
    // 因为那个模块有可能自己接住它，不一定真的崩了。
    for (int i = 0; !involved && i < count && i < 16; ++i) involved = ours(frames[i]);
    if (involved) {
        Text text;
        header(text, ours(pc) ? "crash in OpenIME" : "fault under OpenIME (may be handled)");
        text.add("exception: 0x%08lx %s", record->ExceptionCode, name);
        if ((record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR)
            && record->NumberParameters >= 2) {
            const ULONG_PTR how = record->ExceptionInformation[0];
            text.add(" %s 0x%llx", how == 0 ? "read" : how == 1 ? "write" : how == 8 ? "execute" : "access",
                static_cast<unsigned long long>(record->ExceptionInformation[1]));
        }
        text.add("\r\nat: ");
        describe(text, pc);
        text.add("\r\n");
        stack(text, frames, count);
        save(text);
    }
    t_busy = false;
    return EXCEPTION_CONTINUE_SEARCH;
}

// 下面三个是本 DLL 自带 CRT（/MT）的钩子，只管我们自己的代码，宿主的 CRT 不受影响。
// 记完日志都按 CRT 默认的方式收场，行为不变。
void log_here(const char* kind) {
    if (t_busy) return;
    t_busy = true;
    CONTEXT context{};
    RtlCaptureContext(&context);
    uintptr_t frames[kMaxFrames];
    const int count = walk(context, frames, kMaxFrames);
    Text text;
    header(text, kind);
    stack(text, frames, count);
    save(text);
    t_busy = false;
}

void __cdecl on_abort(int) {
    if (InterlockedCompareExchange(&g_purecall, 0, 0)) return;  // 纯虚调用已经记过了
    log_here("abort in OpenIME (uncaught C++ exception or std::terminate)");
}

void __cdecl on_purecall() {
    InterlockedExchange(&g_purecall, 1);
    log_here("pure virtual call in OpenIME");
    abort();
}

void __cdecl on_invalid_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    log_here("invalid CRT parameter in OpenIME");
    __fastfail(FAST_FAIL_INVALID_ARG);
}

}  // namespace

void install(HMODULE module) {
    if (g_handler) return;
    g_module = module;
    g_base = reinterpret_cast<uintptr_t>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(g_base + dos->e_lfanew);
    g_image = nt->OptionalHeader.SizeOfImage;
    g_stamp = nt->FileHeader.TimeDateStamp;
    g_end = g_base + g_image;

    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    if (length && length + 9 < MAX_PATH) swprintf_s(g_folder, L"%s\\OpenIME", buffer);
    if (GetModuleFileNameW(nullptr, buffer, MAX_PATH)) utf8(base_name(buffer), g_host, sizeof(g_host));

    using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW version{sizeof(version)};
    const auto get = reinterpret_cast<GetVersion>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    if (get && get(&version) == 0) {
        sprintf_s(g_os, "Windows %lu.%lu.%lu", version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
    }
#if defined(_M_X64)
    strcat_s(g_os, " x64");
#endif

    g_handler = AddVectoredExceptionHandler(0, on_exception);
    signal(SIGABRT, on_abort);
    _set_purecall_handler(on_purecall);
    _set_invalid_parameter_handler(on_invalid_parameter);
}

void note_renderer(const char* utf8) {
    if (!utf8) return;
    strncpy_s(g_renderer, utf8, _TRUNCATE);
}

void uninstall() {
    if (g_handler) RemoveVectoredExceptionHandler(g_handler);
    g_handler = nullptr;
}

}  // namespace crash
