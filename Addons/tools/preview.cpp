// Benchmarks the candidate popup frame time and grabs a screenshot of the
// layered window from the screen for visual inspection.
#include "candidate_popup.h"
#include "engine.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {
struct Capture { HWND window = nullptr; std::wstring prefix; };

BOOL CALLBACK find_window(HWND window, LPARAM param) {
    auto* capture = reinterpret_cast<Capture*>(param);
    if (!IsWindowVisible(window)) return TRUE;
    wchar_t cls[64]{};
    GetClassNameW(window, cls, ARRAYSIZE(cls));
    if (std::wstring(cls) != L"Static") return TRUE;
    wchar_t title[512]{};
    GetWindowTextW(window, title, ARRAYSIZE(title));
    if (std::wstring(title).rfind(capture->prefix, 0) != 0) return TRUE;
    capture->window = window;
    return FALSE;
}

// Wall-clock time around a SendMessage hides work that is deferred to the GPU,
// so the per-frame cost is also charged as CPU time of this process.
ULONGLONG cpu_ms() {
    FILETIME create{}, exit{}, kernel{}, user{};
    GetProcessTimes(GetCurrentProcess(), &create, &exit, &kernel, &user);
    auto to_ms = [](const FILETIME& t) {
        ULARGE_INTEGER value{};
        value.LowPart = t.dwLowDateTime;
        value.HighPart = t.dwHighDateTime;
        return value.QuadPart / 10000ULL;
    };
    return to_ms(kernel) + to_ms(user);
}

void log(const char* text) {
    FILE* file = nullptr;
    if (fopen_s(&file, "preview.log", "a") == 0 && file) { std::fprintf(file, "%s\n", text); std::fclose(file); }
}

bool save_screen_rect(RECT rect, const char* path) {
    const int width = rect.right - rect.left, height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) return false;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
    void* memory = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &memory, nullptr, 0);
    if (!bitmap) { DeleteDC(dc); ReleaseDC(nullptr, screen); return false; }
    HGDIOBJ old = SelectObject(dc, bitmap);
    BitBlt(dc, 0, 0, width, height, screen, rect.left, rect.top, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    const auto* pixels = static_cast<const DWORD*>(memory);
    BITMAPFILEHEADER header{};
    header.bfType = 0x4D42;
    header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    header.bfSize = header.bfOffBits + static_cast<DWORD>(width) * height * 4;
    BITMAPINFOHEADER out{};
    out.biSize = sizeof(BITMAPINFOHEADER);
    out.biWidth = width;
    out.biHeight = -height;
    out.biPlanes = 1;
    out.biBitCount = 32;
    out.biCompression = BI_RGB;
    FILE* file = nullptr;
    if (fopen_s(&file, path, "wb") != 0 || !file) return false;
    fwrite(&header, sizeof(header), 1, file);
    fwrite(&out, sizeof(out), 1, file);
    fwrite(pixels, static_cast<size_t>(width) * height * 4, 1, file);
    fclose(file);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    char note[128]{};
    std::snprintf(note, sizeof(note), "saved %s %dx%d", path, width, height);
    log(note);
    return true;
}
}

static void pump(int milliseconds) {
    // 候选框与舞台窗口都靠窗口消息驱动，没有消息泵就收不到鼠标与定时器。
    const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
    MSG message{};
    for (;;) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (GetTickCount64() >= end) break;
        Sleep(4);
    }
}

int main(int argc, char** argv) {
    log("start");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const std::string code = argc > 1 ? argv[1] : "gonggongjiaotong";
    std::vector<pinyin::Choice> words;
    for (int i = 2; i < argc; ++i) {
        const int length = MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, nullptr, 0);
        std::wstring word(length ? length - 1 : 0, L'\0');
        if (length > 1) MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, word.data(), length);
        words.push_back({word, {}, -1});
    }
    if (words.empty()) words = {{L"公共交通", L"gong gong jiao tong", -1}, {L"公共", L"gong gong", -1},
        {L"公交", L"gong jiao", -1}, {L"公共汽车", L"gong gong qi che", -1}};

    CandidatePopup popup;
    const std::string mode = argc > 1 ? std::string(argv[1]) : std::string();
    const bool flash = mode == "--flash" || mode == "--flash-trad";
    std::string shown_code = code;
    if (mode == "--flash-trad") {
        popup.flash_text(L"\u7e41\u9ad4", L"\u7e41", "ctrl+.");
        shown_code = "ctrl+.";
    } else if (flash) {
        popup.flash_mode(true);
        shown_code = "shift";
    } else {
        const std::string expanded = pinyin::shuangpin_display(code);
        popup.show(code, words, 0, std::wstring(expanded.begin(), expanded.end()));
    }
    Capture capture;
    capture.prefix.assign(shown_code.begin(), shown_code.end());
    EnumWindows(find_window, reinterpret_cast<LPARAM>(&capture));
    if (!capture.window) { log("no window"); return 1; }
    log("found");

    std::vector<ULONGLONG> frames;
    frames.reserve(40);
    const ULONGLONG anim_cpu_begin = cpu_ms();
    for (int i = 0; i < 40; ++i) {
        const ULONGLONG begin = GetTickCount64();
        SendMessageW(capture.window, WM_PAINT, 0, 0);
        frames.push_back(GetTickCount64() - begin);
        pump(33);
    }
    char note[192]{};
    std::snprintf(note, sizeof(note), "anim cpu %llu ms / %zu frames = %.2f ms per frame",
        cpu_ms() - anim_cpu_begin, frames.size(), double(cpu_ms() - anim_cpu_begin) / double(frames.size()));
    log(note);
    std::snprintf(note, sizeof(note), "frames n=%zu min=%llu avg=%llu max=%llu ms (wall %.llu)", frames.size(),
        *std::min_element(frames.begin(), frames.end()),
        [&] { ULONGLONG total = 0; for (auto f : frames) total += f; return total / frames.size(); }(),
        *std::max_element(frames.begin(), frames.end()));
    log(note);

    pump(900);
    const ULONGLONG settle = GetTickCount64();
    SendMessageW(capture.window, WM_PAINT, 0, 0);
    std::snprintf(note, sizeof(note), "settled frame %llu ms", GetTickCount64() - settle);
    log(note);

    // Let the border reveal finish, then measure the steady state where the
    // baked border and the cached shadow are actually in play.
    pump(2600);
    std::vector<ULONGLONG> steady;
    steady.reserve(40);
    const ULONGLONG steady_cpu_begin = cpu_ms();
    const ULONGLONG steady_begin = GetTickCount64();
    for (int i = 0; i < 40; ++i) {
        const ULONGLONG begin = GetTickCount64();
        SendMessageW(capture.window, WM_PAINT, 0, 0);
        steady.push_back(GetTickCount64() - begin);
        pump(33);
    }
    const ULONGLONG steady_span = GetTickCount64() - steady_begin;
    std::snprintf(note, sizeof(note), "steady cpu %llu ms / %zu frames = %.2f ms per frame",
        cpu_ms() - steady_cpu_begin, steady.size(), double(cpu_ms() - steady_cpu_begin) / double(steady.size()));
    log(note);
    std::snprintf(note, sizeof(note), "steady n=%zu min=%llu avg=%llu max=%llu ms", steady.size(),
        *std::min_element(steady.begin(), steady.end()),
        [&] { ULONGLONG total = 0; for (auto f : steady) total += f; return total / steady.size(); }(),
        *std::max_element(steady.begin(), steady.end()));
    log(note);

    pump(300);
    const ULONGLONG cpu_begin = cpu_ms();
    const ULONGLONG idle_begin = GetTickCount64();
    pump(2000);
    const ULONGLONG idle = GetTickCount64() - idle_begin;
    const ULONGLONG burnt = cpu_ms() - cpu_begin;
    std::snprintf(note, sizeof(note), "idle cpu %llu ms over %llu ms (%.1f%%)", burnt, idle, idle ? 100.0 * burnt / idle : 0.0);
    log(note);

    RECT rect{};
    GetWindowRect(capture.window, &rect);
    save_screen_rect(rect, "panel-screen.bmp");
    if (mode == "--exit") {
        // hide(true) must keep the window alive for the close animation, then
        // destroy it. Measure the window lifetime and grab WM_PRINTCLIENT frames
        // so the exit path can be checked without trusting a screen capture.
        popup.hide(true);
        const ULONGLONG begin = GetTickCount64();
        std::snprintf(note, sizeof(note), "rect %ld %ld %ld %ld screen %d %d",
            rect.left, rect.top, rect.right, rect.bottom,
            GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        log(note);
        RECT full2{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        for (int shot = 0; shot < 6; ++shot) {
            Sleep(80);
            char name[64]{};
            std::snprintf(name, sizeof(name), "exit-%03llu.bmp",
                static_cast<unsigned long long>(GetTickCount64() - begin));
            HDC dc = GetDC(nullptr);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bits = CreateCompatibleBitmap(dc, rect.right - rect.left, rect.bottom - rect.top);
            HGDIOBJ old = SelectObject(mem, bits);
            SendMessageW(capture.window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(mem), PRF_CLIENT);
            SelectObject(mem, old);
            DeleteDC(mem);
            ReleaseDC(nullptr, dc);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = rect.right - rect.left;
            info.bmiHeader.biHeight = -(rect.bottom - rect.top);
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            const int stride = (rect.right - rect.left) * 4;
            std::vector<unsigned char> pixels(size_t(stride) * size_t(rect.bottom - rect.top));
            GetDIBits(dc, bits, 0, UINT(rect.bottom - rect.top), pixels.data(), &info, DIB_RGB_COLORS);
            DeleteObject(bits);
            FILE* file = nullptr;
            if (fopen_s(&file, name, "wb") == 0 && file) {
                BITMAPFILEHEADER header{};
                header.bfType = 0x4D42;
                header.bfOffBits = sizeof(header) + sizeof(BITMAPINFOHEADER);
                header.bfSize = header.bfOffBits + DWORD(pixels.size());
                fwrite(&header, sizeof(header), 1, file);
                fwrite(&info.bmiHeader, sizeof(BITMAPINFOHEADER), 1, file);
                fwrite(pixels.data(), 1, pixels.size(), file);
                fclose(file);
            }
            char fullname[64]{};
            std::snprintf(fullname, sizeof(fullname), "full-%03llu.bmp",
                static_cast<unsigned long long>(GetTickCount64() - begin));
            save_screen_rect(full2, fullname);
            std::snprintf(note, sizeof(note), "%s alive=%d", name, IsWindow(capture.window) ? 1 : 0);
            log(note);
        }
        std::snprintf(note, sizeof(note), "exit lifetime %llu ms", static_cast<unsigned long long>(GetTickCount64() - begin));
        log(note);
    }
    popup.hide();
    log("done");
    CoUninitialize();
    return 0;
}
