// 「将进酒」离屏逐帧渲染：不建窗口、不抓屏，按模拟时间把一整段交互
// （弹出 → 连续敲键 → 退格 → 换首选 → 上屏 → 诗句发作 → 关闭）画成 BMP。
//   wine_shot.exe <输出目录> [dark|light] [dpi]
#include "wine_scene.h"
#include "candidate_skin.h"
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

namespace {
COLORREF hex(const char* h) {
    unsigned v = 0;
    sscanf_s(h + 1, "%x", &v);
    return RGB(v >> 16, (v >> 8) & 255, v & 255);
}

bool save(const DWORD* src, int stride, int w, int h, const std::wstring& path) {
    if (!src) return false;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    std::vector<DWORD> pixels(size_t(w) * h);
    for (int y = 0; y < h; ++y) memcpy(&pixels[size_t(y) * w], src + size_t(y) * stride, size_t(w) * 4);
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") || !file) return false;
    BITMAPFILEHEADER header{};
    header.bfType = 0x4D42;
    header.bfOffBits = sizeof(header) + sizeof(BITMAPINFOHEADER);
    header.bfSize = header.bfOffBits + DWORD(pixels.size() * 4);
    fwrite(&header, sizeof(header), 1, file);
    fwrite(&info.bmiHeader, sizeof(BITMAPINFOHEADER), 1, file);
    fwrite(pixels.data(), 4, pixels.size(), file);
    fclose(file);
    return true;
}

struct Layout {
    InkView view;
    HFONT font{};
    int line = 0, item = 0;
};

void layout(Layout& L, const std::wstring& code, const std::vector<std::wstring>& words, const std::wstring& page) {
    InkView& v = L.view;
    const int dpi = v.dpi;
    HDC dc = CreateCompatibleDC(nullptr);
    SelectObject(dc, L.font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    const int padding = v.padding, gap = v.gap, inset = MulDiv(6, dpi, 96), badge = MulDiv(19, dpi, 96);
    const int item_h = std::max<int>(tm.tmHeight, badge) + 2 * inset;
    RECT code_rect{};
    DrawTextW(dc, code.c_str(), -1, &code_rect, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    v.code = code;
    v.code_bounds = {padding, padding, padding + code_rect.right, padding + code_rect.bottom};
    const int y = v.code_bounds.bottom + 2 * gap;
    int x = padding, right = v.code_bounds.right + (page.empty() ? 0 : MulDiv(38, dpi, 96));
    v.items.clear();
    for (const auto& word : words) {
        RECT t{};
        DrawTextW(dc, word.c_str(), -1, &t, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        const int width = t.right + badge + 3 * inset + 2;
        v.items.push_back({word, {x, y, x + width, y + item_h}});
        right = std::max(right, x + width);
        x += width + gap;
    }
    const int bottom = words.empty() ? v.code_bounds.bottom : y + item_h;
    DeleteDC(dc);
    v.page_label = page;
    v.panel_width = std::max(MulDiv(200, dpi, 96), right + padding);
    v.panel_height = bottom + padding;
    v.width = MulDiv(760, dpi, 96) + 2 * v.left;
    v.height = v.panel_height + 2 * v.top;
}
}

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::wstring out = argc > 1 ? argv[1] : L".";
    const bool dark = !(argc > 2 && std::wstring(argv[2]) == L"light");
    const int dpi = argc > 3 ? _wtoi(argv[3]) : 144;
    // 每次都从诗的开头写（不碰注册表里真正的进度）：可指定起点，方便看某一句发作
    const int start_lit = argc > 4 ? _wtoi(argv[4]) : -1;

    Layout L;
    InkView& v = L.view;
    v.dpi = dpi;
    v.padding = MulDiv(14, dpi, 96);
    v.gap = MulDiv(8, dpi, 96);
    v.left = v.top = MulDiv(40, dpi, 96);
    v.animate = true;
    if (dark) {
        v.colors = {hex("#0F1326"), hex("#D9A94E"), hex("#F2E6CC"), hex("#D6B06A"), hex("#FFF7E4"), hex("#7E3B10"),
            hex("#1C2140"), hex("#E0BE78")};
    } else {
        v.colors = {hex("#F5EFE0"), hex("#A87A2E"), hex("#2A2018"), hex("#8A6326"), hex("#FFF9EC"), hex("#9C561A"),
            hex("#EAE0C9"), hex("#6E5122")};
    }
    v.glow = {hex("#070914"), hex("#E3B454"), hex("#3E8C8A"), hex("#C0662A"), hex("#FFF2D2"), true};
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi);
    metrics.lfMessageFont.lfHeight = metrics.lfMessageFont.lfHeight * 7 / 5;
    metrics.lfMessageFont.lfWidth = 0;
    wcscpy_s(metrics.lfMessageFont.lfFaceName, wine_font_family());
    L.font = CreateFontIndirectW(&metrics.lfMessageFont);
    v.font_px = float(std::abs(metrics.lfMessageFont.lfHeight));

    WineScene scene;
    if (start_lit >= 0) {
        DWORD value = DWORD(start_lit);
        RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\XiangLocalPinyin\\JiangJinJiu", L"progress", REG_DWORD, &value, sizeof(value));
    }
    WineScene fresh;   // 读进上面写的起点
    PopupScene& s = start_lit >= 0 ? static_cast<PopupScene&>(fresh) : scene;

    const std::vector<std::wstring> gong = {L"公共交通", L"公共", L"公交", L"公共汽车"};
    const std::vector<std::wstring> jiu = {L"将进酒", L"将近", L"江", L"将", L"讲"};
    ULONGLONG t = 100000;
    int frame = 0;
    double total_us = 0;
    std::FILE* index = nullptr;
    _wfopen_s(&index, (out + L"\\frames.txt").c_str(), L"w");
    const auto shoot = [&](const char* label) {
        LARGE_INTEGER a{}, b{}, f{};
        QueryPerformanceCounter(&a);
        const bool ok = s.present(nullptr, v, t);
        QueryPerformanceCounter(&b);
        QueryPerformanceFrequency(&f);
        total_us += double(b.QuadPart - a.QuadPart) * 1e6 / double(f.QuadPart);
        if (frame == 3) std::printf("present=%d stride check\n", ok ? 1 : 0);
        wchar_t name[64];
        swprintf_s(name, L"\\f%03d.bmp", frame);
        GdiFlush();
        int stride = 0;
        const DWORD* px = static_cast<WineScene&>(s).pixels(stride);
        if (frame == 3) {
            size_t nz = 0;
            for (int i = 0; px && i < stride * v.height; ++i) nz += px[i] != 0;
            std::printf("px=%p stride=%d nz=%zu\n", (const void*)px, stride, nz);
        }
        save(px, stride, v.width, v.height, out + name);
        if (index) std::fprintf(index, "f%03d %llu %s\n", frame, t - 100000, label);
        ++frame;
    };
    const auto run = [&](int ms, int every, const char* label) {
        for (int k = 0; k < ms; k += every) {
            shoot(label);
            t += every;
        }
    };
    // 1. 弹出：黄河之水天上来
    layout(L, L"g", {L"个", L"过", L"给", L"该"}, L"");
    run(720, 60, "open");
    // 2. 连续敲键：gonggongjiaotong（醉意上来）
    const std::wstring typed = L"gonggongjiaotong";
    for (size_t i = 2; i <= typed.size(); ++i) {
        layout(L, typed.substr(0, i), gong, L"1/3");
        run(i == typed.size() ? 480 : 90, i == typed.size() ? 60 : 90, "type");
    }
    // 3. 退格两次：朝如青丝暮成雪
    layout(L, typed.substr(0, typed.size() - 1), gong, L"1/3");
    run(120, 60, "backspace");
    layout(L, typed.substr(0, typed.size() - 2), {L"公共交", L"公共", L"公交", L"公共汽"}, L"1/3");
    run(600, 60, "backspace");
    // 4. 上屏「公共交通」，面板还开着（下一段继续打）：千金散尽还复来
    layout(L, L"jiangjinjiu", jiu, L"");
    s.commit(t, v.items.front().box, L"公共交通", false);
    run(1100, 60, "commit-stay");
    // 5. 上屏「将进酒」并关闭：奔流到海不复回
    s.commit(t, v.items.front().box, L"将进酒", true);
    run(120, 60, "commit-close");
    s.close(t);
    for (int k = 0; k < 14 && !s.exit_done(t); ++k) {
        shoot("close");
        t += 60;
    }
    if (index) std::fclose(index);
    std::printf("avg present %.0f us\n", total_us / frame);
    std::printf("%d frames, panel %dx%d window %dx%d\n", frame, v.panel_width, v.panel_height, v.width, v.height);
    return 0;
}
