// OpenIME 设置：一个独立的可视化配置面板。
//
// 它只做一件事 —— 把注册表里那些只能靠热键切换的开关，变成看得见、点得动的控件。
// 不加载 rime，不链接候选框，所以启动是毫秒级的；改动写进注册表后由输入法在
// Activate 时读取，因此生效时机是「下一个新激活的应用」，而不是当场。
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <commdlg.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <string>
#include <vector>

#include "../src/shuangpin.h"

namespace {
constexpr wchar_t kSettings[] = L"Software\\XiangLocalPinyinSettings";
constexpr wchar_t kWordFrequency[] = L"Software\\XiangLocalPinyin\\WordFrequency";
constexpr wchar_t kAppDir[] = L"OpenIME";
constexpr wchar_t kActiveSkin[] = L"active.openime-skin";

const D2D1_COLOR_F kText = D2D1::ColorF(0xF3EFFF);
const D2D1_COLOR_F kMuted = D2D1::ColorF(0x9A90B8);
const D2D1_COLOR_F kAccent = D2D1::ColorF(0xB98CFF);
const D2D1_COLOR_F kAccent2 = D2D1::ColorF(0x6E4BFF);
const D2D1_COLOR_F kCard = D2D1::ColorF(0xFFFFFF, 0.045f);
const D2D1_COLOR_F kCardEdge = D2D1::ColorF(0xA87CFF, 0.18f);

enum Id {
    kNone = 0,
    kModeFull = 1,
    kModeShuangpin = 2,
    kSchemeBase = 10,
    kSkinBase = 40,
    kAnimations = 20,
    kTraditional = 21,
    kClearWords = 30,
    kOpenDir = 31,
    kOpenSkins = 32,
    kImportWords = 33,
    kReregister = 32,
};

std::wstring settings_string(const wchar_t* name) {
    wchar_t buffer[512]{};
    DWORD bytes = sizeof(buffer) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettings, name, RRF_RT_REG_SZ, nullptr, buffer, &bytes) != ERROR_SUCCESS)
        return {};
    return buffer;
}

bool settings_bool(const wchar_t* name, bool fallback) {
    DWORD value = 0, bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettings, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS)
        return fallback;
    return value != 0;
}

void write_bool(const wchar_t* name, bool on) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettings, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        != ERROR_SUCCESS) return;
    const DWORD value = on ? 1 : 0;
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
}

void write_string(const wchar_t* name, const std::wstring& text) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettings, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        != ERROR_SUCCESS) return;
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(text.c_str()),
        static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
}

void write_string(const wchar_t* name, const std::string& text) {
    write_string(name, std::wstring(text.begin(), text.end()));
}

std::wstring app_dir() {
    wchar_t base[MAX_PATH]{};
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return L".";
    return std::wstring(base) + L"\\" + kAppDir;
}

bool file_exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// The skin files are plain text; the only thing the panel needs is the "name:"
// line, so no JSON parser is pulled in for this.
void append_utf8(std::string& out, unsigned code) {
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

unsigned hex4(const std::string& text, size_t at) {
    unsigned value = 0;
    for (size_t i = 0; i < 4 && at + i < text.size(); ++i) {
        const char c = text[at + i];
        value <<= 4;
        if (c >= '0' && c <= '9') value |= static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') value |= static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') value |= static_cast<unsigned>(c - 'A' + 10);
    }
    return value;
}

// The skin files are JSON with \uXXXX escapes, so a plain text scrape would
// show the escape sequence instead of the Chinese name.
std::wstring skin_name(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    char buffer[16384]{};
    DWORD read = 0;
    ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
    CloseHandle(file);
    const std::string text(buffer, buffer + read);
    const size_t key = text.find("\"name\"");
    if (key == std::string::npos) return {};
    size_t at = text.find(':', key + 6);
    if (at == std::string::npos) return {};
    at = text.find('"', at);
    if (at == std::string::npos) return {};

    std::string value;
    for (size_t i = at + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '"') break;
        if (c == '\\' && i + 1 < text.size()) {
            const char next = text[i + 1];
            if (next == 'u' && i + 5 < text.size()) {
                append_utf8(value, hex4(text, i + 2));
                i += 5;
                continue;
            }
            append_utf8(value, static_cast<unsigned char>(next));
            ++i;
            continue;
        }
        value.push_back(c);
    }
    if (value.empty()) return {};
    const int wide = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(wide), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), wide);
    return out;
}

struct Skin { std::wstring path; std::wstring label; };

std::wstring exe_dir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring full = path;
    const size_t slash = full.find_last_of(L'\\');
    return slash == std::wstring::npos ? full : full.substr(0, slash);
}

std::vector<Skin> find_skins() {
    std::vector<Skin> skins;
    const std::wstring bundled = exe_dir() + L"\\skins\\dusk-starlight.openime-skin";
    const std::wstring bundled_label = skin_name(bundled);
    if (!bundled_label.empty()) skins.push_back({bundled, bundled_label});
    // Resolved from the executable, not the working directory, otherwise the
    // bundled examples vanish when the panel is launched from elsewhere.
    // Root layout: skins\ next to settings\; keep the older spots as fallbacks.
    const std::wstring dirs[] = {exe_dir() + L"\\..\\skins", app_dir() + L"\\skins", app_dir(),
        exe_dir() + L"\\..\\Addons\\skin-sdk\\examples", exe_dir() + L"\\..\\skin-sdk\\examples"};
    for (const std::wstring& dir : dirs) {
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW((dir + L"\\*.openime-skin").c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) continue;
        do {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            // active.openime-skin is the deployed copy, not a choice of its own.
            if (std::wstring(data.cFileName) == kActiveSkin) continue;
            const std::wstring path = dir + L"\\" + data.cFileName;
            std::wstring stem = data.cFileName;
            const size_t dot = stem.rfind(L'.');
            if (dot != std::wstring::npos) stem.erase(dot);
            std::wstring label = skin_name(path);
            if (label.empty()) label = stem;
            // Two variants can carry the same internal name; the file name is
            // the only thing that tells them apart, so fall back to it.
            bool taken = false;
            for (const Skin& existing : skins) taken = taken || existing.label == label;
            if (taken && label != stem) {
                label = stem;
                taken = false;
                for (const Skin& existing : skins) taken = taken || existing.label == label;
            }
            if (!taken) skins.push_back({path, label});
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    return skins;
}

int word_count() {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kWordFrequency, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return 0;
    DWORD values = 0;
    RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    return static_cast<int>(values);
}

int count_phrases();

struct Ui {
    ID2D1HwndRenderTarget* hwnd{};
    ID2D1RenderTarget* target{};
    IDWriteFactory* dwrite{};
    IDWriteTextFormat* title{};
    IDWriteTextFormat* section{};
    IDWriteTextFormat* body{};
    IDWriteTextFormat* caption{};
    IDWriteTextFormat* tile{};
    IDWriteTextFormat* tile_sub{};
    IDWriteTextFormat* body_center{};
    float scale{1.0f};
    std::vector<std::pair<D2D1_RECT_F, int>> hits;
    float mouse_x{-1}, mouse_y{-1};
    int hover{kNone};

    // preferences
    bool shuangpin{};
    pinyin::Scheme scheme{pinyin::Scheme::Flypy};
    bool animations{true};
    bool traditional{};
    std::wstring skin;
    std::vector<Skin> skins;
    int words{};
    int phrases{};            // 自造词条数（phrases.txt）
    std::wstring status;      // 最近一次操作的反馈

    bool inside(const D2D1_RECT_F& r) const {
        return mouse_x >= r.left && mouse_x <= r.right && mouse_y >= r.top && mouse_y <= r.bottom;
    }

    void hit(const D2D1_RECT_F& rect, int id) {
        hits.push_back({rect, id});
        if (inside(rect)) hover = id;
    }
};

Ui* g_ui{};

void reload(Ui& ui) {
    ui.shuangpin = settings_bool(L"shuangpin", false);
    ui.scheme = pinyin::scheme_from_name([&] {
        // Scheme names are ASCII; the narrowing is explicit so no warning hides
        // a real conversion elsewhere.
        std::string value;
        for (wchar_t c : settings_string(L"scheme")) value.push_back(static_cast<char>(c));
        return value;
    }());
    ui.animations = settings_bool(L"animations", true);
    ui.traditional = settings_bool(L"traditional", false);
    ui.skin = settings_string(L"skin");
    // Nothing chosen yet: name whatever is deployed, so the list shows it as active.
    if (ui.skin.empty()) ui.skin = skin_name(app_dir() + L"\\" + kActiveSkin);
    ui.phrases = count_phrases();
    ui.skins = find_skins();
    std::sort(ui.skins.begin(), ui.skins.end(),
        [](const Skin& a, const Skin& b) { return a.label < b.label; });
    ui.words = word_count();
}
}

namespace {
struct Brushes {
    ID2D1SolidColorBrush* text{};
    ID2D1SolidColorBrush* muted{};
    ID2D1SolidColorBrush* accent{};
    ID2D1SolidColorBrush* card{};
    ID2D1SolidColorBrush* edge{};
    ID2D1SolidColorBrush* selected{};
    ID2D1SolidColorBrush* knob{};
    ID2D1SolidColorBrush* pill{};
    ID2D1LinearGradientBrush* background{};
    ID2D1GradientStopCollection* stops_{};

    void make(ID2D1RenderTarget* rt, float height) {
        rt->CreateSolidColorBrush(kText, &text);
        rt->CreateSolidColorBrush(kMuted, &muted);
        rt->CreateSolidColorBrush(kAccent, &accent);
        rt->CreateSolidColorBrush(kCard, &card);
        rt->CreateSolidColorBrush(kCardEdge, &edge);
        rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 0.09f), &selected);
        rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 0.92f), &knob);
        rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 0.05f), &pill);
        const D2D1_GRADIENT_STOP gradient[2] = {
            {0.0f, D2D1::ColorF(0x0B0714)},
            {1.0f, D2D1::ColorF(0x1A1030)},
        };
        rt->CreateGradientStopCollection(gradient, 2, &stops_);
        rt->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, height)),
            stops_, &background);
    }

    void release() {
        for (ID2D1SolidColorBrush** brush : {&text, &muted, &accent, &card, &edge, &selected, &knob, &pill})
            if (*brush) (*brush)->Release();
        if (background) background->Release();
        if (stops_) stops_->Release();
    }
};

void label(Ui& ui, ID2D1Brush* brush, const std::wstring& text, D2D1_RECT_F rect,
           IDWriteTextFormat* format) {
    ui.target->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush,
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void card(Ui& ui, Brushes& brushes, float x, float y, float w, float h, const wchar_t* title) {
    const D2D1_ROUNDED_RECT box{D2D1::RectF(x, y, x + w, y + h), 16, 16};
    ui.target->FillRoundedRectangle(box, brushes.card);
    ui.target->DrawRoundedRectangle(box, brushes.edge, 1.0f);
    label(ui, brushes.muted, title, D2D1::RectF(x + 24, y + 18, x + w - 24, y + 42), ui.section);
}

void segment(Ui& ui, Brushes& brushes, int id_left, int id_right, float x, float y, float w, float h,
             bool left_on, const wchar_t* left, const wchar_t* right) {
    const float half = w * 0.5f;
    const D2D1_RECT_F boxes[2] = {D2D1::RectF(x, y, x + half, y + h), D2D1::RectF(x + half, y, x + w, y + h)};
    const bool on[2] = {left_on, !left_on};
    const wchar_t* texts[2] = {left, right};
    const int ids[2] = {id_left, id_right};
    for (int i = 0; i < 2; ++i) {
        ui.hit(boxes[i], ids[i]);
        const D2D1_ROUNDED_RECT box{boxes[i], h * 0.5f, h * 0.5f};
        if (on[i]) {
            ui.target->FillRoundedRectangle(box, brushes.accent);
        } else if (ui.hover == ids[i]) {
            ui.target->FillRoundedRectangle(box, brushes.selected);
        } else {
            ui.target->FillRoundedRectangle(box, brushes.pill);
        }
        ID2D1Brush* ink = on[i] ? static_cast<ID2D1Brush*>(brushes.knob) : brushes.muted;
        label(ui, ink, texts[i], boxes[i], ui.body_center);
    }
}

void toggle(Ui& ui, Brushes& brushes, int id, float x, float y, const wchar_t* text, bool on) {
    const D2D1_RECT_F row = D2D1::RectF(x, y, x + 220, y + 34);
    ui.hit(row, id);
    const D2D1_ROUNDED_RECT track{D2D1::RectF(x, y + 4, x + 46, y + 30), 13, 13};
    ui.target->FillRoundedRectangle(track, on ? brushes.accent : brushes.pill);
    if (!on) ui.target->DrawRoundedRectangle(track, brushes.edge, 1.0f);
    const float knob_x = on ? x + 46 - 13 - 4 : x + 4;
    ui.target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x + 9, y + 17), 9, 9), brushes.knob);
    label(ui, on ? brushes.text : brushes.muted, text, D2D1::RectF(x + 60, y + 6, row.right, y + 32), ui.body);
}

void tile(Ui& ui, Brushes& brushes, int id, D2D1_RECT_F box, const std::wstring& title,
          const std::wstring& sub, bool selected) {
    ui.hit(box, id);
    const D2D1_ROUNDED_RECT shape{box, 12, 12};
    if (selected) {
        ui.target->FillRoundedRectangle(shape, brushes.selected);
        ui.target->DrawRoundedRectangle(shape, brushes.accent, 1.4f);
    } else {
        ui.target->FillRoundedRectangle(shape, brushes.pill);
        if (ui.hover == id) ui.target->DrawRoundedRectangle(shape, brushes.edge, 1.0f);
    }
    label(ui, selected ? brushes.text : brushes.muted, title,
        D2D1::RectF(box.left + 16, box.top + 8, box.right - 16, box.top + 28), ui.tile);
    label(ui, brushes.muted, sub, D2D1::RectF(box.left + 16, box.top + 26, box.right - 16, box.bottom - 4),
        ui.tile_sub);
}

void button(Ui& ui, Brushes& brushes, int id, D2D1_RECT_F box, const wchar_t* text, bool primary) {
    ui.hit(box, id);
    const D2D1_ROUNDED_RECT shape{box, 10, 10};
    if (primary) {
        ui.target->FillRoundedRectangle(shape, ui.hover == id ? brushes.accent : brushes.pill);
        ui.target->DrawRoundedRectangle(shape, brushes.edge, 1.0f);
    } else {
        ui.target->FillRoundedRectangle(shape, ui.hover == id ? brushes.selected : brushes.pill);
        ui.target->DrawRoundedRectangle(shape, brushes.edge, 1.0f);
    }
    label(ui, brushes.text, text, box, ui.body_center);
}
}

namespace {
int hit_test(const Ui& ui, float x, float y) {
    for (const auto& entry : ui.hits) {
        const D2D1_RECT_F& r = entry.first;
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) return entry.second;
    }
    return kNone;
}

// One place for the design size: the window, the offline renderer and the
// layout all read these, so the panel can never be laid out taller than it is.
constexpr float kPanelWidth = 880.0f;
constexpr float kPanelHeight = 678.0f;

// Device pixels per design unit. The design box has to fit the work area too,
// otherwise a 200% monitor clips the bottom cards no matter what the DPI says.
float layout_scale(UINT dpi) {
    const float dpi_scale = static_cast<float>(dpi) / 96.0f;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const float work_w = static_cast<float>(work.right - work.left);
    const float work_h = static_cast<float>(work.bottom - work.top);
    const float fit = std::min({1.0f, (work_w - 48.0f) / (kPanelWidth * dpi_scale),
        (work_h - 48.0f) / (kPanelHeight * dpi_scale)});
    return dpi_scale * fit;
}

void paint(Ui& ui) {
    ui.hits.clear();
    ui.hover = kNone;
    ID2D1RenderTarget* rt = ui.target;
    if (!rt) return;
    Brushes brushes;
    brushes.make(rt, 800.0f);

    rt->BeginDraw();
    // The render target already carries the window dpi, so drawing coordinates
    // are DIPs; scaling again here would double the layout on a HiDPI screen.
    rt->FillRectangle(D2D1::RectF(0, 0, kPanelWidth, kPanelHeight), brushes.background);

    label(ui, brushes.text, L"OpenIME \u8bbe\u7f6e", D2D1::RectF(32, 18, 600, 54), ui.title);
    label(ui, brushes.muted, L"\u62fc\u97f3\u8f93\u5165\u6cd5 \u00b7 \u8f93\u5165\u6a21\u5f0f\u3001\u5019\u9009\u4e0e\u5916\u89c2",
        D2D1::RectF(32, 54, 700, 74), ui.caption);
    label(ui, brushes.muted, L"\u6240\u6709\u8bbe\u7f6e\u5b58\u5728\u6ce8\u518c\u8868\uff0c\u4e0d\u4f1a\u4e22\u5931",
        D2D1::RectF(556, 30, 848, 50), ui.caption);

    // ---- \u8f93\u5165\u6a21\u5f0f
    card(ui, brushes, 24, 80, 832, 150, L"\u8f93\u5165\u6a21\u5f0f");
    segment(ui, brushes, kModeFull, kModeShuangpin, 48, 126, 260, 38, !ui.shuangpin,
        L"\u5168\u62fc", L"\u53cc\u62fc");
    if (ui.shuangpin) {
        const wchar_t* keys[3] = {L"k=ing/uai   x=ia/ua   y=un",
                                  L"y=ing/uai   w=ia/ua   d=uang/iang",
                                  L"y=uai/\u00fc   ;=ing   o=\u96f6\u58f0\u6bcd"};
        for (int i = 0; i < 3; ++i) {
            const D2D1_RECT_F box = D2D1::RectF(48.0f + i * 266.0f, 174, 48.0f + i * 266.0f + 252, 220);
            tile(ui, brushes, kSchemeBase + i, box, pinyin::scheme_label(static_cast<pinyin::Scheme>(i)),
                keys[i], static_cast<int>(ui.scheme) == i);
        }
    } else {
        label(ui, brushes.muted,
            L"\u5f00\u542f\u53cc\u62fc\u540e\u53ef\u9009\u62e9\u952e\u4f4d\u65b9\u6848\uff1b\u5173\u95ed\u65f6\u5168\u90e8\u6309\u5168\u62fc\u89e3\u6790",
            D2D1::RectF(48, 178, 800, 204), ui.body);
    }

    // ---- \u5019\u9009\u4e0e\u5916\u89c2
    card(ui, brushes, 24, 240, 832, 170, L"\u5019\u9009\u4e0e\u5916\u89c2");
    toggle(ui, brushes, kAnimations, 48, 286, L"\u52a8\u6548", ui.animations);
    toggle(ui, brushes, kTraditional, 300, 286, L"\u7e41\u4f53\u8f93\u51fa", ui.traditional);
    label(ui, brushes.muted, L"\u76ae\u80a4", D2D1::RectF(48, 330, 200, 350), ui.caption);
    for (size_t i = 0; i < ui.skins.size() && i < 12; ++i) {
        const float column = 48.0f + (i % 4) * 190.0f;
        const float row = 354.0f + (i / 4) * 46.0f;
        const D2D1_RECT_F box = D2D1::RectF(column, row, column + 180, row + 40);
        ui.hit(box, kSkinBase + static_cast<int>(i));
        const bool chosen = ui.skin == ui.skins[i].label;
        const D2D1_ROUNDED_RECT shape{box, 10, 10};
        ui.target->FillRoundedRectangle(shape, chosen ? brushes.selected : brushes.pill);
        if (chosen) ui.target->DrawRoundedRectangle(shape, brushes.accent, 1.4f);
        else if (ui.hover == kSkinBase + static_cast<int>(i))
            ui.target->DrawRoundedRectangle(shape, brushes.edge, 1.0f);
        label(ui, chosen ? brushes.text : brushes.muted, ui.skins[i].label,
            D2D1::RectF(box.left + 14, box.top + 11, box.right - 14, box.bottom - 6), ui.body);
    }
    if (ui.skins.empty())
        label(ui, brushes.muted, L"\u6ca1\u6709\u627e\u5230\u76ae\u80a4\u6587\u4ef6", D2D1::RectF(48, 354, 800, 380), ui.body);

    // ---- \u8bcd\u9891
    card(ui, brushes, 24, 418, 832, 84, L"\u8bcd\u9891\u5b66\u4e60");
    label(ui, brushes.text,
        L"\u5df2\u5b66\u4e60 " + std::to_wstring(ui.words) + L" \u4e2a\u8bcd\u6761 \u00b7 \u81ea\u9020\u8bcd "
            + std::to_wstring(ui.phrases) + L" \u6761",
        D2D1::RectF(48, 460, 620, 486), ui.body);
    button(ui, brushes, kClearWords, D2D1::RectF(660, 452, 800, 488), L"\u6e05\u7a7a\u8bcd\u9891", false);

    // ---- \u7ef4\u62a4
    card(ui, brushes, 24, 510, 832, 132, L"\u7ef4\u62a4");
    button(ui, brushes, kOpenDir, D2D1::RectF(48, 540, 208, 576), L"\u6253\u5f00\u6570\u636e\u76ee\u5f55", false);
    button(ui, brushes, kOpenSkins, D2D1::RectF(48, 584, 208, 620), L"\u6253\u5f00\u76ae\u80a4\u76ee\u5f55", false);
    button(ui, brushes, kImportWords, D2D1::RectF(224, 584, 384, 620), L"\u5bfc\u5165\u81ea\u9020\u8bcd", false);
    label(ui, brushes.muted, L"\u76ae\u80a4\u3001\u65e5\u5fd7\u3001\u5b57\u5178\u90fd\u5728\u6570\u636e\u76ee\u5f55\u91cc",
        D2D1::RectF(224, 546, 700, 572), ui.caption);
    if (!ui.status.empty())
        label(ui, brushes.accent, ui.status, D2D1::RectF(400, 590, 832, 616), ui.caption);

    label(ui, brushes.muted,
        L"\u6539\u52a8\u5728\u4e0b\u4e00\u4e2a\u65b0\u6fc0\u6d3b\u7684\u5e94\u7528\u4e2d\u751f\u6548 \u00b7 Ctrl+Shift+D \u5207\u6362\u5168\u62fc/\u53cc\u62fc \u00b7 Ctrl+Shift+S \u8f6e\u6362\u65b9\u6848",
        D2D1::RectF(24, 650, 856, 672), ui.caption);

    const HRESULT hr = rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET && ui.hwnd) {
        ui.hwnd->Release();
        ui.hwnd = nullptr;
        ui.target = nullptr;
    }
    brushes.release();
}
}

namespace {
ID2D1Factory* g_d2d{};
IDWriteFactory* g_text{};

bool ensure_device(Ui& ui, HWND hwnd) {
    if (ui.hwnd) return true;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(rc.right - rc.left), static_cast<UINT32>(rc.bottom - rc.top));
    if (size.width == 0 || size.height == 0) return false;
    D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties();
    properties.dpiX = properties.dpiY = 96.0f * ui.scale;
    const HRESULT hr = g_d2d->CreateHwndRenderTarget(
        properties, D2D1::HwndRenderTargetProperties(hwnd, size), &ui.hwnd);
    ui.target = ui.hwnd;
    return SUCCEEDED(hr);
}

IDWriteTextFormat* make_format(const wchar_t* family, DWRITE_FONT_WEIGHT weight, float size,
    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
    IDWriteTextFormat* format = nullptr;
    if (FAILED(g_text->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"", &format)) || !format) return nullptr;
    format->SetTextAlignment(align);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return format;
}

void create_formats(Ui& ui) {
    const wchar_t* family = L"Microsoft YaHei UI";
    ui.title = make_format(family, DWRITE_FONT_WEIGHT_BOLD, 26.0f);
    ui.section = make_format(family, DWRITE_FONT_WEIGHT_SEMI_BOLD, 15.0f);
    ui.body = make_format(family, DWRITE_FONT_WEIGHT_NORMAL, 13.5f);
    ui.body_center = make_format(family, DWRITE_FONT_WEIGHT_NORMAL, 13.5f, DWRITE_TEXT_ALIGNMENT_CENTER);
    ui.caption = make_format(family, DWRITE_FONT_WEIGHT_NORMAL, 12.0f);
    ui.tile = make_format(family, DWRITE_FONT_WEIGHT_SEMI_BOLD, 14.0f);
    ui.tile_sub = make_format(family, DWRITE_FONT_WEIGHT_NORMAL, 11.5f);
}

std::wstring phrases_file() {
    return app_dir() + L"\\phrases.txt";
}

// 自造词表是一行一条的纯文本：# 注释、空行忽略，其余按「词<TAB>编码<TAB>权重」。
int count_phrases() {
    std::ifstream input(std::filesystem::path(phrases_file()), std::ios::binary);
    if (!input) return 0;
    int lines = 0;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        ++lines;
    }
    return lines;
}

bool import_phrases(HWND owner, int& added, std::wstring& message) {
    wchar_t file[MAX_PATH]{};
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = L"\u8bcd\u8868 (*.txt)\0*.txt\0\u6240\u6709\u6587\u4ef6\0*.*\0\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrTitle = L"\u9009\u62e9\u81ea\u9020\u8bcd\u8868";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&dialog)) return false;

    std::ifstream input(std::filesystem::path(file), std::ios::binary);
    if (!input) {
        message = L"\u65e0\u6cd5\u6253\u5f00\u8be5\u6587\u4ef6";
        return true;
    }
    std::string existing;
    if (std::ifstream previous{std::filesystem::path(phrases_file()), std::ios::binary})
        existing.assign((std::istreambuf_iterator<char>(previous)), std::istreambuf_iterator<char>());
    std::ofstream output(std::filesystem::path(phrases_file()), std::ios::binary | std::ios::app);
    if (!output) {
        message = L"\u65e0\u6cd5\u5199\u5165\u8bcd\u8868";
        return true;
    }
    if (existing.empty()) {
        output << "# \u81ea\u9020\u8bcd\u8868\uff1a\u4e00\u884c\u4e00\u6761\uff0c"
                  "\u300c\u8bcd<TAB>\u5168\u62fc\u7f16\u7801<TAB>\u6743\u91cd\u300d\uff0c"
                  "\u6743\u91cd\u53ef\u7701\u7565\u3002\n";
    }
    added = 0;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::string word, code, weight;
        size_t pos = 0;
        std::string fields[3];
        for (int index = 0; index < 3 && pos <= line.size(); ++index) {
            size_t split = line.find('\t', pos);
            if (split == std::string::npos) split = line.find(' ', pos);
            fields[index] = line.substr(pos, split == std::string::npos ? std::string::npos : split - pos);
            if (split == std::string::npos) break;
            pos = split + 1;
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
        }
        word = fields[0];
        code = fields[1];
        weight = fields[2];
        if (word.empty() || code.empty()) continue;
        std::string clean;
        for (const char c : code) {
            if (c == ' ' || c == '\'' || c == '\r') continue;
            if (c >= 'A' && c <= 'Z') clean.push_back(static_cast<char>(c - 'A' + 'a'));
            else if (c >= 'a' && c <= 'z' || c == ';') clean.push_back(c);
        }
        if (clean.empty()) continue;
        if (!weight.empty() && weight.find_first_not_of("0123456789.") != std::string::npos) weight.clear();
        const std::string entry = word + "\t" + clean + "\t" + (weight.empty() ? "200" : weight);
        if (existing.find(word + "\t" + clean) != std::string::npos) continue;
        output << entry << "\n";
        existing += entry + "\n";
        ++added;
    }
    message = added ? L"\u5df2\u5bfc\u5165 " + std::to_wstring(added) + L" \u6761"
                    : L"\u6ca1\u6709\u65b0\u8bcd\u53ef\u5bfc\u5165";
    return true;
}

void act(Ui& ui, int id, HWND hwnd) {
    if (id == kModeFull) {
        ui.shuangpin = false;
        write_bool(L"shuangpin", false);
    } else if (id == kModeShuangpin) {
        ui.shuangpin = true;
        write_bool(L"shuangpin", true);
    } else if (id >= kSchemeBase && id < kSchemeBase + 3) {
        ui.scheme = static_cast<pinyin::Scheme>(id - kSchemeBase);
        write_string(L"scheme", std::string(pinyin::scheme_name(ui.scheme)));
    } else if (id == kAnimations) {
        ui.animations = !ui.animations;
        write_bool(L"animations", ui.animations);
    } else if (id == kTraditional) {
        ui.traditional = !ui.traditional;
        write_bool(L"traditional", ui.traditional);
    } else if (id >= kSkinBase && id < kSkinBase + static_cast<int>(ui.skins.size())) {
        const Skin& skin = ui.skins[static_cast<size_t>(id - kSkinBase)];
        CreateDirectoryW(app_dir().c_str(), nullptr);
        const std::wstring target = app_dir() + L"\\" + kActiveSkin;
        if (CopyFileW(skin.path.c_str(), target.c_str(), FALSE)) {
            ui.skin = skin.label;
            write_string(L"skin", skin.label);
        }
    } else if (id == kClearWords) {
        RegDeleteTreeW(HKEY_CURRENT_USER, kWordFrequency);
        ui.words = 0;
    } else if (id == kOpenDir) {
        CreateDirectoryW(app_dir().c_str(), nullptr);
        ShellExecuteW(nullptr, L"open", app_dir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (id == kOpenSkins) {
        CreateDirectoryW(app_dir().c_str(), nullptr);
        const std::wstring folder = app_dir() + L"\\skins";
        CreateDirectoryW(folder.c_str(), nullptr);
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (id == kImportWords) {
        CreateDirectoryW(app_dir().c_str(), nullptr);
        int added = 0;
        std::wstring message;
        if (import_phrases(hwnd, added, message)) {
            ui.phrases = count_phrases();
            ui.status = message;
        }
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    Ui* ui = g_ui;
    switch (message) {
    case WM_CREATE: {
        // GetDpiForSystem can answer before the window exists and disagree with
        // GetDpiForWindow on a per-monitor setup, so the window is sized here,
        // once, from the DPI it actually landed on.
        const UINT dpi = GetDpiForWindow(hwnd);
        g_ui->scale = layout_scale(dpi);
        RECT frame{0, 0, static_cast<LONG>(kPanelWidth * g_ui->scale),
            static_cast<LONG>(kPanelHeight * g_ui->scale)};
        AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE)), FALSE, 0, dpi);
        SetWindowPos(hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        create_formats(*g_ui);
        reload(*g_ui);
        ensure_device(*g_ui, hwnd);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        ensure_device(*ui, hwnd);
        paint(*ui);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        if (ui->hwnd) ui->hwnd->Resize(D2D1::SizeU(LOWORD(lparam), HIWORD(lparam)));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
            suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        ui->scale = layout_scale(HIWORD(wparam));
        if (ui->hwnd) {
            ui->hwnd->Release();
            ui->hwnd = nullptr;
            ui->target = nullptr;
        }
        ensure_device(*ui, hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
        ui->mouse_x = static_cast<float>(GET_X_LPARAM(lparam)) / ui->scale;
        ui->mouse_y = static_cast<float>(GET_Y_LPARAM(lparam)) / ui->scale;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE:
        ui->mouse_x = ui->mouse_y = -1.0f;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        const float x = static_cast<float>(GET_X_LPARAM(lparam)) / ui->scale;
        const float y = static_cast<float>(GET_Y_LPARAM(lparam)) / ui->scale;
        if (const int id = hit_test(*ui, x, y)) act(*ui, id, hwnd);
        return 0;
    }
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) DestroyWindow(hwnd);
        if (wparam == VK_F5) {
            if (ui->hwnd) {
                ui->hwnd->Release();
                ui->hwnd = nullptr;
                ui->target = nullptr;
            }
            reload(*ui);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        if (ui->target) ui->target->Release();
        ui->target = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}
}


// Renders the panel into a DIB instead of a window, so the layout can be checked
// without fighting whatever window happens to be on top of the screen.
bool render_shot(const std::wstring& path, int press) {
    const int width = 880;
    const int height = 678;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;  // top-down rows, matches D2D output
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC dc = CreateCompatibleDC(screen);
    if (!bitmap || !dc) return false;
    HGDIOBJ previous = SelectObject(dc, bitmap);

    ID2D1DCRenderTarget* target = nullptr;
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
    bool ok = false;
    if (SUCCEEDED(g_d2d->CreateDCRenderTarget(&properties, &target))) {
        RECT area{0, 0, width, height};
        target->BindDC(dc, &area);
        Ui ui;
        ui.scale = 1.0f;
        ui.target = target;
        g_ui = &ui;
        create_formats(ui);
        reload(ui);
        paint(ui);
        if (press >= 0) {
            act(ui, press, nullptr);
            reload(ui);
            paint(ui);
        }

        BITMAPFILEHEADER file_header{};
        file_header.bfType = 0x4D42;
        file_header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        file_header.bfSize = file_header.bfOffBits + width * height * 4;
        BITMAPINFOHEADER pixels_header = info.bmiHeader;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(file, &file_header, sizeof(file_header), &written, nullptr);
            WriteFile(file, &pixels_header, sizeof(pixels_header), &written, nullptr);
            WriteFile(file, bits, static_cast<DWORD>(width * height * 4), &written, nullptr);
            CloseHandle(file);
            ok = true;
        }
        target->Release();
    }

    SelectObject(dc, previous);
    DeleteDC(dc);
    DeleteObject(bitmap);
    ReleaseDC(nullptr, screen);
    return ok;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command, int show) {
    if (wcscmp(command, L"--enable-profile") == 0 || wcscmp(command, L"--disable-profile") == 0) {
        HMODULE input = LoadLibraryExW(L"input.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!input) return 1;
        using LayoutAction = BOOL (WINAPI*)(LPCWSTR, DWORD);
        auto action = reinterpret_cast<LayoutAction>(GetProcAddress(input, "InstallLayoutOrTip"));
        constexpr wchar_t profile[] = L"0x0804:{D82DB557-F1DE-4FAD-9EB9-EC300FFC059A}"
                                      L"{9CC05222-FB72-425E-9002-AE6ACDAF94F6}";
        const bool ok = action && action(profile, wcscmp(command, L"--disable-profile") == 0 ? 1 : 0);
        FreeLibrary(input);
        return ok ? 0 : 1;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&g_text));

    int arg_count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &arg_count);
    if (arg_count >= 3 && std::wstring(arguments[1]) == L"--shot") {
        int press = -1;
        if (arg_count >= 5 && std::wstring(arguments[3]) == L"--press") press = _wtoi(arguments[4]);
        const bool ok = render_shot(arguments[2], press);
        LocalFree(arguments);
        if (g_text) g_text->Release();
        if (g_d2d) g_d2d->Release();
        return ok ? 0 : 1;
    }
    if (arguments) LocalFree(arguments);

    Ui ui;
    g_ui = &ui;

    WNDCLASSEXW window_class{sizeof(window_class)};
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.lpszClassName = L"OpenIMESettings";
    RegisterClassExW(&window_class);

    const UINT dpi = GetDpiForSystem();
    // 880x620 DIP is 1240 px tall at 200%, which does not fit a 1600 px screen
    // once the task bar is subtracted; layout_scale shrinks the panel instead of
    // letting the window manager clip the bottom cards.
    const float ui_scale = layout_scale(dpi);
    RECT frame{0, 0, static_cast<LONG>(kPanelWidth * ui_scale), static_cast<LONG>(kPanelHeight * ui_scale)};
    AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME, FALSE, 0, dpi);
    const int frame_w = frame.right - frame.left;
    const int frame_h = frame.bottom - frame.top;
    // Centre inside the work area: a fixed origin can push the page footer
    // behind the task bar on a short screen.
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int origin_x = work.left + std::max(0L, (work.right - work.left - frame_w) / 2);
    const int origin_y = work.top + std::max(0L, (work.bottom - work.top - frame_h) / 2);
    HWND hwnd = CreateWindowExW(0, window_class.lpszClassName, L"OpenIME \u8bbe\u7f6e",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, origin_x, origin_y,
        frame_w, frame_h, nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;

    // Dark title bar, otherwise a black window frame looks bolted on.
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (g_text) g_text->Release();
    if (g_d2d) g_d2d->Release();
    return 0;
}

