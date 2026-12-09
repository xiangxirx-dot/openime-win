// Benchmarks the candidate popup frame time and grabs a screenshot of the
// layered window from the screen for visual inspection.
#include "candidate_popup.h"
#include "engine.h"
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
struct Capture { HWND window = nullptr; std::wstring prefix; };

BOOL CALLBACK find_window(HWND window, LPARAM param) {
    auto* capture = reinterpret_cast<Capture*>(param);
    if (!IsWindowVisible(window)) return TRUE;
    wchar_t cls[64]{};
    GetClassNameW(window, cls, ARRAYSIZE(cls));
    // 面板的窗口类就是 OpenIMECandidateSurface；机器上可能同时挂着别的输入法实例
    // （同一个类、同一个标题），所以必须再按进程号认领自己的那一个。
    if (std::wstring(cls) != L"OpenIMECandidateSurface") return TRUE;
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != GetCurrentProcessId()) return TRUE;
    wchar_t title[1024]{};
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

// 截图前在候选框后面铺一块纯色板：皮肤大多是半透明的，直接抓屏会把桌面
// 壁纸一起吃进来，预览图就显得很吵。
HWND backdrop_show(RECT area) {
    static const wchar_t* cls = L"OpenIMEBackdrop";
    static bool registered = false;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = instance;
        wc.hbrBackground = CreateSolidBrush(RGB(18, 15, 24));
        wc.lpszClassName = cls;
        RegisterClassW(&wc);
        registered = true;
    }
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls, L"", WS_POPUP,
        area.left, area.top, area.right - area.left, area.bottom - area.top,
        nullptr, nullptr, instance, nullptr);
    if (window) ShowWindow(window, SW_SHOWNOACTIVATE);
    return window;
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
    // 以 -- 开头的是模式开关，不是拼音串：这样 --frames / --exit 不会被当成输入显示出来。
    const std::string mode_arg = argc > 1 ? std::string(argv[1]) : std::string();
    const std::string code =
        (mode_arg.empty() || mode_arg.rfind("--", 0) == 0) ? std::string("gonggongjiaotong") : mode_arg;
    const int word_from = (mode_arg.rfind("--", 0) == 0) ? 2 : 2;
    std::vector<pinyin::Choice> words;
    // 候选词从宽字符命令行取：argv 是按系统代码页转过的，PowerShell / bash 传进来的中文会变成乱码。
    int wide_count = 0;
    if (LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &wide_count)) {
        for (int i = 2; i < wide_count; ++i) words.push_back({wide[i], {}, -1});
        LocalFree(wide);
    }
    if (words.empty()) words = {{L"公共交通", L"gong gong jiao tong", -1}, {L"公共", L"gong gong", -1},
        {L"公交", L"gong jiao", -1}, {L"公共汽车", L"gong gong qi che", -1}};

    // 挂一个什么都不做的选词回调：没有回调时候选不可点，鼠标直接穿透，悬停反馈也就不会出现。
    CandidatePopup popup([](void*, size_t) {});
    // OPENIME_SHOT_STATIC=1：关掉所有动效，拍「静止的一帧」，给 macOS 版渲染当对照。
    char static_arg[4]{};
    if (GetEnvironmentVariableA("OPENIME_SHOT_STATIC", static_arg, sizeof(static_arg)) > 0 && static_arg[0] == '1')
        popup.set_effects(false);
    const std::string mode = mode_arg;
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
    // 面板窗口是懒创建的：show() 之后要等它真正建好，所以这里轮询几秒再判失败。
    for (int attempt = 0; attempt < 60 && !capture.window; ++attempt) {
        EnumWindows(find_window, reinterpret_cast<LPARAM>(&capture));
        if (!capture.window) pump(50);
    }
    if (!capture.window) { log("no window"); return 1; }
    // 抓屏是直接从桌面取像素，面板默认贴着光标位置，可能正好压在任务栏上；
    // 顶到屏幕上方空白处再拍，截图里就只剩面板本身和它周围的辉光。
    // 位置也可以用环境变量挪：别的 preview 进程会同时抢 120,80 这个点，
    // 两个都置顶的时候，抓屏抓到的是后建的那个。
    char spot_x[16]{}, spot_y[16]{};
    const bool has_x = GetEnvironmentVariableA("OPENIME_SHOT_X", spot_x, sizeof(spot_x)) > 0;
    const bool has_y = GetEnvironmentVariableA("OPENIME_SHOT_Y", spot_y, sizeof(spot_y)) > 0;
    const int place_x = has_x ? std::atoi(spot_x) : 120;
    const int place_y = has_y ? std::atoi(spot_y) : 80;
    SetWindowPos(capture.window, HWND_TOPMOST, place_x, place_y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    pump(120);
    log("found");
    // OPENIME_SHOT_FOCUS=N：把键盘焦点挪到本页第 N 个候选（从 1 数），核对方向键聚焦的画法。
    char focus_arg[8]{};
    if (GetEnvironmentVariableA("OPENIME_SHOT_FOCUS", focus_arg, sizeof(focus_arg)) > 0 && std::atoi(focus_arg) > 0) {
        popup.set_focus(static_cast<size_t>(std::atoi(focus_arg) - 1));
        pump(400);
    }

    if (mode == "--frames" || mode == "--pour") {
        // 逐帧抓一段开场动画，用来核对描边、熔线、浇铸有没有真的跑起来。
        RECT shot{};
        // 再 show 一次（换个选中项）会重新触发 changed，浇铸与压印才会从头跑；
        // 否则等窗口建好的那几百毫秒里动画已经播完了。
        const std::string tinted = code + "g";
        const std::string expanded2 = pinyin::shuangpin_display(tinted);
        popup.show(tinted, words, 0, std::wstring(expanded2.begin(), expanded2.end()));
        GetWindowRect(capture.window, &shot);
        for (int index = 0; index < 22; ++index) {
            char name[64]{};
            std::snprintf(name, sizeof(name), "anim-%02d.bmp", index);
            save_screen_rect(shot, name);
            pump(mode == "--pour" ? 45 : 80);
        }
        log("frames done");
        popup.hide();
        CoUninitialize();
        return 0;
    }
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
    std::snprintf(note, sizeof(note), "frames n=%zu min=%llu avg=%llu max=%llu ms", frames.size(),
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
    // OPENIME_SHOT_HOVER=N：拍照前把真鼠标挪到第 N 个候选上，拍完挪回去，
    // 用来核对各皮肤的悬停反馈。候选位置靠 WM_NCHITTEST 扫出来：只有候选上才回 HTCLIENT。
    // 必须挪真鼠标：只发 WM_MOUSEMOVE 的话，TrackMouseEvent 发现光标不在窗口上会立刻送来 WM_MOUSELEAVE。
    POINT cursor_before{};
    bool cursor_moved = false;
    char hover_arg[8]{};
    if (GetEnvironmentVariableA("OPENIME_SHOT_HOVER", hover_arg, sizeof(hover_arg)) > 0) {
        const int want = std::atoi(hover_arg);
        bool sent = false;
        for (LONG y = rect.top; y < rect.bottom && !sent; y += 2) {
            int run = 0;
            LONG start = 0;
            bool inside = false;
            for (LONG x = rect.left; x <= rect.right && !sent; ++x) {
                const bool hit = x < rect.right && SendMessageW(capture.window, WM_NCHITTEST, 0, MAKELPARAM(x, y)) == HTCLIENT;
                if (hit && !inside) start = x, inside = true;
                if (!hit && inside) {
                    inside = false;
                    if (++run == want) {
                        GetCursorPos(&cursor_before);
                        cursor_moved = sent = SetCursorPos((start + x) / 2, y + 6) != FALSE;
                    }
                }
            }
        }
        log(sent ? "hover sent" : "hover target not found");
        pump(200);
    }
    RECT backdrop = rect;
    InflateRect(&backdrop, 48, 48);
    HWND plate = backdrop_show(backdrop);
    // 底板是后建的，会盖住候选框，把候选框重新提到最前。
    SetWindowPos(capture.window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    pump(160);
    // 这台机器上可能同时跑着别人的 preview（同一个 out 目录），所以截图文件名
    // 允许用 OPENIME_SHOT_PATH 指定，免得两边互相覆盖同一张 panel-screen.bmp。
    char shot_path[MAX_PATH]{};
    const DWORD shot_length = GetEnvironmentVariableA("OPENIME_SHOT_PATH", shot_path, MAX_PATH);
    save_screen_rect(rect, shot_length && shot_length < MAX_PATH ? shot_path : "panel-screen.bmp");
    if (cursor_moved) SetCursorPos(cursor_before.x, cursor_before.y);
    if (plate) DestroyWindow(plate);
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
