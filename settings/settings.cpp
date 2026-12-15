// SPDX-License-Identifier: GPL-3.0-or-later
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
#include <objbase.h>
#include <winhttp.h>
#include <wincodec.h>
#include <map>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "windowscodecs.lib")

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <thread>
#include <fstream>
#include <cstring>
#include <string>
#include <vector>

#include "../src/shuangpin.h"
#include "skin_history.h"
#include "../App/src/version.h"
#include "../App/src/skin_file.h"

namespace {
// D2D/DWrite 全局工厂：画笔（含虚线样式）和缩略图都要用到，所以提前声明。
ID2D1Factory* g_d2d{};
HWND g_main_window{};   // act() 里要起插入符定时器，得留个窗口句柄
IDWriteFactory* g_text{};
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
    kInlinePreedit = 25,   // 25 行内拼音开关
    kQualityBase = 26,     // 26 像素 / 27 标准 / 28 极致 / 29 Ultra
    kThemeBase = 22,   // 22 跟随系统 / 23 浅色 / 24 深色
    kClearWords = 30,
    kOpenDir = 31,
    kOpenSkins = 32,
    kImportWords = 33,
    kCheckUpdate = 34,
    kOpenCrashLog = 35,
    kReregister = 36,
    kAddSkin = 37,
    kModalCancel = 38,
    kModalFetch = 39,
    kRemoteSkinBase = 60,
    kFoundBase = 80,
    kImportCancel = 100,
    kUrlBox = 200,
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

int settings_int(const wchar_t* name, int fallback) {
    DWORD value = 0, bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettings, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS)
        return fallback;
    return static_cast<int>(value);
}

void write_int(const wchar_t* name, int number) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettings, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        != ERROR_SUCCESS) return;
    const DWORD value = static_cast<DWORD>(number);
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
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

struct Skin { std::wstring path; std::wstring label; std::wstring thumb; bool dual{}; };

// 皮肤文件里写了 dark_* 就说明它自带浅/深两套配色，列表上给它角标。
// 但只有两套真的不一样才算：作者写了 dark_* 却几乎跟浅色一样，就等于单形态，
// 挂个「双」会误导，所以按颜色差判定（算法与引擎共用 skin_file.h）。
bool skin_dual(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char buffer[65536];
    DWORD read = 0;
    std::string text;
    while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read) {
        text.append(buffer, read);
        if (text.size() > 1u << 20) break;
    }
    CloseHandle(file);
    return openime::skin_file::dual(text);
}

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
    if (!bundled_label.empty()) {
        std::wstring thumb = bundled;
        thumb.replace(thumb.size() - std::wstring(L".openime-skin").size(),
            std::wstring(L".openime-skin").size(), L".png");
        skins.push_back({bundled, bundled_label, thumb, skin_dual(bundled)});
    }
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
            std::wstring thumb = path;
            thumb.replace(thumb.size() - std::wstring(L".openime-skin").size(),
                std::wstring(L".openime-skin").size(), L".png");
            if (!taken) skins.push_back({path, label, thumb, skin_dual(path)});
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

constexpr float kPanelWidth = 880.0f;
constexpr float kPanelHeight = 900.0f;

// 面板高度取决于皮肤数量（皮肤越多，网格越多行），所以运行时可变。
float g_panel_height = kPanelHeight;

// 皮肤网格一屏显示几行；超出的行靠滚轮翻。
// 只显示两行：三行时面板高 1150，200% 缩放下要压到 0.63 才装得下，字小到看不清；
// 两行是 1042，能按 0.70 显示，其余皮肤靠滚轮翻页。
constexpr int kSkinRows = 2;

struct Metrics {
    float skins_top{240.0f};
    float skins_h{260.0f};
    float words_y{508.0f};
    float maintain_y{600.0f};
    float update_y{740.0f};
    float footer_y{872.0f};
    float height{900.0f};
    int columns{4};
};

int skin_columns(size_t count) {
    (void)count;
    return 4;  // 一行固定 4 个，多了用滚轮翻
}

Metrics metrics_for(size_t count) {
    Metrics m;
    m.columns = skin_columns(count);
    const int rows = std::max(1, static_cast<int>((count + m.columns - 1) / m.columns));
    // 视口最多显示 3 行，超出的用滚轮翻；标签在 +90、网格从 +114 起，每行 108。
    const int visible = std::min(rows, kSkinRows);
    m.skins_h = 176.0f + visible * 108.0f;
    m.words_y = m.skins_top + m.skins_h + 10.0f;
    m.maintain_y = m.words_y + 94.0f;
    m.update_y = m.maintain_y + 142.0f;
    m.footer_y = m.update_y + 136.0f;
    m.height = m.footer_y + 28.0f;
    return m;
}

int count_phrases();

// 发布里挂着的皮肤（名 -> 地址），reload() 用它算出“还没装”的那几个。
std::vector<std::pair<std::wstring, std::wstring>> g_remote_skins;
std::string g_probe_body;                 // 探地址拿回来的 JSON
bool g_probe_ok{};
std::wstring asset_name(const std::wstring& url);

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
    std::map<std::wstring, ID2D1Bitmap*> thumbs;
    float mouse_x{-1}, mouse_y{-1};
    int hover{kNone};

    // preferences
    bool shuangpin{};
    pinyin::Scheme scheme{pinyin::Scheme::Flypy};
    bool animations{true};
    bool traditional{};
    // 候选窗明暗：0 跟随系统 / 1 浅色 / 2 深色。面板写进 themeMode，
    // 输入法每次画候选框都重读，所以选完不用重启。
    int theme{};
    int quality{1};   // 画质档位：0 像素 / 1 标准 / 2 极致 / 3 Ultra
    // 行内拼音：打字时把字母写进文档里（不再只显示在候选框）。
    bool inline_preedit{true};
    std::wstring skin;
    std::vector<Skin> skins;
    // 发布里存在、但本地还没装的皮肤：显示成“需下载”，点一下才拉。
    std::vector<std::pair<std::wstring, std::wstring>> remote_skins;
    std::wstring skin_busy;   // 正在下载的皮肤名
    int skin_percent{};
    int words{};
    int phrases{};            // 自造词条数（phrases.txt）
    std::wstring status;      // 最近一次操作的反馈
    int skin_scroll{};        // 皮肤网格滚动到第几个（4 的倍数）
    int pressed{kNone};       // 按下但还没松手的控件，用来给点击反馈
    bool url_focus{};         // 地址输入框是否处在可输入状态

    // 从 GitHub 导入皮肤的对话框
    int modal{};              // 0 关闭 / 1 输入地址 / 2 选择文件
    std::wstring url_input;
    std::wstring modal_note;
    int modal_busy{};
    std::vector<std::pair<std::wstring, std::wstring>> found;  // 显示名 + 下载地址

    // 更新检查：0 未查 / 1 检查中 / 2 有新版本 / 3 下载中 / 4 已下载 / 5 失败
    int update{};
    int update_percent{};
    int spin{};               // 转圈动画的相位
    std::wstring update_tag;  // 远端版本
    std::wstring update_file; // 下载落的压缩包
    std::wstring update_note; // 一句话说明

    bool inside(const D2D1_RECT_F& r) const {
        return mouse_x >= r.left && mouse_x <= r.right && mouse_y >= r.top && mouse_y <= r.bottom;
    }

    void hit(const D2D1_RECT_F& rect, int id) {
        hits.push_back({rect, id});
        if (inside(rect)) hover = id;
    }
};

Ui* g_ui{};
bool g_force_caret{};  // 离屏截图时把插入符钉在“亮”的相位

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
    ui.theme = std::max(0, std::min(2, settings_int(L"themeMode", 0)));
    ui.quality = std::max(0, std::min(3, settings_int(L"quality", 1)));
    ui.inline_preedit = settings_bool(L"inline_preedit", true);
    ui.skin = settings_string(L"skin");
    // Nothing chosen yet: name whatever is deployed, so the list shows it as active.
    if (ui.skin.empty()) ui.skin = skin_name(app_dir() + L"\\" + kActiveSkin);
    ui.phrases = count_phrases();
    ui.skins = find_skins();
    std::sort(ui.skins.begin(), ui.skins.end(),
        [](const Skin& a, const Skin& b) { return a.label < b.label; });
    ui.words = word_count();
    ui.remote_skins.clear();
    for (const auto& entry : g_remote_skins) {
        const std::wstring stem = asset_name(entry.second);
        bool installed = false;
        for (const Skin& skin : ui.skins) {
            if (skin.label == entry.first) installed = true;
            // 中文名对上、或本地文件名就是那个资产名，都算已装；
            // 否则同一张皮肤会同时出现在“已装”和“待下载”里。
            const size_t slash = skin.path.find_last_of(L"\\");
            std::wstring file = slash == std::wstring::npos ? skin.path : skin.path.substr(slash + 1);
            const size_t dot = file.rfind(L'.');
            if (dot != std::wstring::npos) file.erase(dot);
            if (file == stem) installed = true;
        }
        if (!installed) ui.remote_skins.push_back(entry);
    }
    g_panel_height = metrics_for(ui.skins.size() + ui.remote_skins.size() + 1).height;
}
}

namespace {
struct Brushes {
    ID2D1SolidColorBrush* text{};
    ID2D1SolidColorBrush* muted{};
    ID2D1SolidColorBrush* accent{};
    ID2D1SolidColorBrush* accent2{};   // 按下时更深一点
    ID2D1SolidColorBrush* hover{};     // 悬停的浅底
    ID2D1SolidColorBrush* card{};
    ID2D1SolidColorBrush* edge{};
    ID2D1SolidColorBrush* selected{};
    ID2D1SolidColorBrush* knob{};
    ID2D1SolidColorBrush* pill{};
    ID2D1LinearGradientBrush* background{};
    ID2D1GradientStopCollection* stops_{};
    ID2D1StrokeStyle* dashed{};   // 虚线，用来画「添加皮肤」的占位框

    void make(ID2D1RenderTarget* rt, float height) {
        rt->CreateSolidColorBrush(kText, &text);
        rt->CreateSolidColorBrush(kMuted, &muted);
        rt->CreateSolidColorBrush(kAccent, &accent);
        rt->CreateSolidColorBrush(D2D1::ColorF(0x8E63E0), &accent2);
        rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 0.13f), &hover);
        rt->CreateSolidColorBrush(kCard, &card);
        rt->CreateSolidColorBrush(kCardEdge, &edge);
        rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 0.09f), &selected);
        rt->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 0.92f), &knob);
        if (g_d2d && !dashed) {
            const D2D1_STROKE_STYLE_PROPERTIES props{D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 4.0f, D2D1_DASH_STYLE_DASH, 0.0f};
            g_d2d->CreateStrokeStyle(props, nullptr, 0, &dashed);
        }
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
        for (ID2D1SolidColorBrush** brush : {&text, &muted, &accent, &accent2, &hover, &card, &edge, &selected, &knob, &pill})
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

// 画质滑块：一条胶囊轨道上四个档位，选中的那一档垫一块高亮的滑块。
// available 之后的档位（要 GPU 渲染器的极致 / Ultra）先画成灰的、点不动。
// 输入法的极致 / Ultra 档要硬件显卡（D3D11）而且不在远程桌面里。设置面板自己试着建一台设备看看，结果缓存。
bool gpu_available() {
    static const int known = [] {
        if (GetSystemMetrics(SM_REMOTESESSION)) return 0;
        HMODULE d3d11 = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!d3d11) return 0;
        using CreateDevice = HRESULT(WINAPI*)(void*, int, HMODULE, UINT, const void*, UINT, UINT, IUnknown**, void*, IUnknown**);
        const auto create = reinterpret_cast<CreateDevice>(reinterpret_cast<void*>(GetProcAddress(d3d11, "D3D11CreateDevice")));
        IUnknown* device = nullptr;
        IUnknown* context = nullptr;
        // D3D_DRIVER_TYPE_HARDWARE = 1, D3D11_CREATE_DEVICE_BGRA_SUPPORT = 0x20, D3D11_SDK_VERSION = 7
        const bool ok = create && SUCCEEDED(create(nullptr, 1, nullptr, 0x20, nullptr, 0, 7, &device, nullptr, &context));
        if (context) context->Release();
        if (device) device->Release();
        return ok ? 1 : 0;
    }();
    return known != 0;
}

void quality_slider(Ui& ui, Brushes& brushes, int id_base, float x, float y, float w, float h, int active,
                    int available, const wchar_t* const (&texts)[4]) {
    const D2D1_ROUNDED_RECT track{D2D1::RectF(x, y, x + w, y + h), h * 0.5f, h * 0.5f};
    ui.target->FillRoundedRectangle(track, brushes.pill);
    ui.target->DrawRoundedRectangle(track, brushes.edge, 1.0f);
    const float cell = w / 4.0f;
    for (int i = 0; i < 4; ++i) {
        const D2D1_RECT_F box = D2D1::RectF(x + cell * i, y, x + cell * (i + 1), y + h);
        const bool open = i <= available;
        if (open) ui.hit(box, id_base + i);
        const D2D1_ROUNDED_RECT knob{D2D1::RectF(box.left + 3, box.top + 3, box.right - 3, box.bottom - 3),
                                     (h - 6) * 0.5f, (h - 6) * 0.5f};
        if (i == active) ui.target->FillRoundedRectangle(knob, brushes.accent);
        else if (open && ui.hover == id_base + i) ui.target->FillRoundedRectangle(knob, brushes.selected);
        ID2D1Brush* ink = i == active ? static_cast<ID2D1Brush*>(brushes.knob)
                        : open ? static_cast<ID2D1Brush*>(brushes.muted) : static_cast<ID2D1Brush*>(brushes.edge);
        label(ui, ink, texts[i], box, ui.body_center);
    }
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
    const bool down = ui.pressed == id;
    if (primary) {
        ui.target->FillRoundedRectangle(shape,
            down ? brushes.accent2 : (ui.hover == id ? brushes.accent : brushes.pill));
    } else {
        ui.target->FillRoundedRectangle(shape,
            down ? brushes.selected : (ui.hover == id ? brushes.hover : brushes.pill));
    }
    ui.target->DrawRoundedRectangle(shape, down || ui.hover == id ? brushes.accent : brushes.edge,
        down || ui.hover == id ? 1.3f : 1.0f);
    // 按下时文字稍微下移一格，手感就有了。
    const D2D1_RECT_F text_box = down ? D2D1::RectF(box.left, box.top + 1.5f, box.right, box.bottom + 1.5f) : box;
    label(ui, ui.hover == id || down ? brushes.text : brushes.muted, text, text_box, ui.body_center);
}
}

// 三格分段控件（「明暗」用）。两格的那个写死在 segment() 里，这里通用一点，
// 省得为一个控件再复制一份。
namespace {
void segment_three(Ui& ui, Brushes& brushes, int id_base, float x, float y, float w, float h,
                   int active, const wchar_t* const (&texts)[3]) {
    const float cell = w / 3.0f;
    for (int i = 0; i < 3; ++i) {
        const int id = id_base + i;
        const D2D1_RECT_F box = D2D1::RectF(x + cell * i, y, x + cell * (i + 1), y + h);
        ui.hit(box, id);
        const D2D1_ROUNDED_RECT shape{box, h * 0.5f, h * 0.5f};
        if (i == active) {
            ui.target->FillRoundedRectangle(shape, brushes.accent);
        } else if (ui.hover == id) {
            ui.target->FillRoundedRectangle(shape, brushes.selected);
        } else {
            ui.target->FillRoundedRectangle(shape, brushes.pill);
        }
        ID2D1Brush* ink = i == active ? static_cast<ID2D1Brush*>(brushes.knob) : brushes.muted;
        label(ui, ink, texts[i], box, ui.body_center);
    }
}
}

namespace {
int hit_test(const Ui& ui, float x, float y) {
    for (const auto& entry : ui.hits) {
        const D2D1_RECT_F& r = entry.first;
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
            // 弹窗打开时，后面那一层不响应，免得点穿。
            // 地址框必须放行，否则点它会被当成“点到了下层”，焦点反而被收走。
            if (ui.modal && entry.second != kUrlBox && entry.second != kModalCancel
                && entry.second != kModalFetch
                && !(entry.second >= kFoundBase && entry.second < kFoundBase + 64))
                continue;
            return entry.second;
        }
    }
    return kNone;
}

// One place for the design size: the window, the offline renderer and the
// layout all read these, so the panel can never be laid out taller than it is.
// Device pixels per design unit. The design box has to fit the work area too,
// otherwise a 200% monitor clips the bottom cards no matter what the DPI says.
float layout_scale(UINT dpi) {
    const float dpi_scale = static_cast<float>(dpi) / 96.0f;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const float work_w = static_cast<float>(work.right - work.left);
    const float work_h = static_cast<float>(work.bottom - work.top);
    const float fit = std::min({1.0f, (work_w - 48.0f) / (kPanelWidth * dpi_scale),
        (work_h - 48.0f) / (g_panel_height * dpi_scale)});
    return dpi_scale * fit;
}


// ---------------------------------------------------------------- 更新
// 查一次版本不值得为它拖进 libcurl，所以直接用 WinHTTP；请求跑在后台线程，
// 结果 PostMessage 回窗口线程，界面靠 WM_TIMER 转圈。
constexpr UINT kUpdateChecked = WM_APP + 11;
constexpr UINT kUpdateProgress = WM_APP + 12;
constexpr UINT kUpdateFinished = WM_APP + 13;
constexpr UINT kSkinProbe = WM_APP + 14;    // 地址探完了，结果在 g_probe_*
constexpr UINT kSkinImport = WM_APP + 15;   // 导入完了

std::wstring widen_utf8(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::wstring update_endpoint() {
    wchar_t buffer[1024]{};
    if (GetEnvironmentVariableW(L"OPENIME_UPDATE_URL", buffer, 1024)) return buffer;
    return std::wstring(L"https://api.github.com/repos/") + OPENIME_REPO + L"/releases/latest";
}

std::wstring asset_override() {
    wchar_t buffer[1024]{};
    if (GetEnvironmentVariableW(L"OPENIME_UPDATE_ZIP", buffer, 1024)) return buffer;
    return {};
}

// file 为空表示只要内容；percent 非空表示顺带报进度。
bool http_request(const std::wstring& url, HANDLE file, std::atomic<int>* percent, std::string* body) {
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) return false;

    HINTERNET session = WinHttpOpen(L"OpenIME-Updater/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    HINTERNET connect = WinHttpConnect(session, host, parts.nPort, 0);
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                                : nullptr;
    bool ok = request != nullptr;
    if (ok) {
        // GitHub 的接口要求带 User-Agent，否则直接 403。
        const wchar_t* headers = L"User-Agent: OpenIME\r\nAccept: application/vnd.github+json\r\n";
        ok = WinHttpSendRequest(request, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr);
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (ok)
        ok = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) &&
            status >= 200 && status < 300;
    DWORD total = 0;
    size = sizeof(total);
    if (ok)
        WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &total, &size, WINHTTP_NO_HEADER_INDEX);
    DWORD received = 0;
    while (ok) {
        char chunk[16384];
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk, sizeof(chunk), &read) || !read) break;
        received += read;
        if (file) {
            DWORD written = 0;
            if (!WriteFile(file, chunk, read, &written, nullptr)) {
                ok = false;
                break;
            }
        } else if (body) {
            body->append(chunk, read);
        }
        if (percent && total) *percent = static_cast<int>(std::min<DWORD>(100, received * 100 / total));
    }
    if (ok && percent) *percent = 100;
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

// "v0.1.2" -> 102，用来比大小；解析不出来就当 0。
int version_code(const std::wstring& tag) {
    int parts[3]{};
    int index = 0;
    const wchar_t* cursor = tag.c_str();
    while (*cursor && (*cursor < L'0' || *cursor > L'9')) ++cursor;
    while (*cursor && index < 3) {
        int value = 0;
        while (*cursor >= L'0' && *cursor <= L'9') value = value * 10 + (*cursor++ - L'0');
        parts[index++] = value;
        if (*cursor != L'.') break;
        ++cursor;
    }
    return parts[0] * 10000 + parts[1] * 100 + parts[2];
}

std::wstring extract_between(const std::string& text, const std::string& key) {
    const size_t at = text.find(key);
    if (at == std::string::npos) return {};
    size_t begin = text.find('"', at + key.size());
    if (begin == std::string::npos) return {};
    ++begin;
    const size_t end = text.find('"', begin);
    if (end == std::string::npos) return {};
    return widen_utf8(text.substr(begin, end - begin));
}

std::atomic<int> g_update_percent{};
std::wstring g_update_tag;
std::wstring g_update_url;          // 完整包（老发布兜底）
std::wstring g_core_url;            // 只含主体的包
std::wstring g_manifest_url;        // skins.json：资产名 -> 显示名

std::string percent_decode(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const auto digit = [](char c) {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int hi = digit(text[i + 1]);
            const int lo = digit(text[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        out.push_back(text[i] == '+' ? ' ' : text[i]);
    }
    return out;
}

// .../skins/%E6%9A%AE%E8%89%B2.openime-skin -> 暮色
std::wstring asset_name(const std::wstring& url) {
    const size_t slash = url.find_last_of(L"/");
    std::wstring tail = slash == std::wstring::npos ? url : url.substr(slash + 1);
    std::string bytes;
    for (wchar_t c : tail) bytes.push_back(static_cast<char>(c));
    std::wstring name = widen_utf8(percent_decode(bytes));
    const size_t dot = name.rfind(L'.');
    if (dot != std::wstring::npos) name.erase(dot);
    return name;
}

// 把一条发布里的资产认一遍：主体包、皮肤、皮肤清单。
void scan_release(const std::string& body) {
    g_update_tag = extract_between(body, "\"tag_name\"");
    if (g_update_tag.empty()) g_update_tag = extract_between(body, "\"name\"");
    g_update_url.clear();
    g_core_url.clear();
    g_manifest_url.clear();
    g_remote_skins.clear();
    const std::string key = "\"browser_download_url\"";
    std::wstring fallback;
    for (size_t at = body.find(key); at != std::string::npos; at = body.find(key, at + 1)) {
        const std::wstring url = extract_between(body.substr(at), key);
        if (url.empty()) continue;
        std::wstring lower = url;
        for (wchar_t& c : lower) c = static_cast<wchar_t>(towlower(c));
        const auto ends = [&](const wchar_t* suffix) {
            const size_t n = wcslen(suffix);
            return lower.size() > n && lower.compare(lower.size() - n, n, suffix) == 0;
        };
        if (ends(L".openime-skin")) {
            g_remote_skins.push_back({asset_name(url), url});
        } else if (ends(L"skins.json")) {
            g_manifest_url = url;
        } else if (ends(L".zip")) {
            if (lower.find(L"core") != std::wstring::npos) g_core_url = url;
            else if (fallback.empty()) fallback = url;
        }
    }
    g_update_url = g_core_url.empty() ? fallback : g_core_url;

    // GitHub 的资产名不收非 ASCII，所以皮肤用拼音文件名 + 清单里的中文名。
    if (!g_manifest_url.empty()) {
        std::string manifest;
        if (http_request(g_manifest_url, nullptr, nullptr, &manifest)) {
            std::vector<std::pair<std::wstring, std::wstring>> renamed;
            for (size_t at = manifest.find("\"file\""); at != std::string::npos;
                 at = manifest.find("\"file\"", at + 1)) {
                const std::wstring file = extract_between(manifest.substr(at), "\"file\"");
                const std::wstring label = extract_between(manifest.substr(at), "\"name\"");
                if (file.empty()) continue;
                for (const auto& entry : g_remote_skins) {
                    if (asset_name(entry.second) + L".openime-skin" == file && !label.empty())
                        renamed.push_back({label, entry.second});
                }
            }
            if (!renamed.empty()) g_remote_skins = renamed;
        }
    }
}

void start_check(HWND hwnd, Ui& ui) {
    ui.update = 1;
    ui.update_note = L"\u6b63\u5728\u67e5\u8be2 GitHub \u4e0a\u7684\u6700\u65b0\u7248\u672c";
    SetTimer(hwnd, 1, 30, nullptr);
    PostMessageW(hwnd, WM_PAINT, 0, 0);
    const std::wstring endpoint = update_endpoint();
    std::thread([hwnd, endpoint] {
        std::string body;
        if (http_request(endpoint, nullptr, nullptr, &body)) scan_release(body);
        else { g_update_tag.clear(); g_remote_skins.clear(); }
        PostMessageW(hwnd, kUpdateChecked, 0, 0);
    }).detach();
}

bool ensure_device(Ui& ui, HWND hwnd);
void fit_panel(HWND hwnd);

void resize_panel(HWND hwnd, Ui& ui) {
    g_panel_height = metrics_for(ui.skins.size() + ui.remote_skins.size() + 1).height;
    const UINT dpi = GetDpiForWindow(hwnd);
    ui.scale = layout_scale(dpi);
    RECT frame{0, 0, static_cast<LONG>(kPanelWidth * ui.scale),
        static_cast<LONG>(g_panel_height * ui.scale)};
    AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE)), FALSE, 0, dpi);
    SetWindowPos(hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    ensure_device(ui, hwnd);
}

void start_skin_download(HWND hwnd, Ui& ui, size_t index);

void start_download(HWND hwnd, Ui& ui) {
    // 只有远端确实更新才下：同版本、旧版本一律不动硬盘。
    if (version_code(g_update_tag) <= version_code(OPENIME_VERSION)) {
        ui.update = 0;
        ui.update_note = g_update_tag.empty() ? L"\u5df2\u662f\u6700\u65b0\u7248\u672c"
                                             : L"\u5df2\u662f\u6700\u65b0\u7248\u672c\uff08" + g_update_tag + L"\uff09";
        return;
    }
    // 同一个包已经下过就不重复下，免得每次开面板都占带宽。
    const std::wstring folder = app_dir() + L"\\updates";
    const std::wstring existing = folder + L"\\" + g_update_tag + L".zip";
    if (GetFileAttributesW(existing.c_str()) != INVALID_FILE_ATTRIBUTES) {
        ui.update = 4;
        ui.update_tag = g_update_tag;
        ui.update_file = existing;
        ui.update_note = L"\u5df2\u4e0b\u8f7d " + g_update_tag + L"\uff0c\u89e3\u538b\u540e\u66ff\u6362\u5373\u53ef";
        return;
    }
    std::wstring url = asset_override();
    if (url.empty()) url = g_core_url;
    if (url.empty()) url = g_update_url;
    if (url.empty()) {
        ui.update = 5;
        ui.update_note = L"\u8fd9\u4e2a\u53d1\u5e03\u91cc\u6ca1\u6709\u627e\u5230\u53ef\u4e0b\u8f7d\u7684\u5305";
        return;
    }
    CreateDirectoryW(folder.c_str(), nullptr);
    const std::wstring target = existing;
    ui.update = 3;
    ui.update_percent = 0;
    ui.update_file = target;
    g_update_percent = 0;
    SetTimer(hwnd, 1, 30, nullptr);
    std::thread([hwnd, url, target] {
        HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        bool ok = file != INVALID_HANDLE_VALUE &&
            http_request(url, file, &g_update_percent, nullptr);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        PostMessageW(hwnd, kUpdateFinished, ok ? 1 : 0, 0);
    }).detach();
}

void start_skin_download(HWND hwnd, Ui& ui, size_t index) {
    if (index >= ui.remote_skins.size()) return;
    const std::wstring name = ui.remote_skins[index].first;
    const std::wstring url = ui.remote_skins[index].second;
    const std::wstring folder = app_dir() + L"\\skins";
    CreateDirectoryW(app_dir().c_str(), nullptr);
    CreateDirectoryW(folder.c_str(), nullptr);
    const std::wstring target = folder + L"\\" + name + L".openime-skin";
    ui.skin_busy = name;
    ui.skin_percent = 0;
    ui.status = L"\u6b63\u5728\u4e0b\u8f7d\u76ae\u80a4 " + name;
    SetTimer(hwnd, 1, 30, nullptr);
    std::thread([hwnd, url, target] {
        HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        bool ok = file != INVALID_HANDLE_VALUE && http_request(url, file, &g_update_percent, nullptr);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (!ok) DeleteFileW(target.c_str());
        PostMessageW(hwnd, kUpdateFinished, ok ? 2 : 0, 0);
    }).detach();
}

// 用户填的是人看的地址，这里换成 GitHub API 的地址：
//   https://github.com/owner/repo                      -> /repos/owner/repo/releases/latest
//   https://github.com/owner/repo/releases/tag/v1.2.3  -> /repos/owner/repo/releases/tags/v1.2.3
std::string github_api(const std::wstring& input) {
    std::string url;
    for (wchar_t c : input) url += (c < 128) ? static_cast<char>(c) : '?';
    const size_t at = url.find("github.com/");
    if (at == std::string::npos) return url;   // 已经是 API 或直链，原样用
    std::string rest = url.substr(at + std::strlen("github.com/"));
    std::string owner, repo, kind, tag;
    size_t p = 0;
    auto take = [&](std::string& out) {
        const size_t slash = rest.find('/', p);
        out = rest.substr(p, slash == std::string::npos ? std::string::npos : slash - p);
        p = (slash == std::string::npos) ? std::string::npos : slash + 1;
    };
    take(owner);
    if (p == std::string::npos) return url;
    take(repo);
    if (p != std::string::npos) {
        take(kind);                                 // releases
        if (p != std::string::npos) {
            take(kind);                             // tag
            if (p != std::string::npos) take(tag);
        }
    }
    if (!repo.empty() && !tag.empty())
        return "https://api.github.com/repos/" + owner + "/" + repo + "/releases/tags/" + tag;
    return "https://api.github.com/repos/" + owner + "/" + repo + "/releases/latest";
}

constexpr size_t kUrlMax = 512;

// 地址框的粘贴：剪贴板里的文本去掉首尾空白，换行和制表符丢掉（从网页复制常带尾巴），
// 接在已输入内容后面。
void paste_url(HWND hwnd, Ui& ui) {
    if (!OpenClipboard(hwnd)) return;
    std::wstring text;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* chars = static_cast<const wchar_t*>(GlobalLock(data))) {
            text = chars;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    std::wstring clean;
    for (const wchar_t c : text)
        if (c >= 32 && c != 127) clean.push_back(c);
    const size_t first = clean.find_first_not_of(L' ');
    if (first == std::wstring::npos) return;
    clean = clean.substr(first, clean.find_last_not_of(L' ') - first + 1);
    ui.url_input += clean.substr(0, kUrlMax - std::min(kUrlMax, ui.url_input.size()));
    ui.modal_note.clear();
}

void copy_text(HWND hwnd, const std::wstring& text) {
    if (text.empty() || !OpenClipboard(hwnd)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* target = GlobalLock(memory)) {
            std::memcpy(target, text.c_str(), bytes);
            GlobalUnlock(memory);
            if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
        } else {
            GlobalFree(memory);
        }
    }
    CloseClipboard();
}

void start_skin_probe(HWND hwnd, Ui& ui) {
    if (ui.modal_busy) return;
    const std::wstring input = ui.url_input;
    if (input.empty()) {
        ui.modal_note = L"\u5148\u8d34\u4e00\u4e2a GitHub \u5730\u5740";
        return;
    }
    ui.modal_busy = 1;
    ui.modal_note = L"\u6b63\u5728\u6253\u5f00\u8fd9\u4e2a\u5730\u5740\u2026";
    ui.found.clear();
    const std::wstring api = widen_utf8(github_api(input));
    SetTimer(hwnd, 1, 30, nullptr);
    std::thread([hwnd, api] {
        std::string body;
        g_probe_ok = http_request(api, nullptr, nullptr, &body);
        g_probe_body = std::move(body);
        PostMessageW(hwnd, kSkinProbe, g_probe_ok ? 1 : 0, 0);
    }).detach();
}

// 从发布说明里把 .openime-skin 资产挑出来。只认 browser_download_url，够用也不容易误判。
std::vector<std::pair<std::wstring, std::wstring>> parse_skin_assets(const std::string& body) {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    const std::string key = "\"browser_download_url\":\"";
    size_t at = 0;
    while ((at = body.find(key, at)) != std::string::npos) {
        at += key.size();
        const size_t end = body.find('"', at);
        if (end == std::string::npos) break;
        const std::string url = body.substr(at, end - at);
        at = end;
        const size_t tail = url.rfind(".openime-skin");
        if (tail == std::string::npos || tail + 13 != url.size()) continue;
        const size_t slash = url.rfind('/');
        std::string file = url.substr(slash == std::string::npos ? 0 : slash + 1);
        file.erase(file.size() - 13);
        std::wstring label(file.begin(), file.end());
        out.push_back({label, std::wstring(url.begin(), url.end())});
    }
    return out;
}

void start_skin_import(HWND hwnd, Ui& ui, size_t index) {
    if (index >= ui.found.size() || ui.modal_busy) return;
    const std::wstring label = ui.found[index].first;
    const std::wstring url = ui.found[index].second;
    const std::wstring folder = app_dir() + L"\\skins";
    CreateDirectoryW(app_dir().c_str(), nullptr);
    CreateDirectoryW(folder.c_str(), nullptr);
    const std::wstring target = folder + L"\\" + label + L".openime-skin";
    ui.modal_busy = 2;
    ui.modal_note = L"\u6b63\u5728\u4e0b\u8f7d " + label;
    ui.skin_busy = label;
    ui.skin_percent = 0;
    SetTimer(hwnd, 1, 30, nullptr);
    std::thread([hwnd, url, target, label, folder] {
        HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        const bool ok = file != INVALID_HANDLE_VALUE &&
            http_request(url, file, &g_update_percent, nullptr);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (!ok) DeleteFileW(target.c_str());
        if (ok) {
            // 发布里如果配了同名预览图（.openime-skin → .png），顺手一起拉下来；
            // 没有这个文件很正常，拉不到就当没有，不影响皮肤本身。
            std::wstring art_url = url;
            const std::wstring suffix = L".openime-skin";
            if (art_url.size() > suffix.size() &&
                art_url.compare(art_url.size() - suffix.size(), suffix.size(), suffix) == 0) {
                art_url.replace(art_url.size() - suffix.size(), suffix.size(), L".png");
                const std::wstring art_path = folder + L"\\" + label + L".png";
                HANDLE art = CreateFileW(art_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
                const bool art_ok = art != INVALID_HANDLE_VALUE &&
                    http_request(art_url, art, nullptr, nullptr);
                if (art != INVALID_HANDLE_VALUE) CloseHandle(art);
                if (!art_ok) DeleteFileW(art_path.c_str());
            }
        }
        PostMessageW(hwnd, kSkinImport, ok ? 1 : 0, 0);
    }).detach();
}

// 皮肤缩略图：<皮肤同名>.png，第一次用到时解码并缓存。
ID2D1Bitmap* load_thumb(Ui& ui, const std::wstring& path) {
    const auto cached = ui.thumbs.find(path);
    if (cached != ui.thumbs.end()) return cached->second;
    ID2D1Bitmap* bitmap = nullptr;
    if (!path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES && ui.target) {
        IWICImagingFactory* factory = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* converter = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnDemand, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) &&
            SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            ui.target->CreateBitmapFromWicBitmap(converter, nullptr, &bitmap);
        }
        if (converter) converter->Release();
        if (frame) frame->Release();
        if (decoder) decoder->Release();
        if (factory) factory->Release();
    }
    ui.thumbs[path] = bitmap;
    return bitmap;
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
    const Metrics metrics = metrics_for(ui.skins.size() + ui.remote_skins.size() + 1);
    g_panel_height = metrics.height;
    rt->FillRectangle(D2D1::RectF(0, 0, kPanelWidth, metrics.height), brushes.background);

    label(ui, brushes.text, L"OpenIME \u8bbe\u7f6e", D2D1::RectF(32, 18, 600, 54), ui.title);
    label(ui, brushes.muted, L"\u62fc\u97f3\u8f93\u5165\u6cd5 \u00b7 \u8f93\u5165\u6a21\u5f0f\u3001\u5019\u9009\u4e0e\u5916\u89c2",
        D2D1::RectF(32, 54, 700, 74), ui.caption);
    label(ui, brushes.muted, L"\u6240\u6709\u8bbe\u7f6e\u5b58\u5728\u6ce8\u518c\u8868\uff0c\u4e0d\u4f1a\u4e22\u5931",
        D2D1::RectF(556, 30, 848, 50), ui.caption);
    label(ui, brushes.accent, std::wstring(L"v") + OPENIME_VERSION, D2D1::RectF(556, 50, 848, 68), ui.caption);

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
    card(ui, brushes, 24, metrics.skins_top, 832, metrics.skins_h, L"\u5019\u9009\u4e0e\u5916\u89c2");
    toggle(ui, brushes, kAnimations, 48, metrics.skins_top + 46.0f, L"\u52a8\u6548", ui.animations);
    toggle(ui, brushes, kTraditional, 300, metrics.skins_top + 46.0f, L"\u7e41\u4f53\u8f93\u51fa", ui.traditional);
    // 「明暗」：皮肤都写了 light_* / dark_* 两套配色，这里决定候选窗用哪套。
    {
        const wchar_t* const modes[3] = {L"\u8ddf\u968f\u7cfb\u7edf", L"\u6d45\u8272", L"\u6df1\u8272"};
        label(ui, brushes.muted, L"\u660e\u6697",
            D2D1::RectF(48, metrics.skins_top + 100.0f, 120, metrics.skins_top + 120.0f), ui.caption);
        segment_three(ui, brushes, kThemeBase, 128, metrics.skins_top + 92.0f, 264, 34, ui.theme, modes);
        toggle(ui, brushes, kInlinePreedit, 430, metrics.skins_top + 92.0f, L"\u884c\u5185\u62fc\u97f3",
            ui.inline_preedit);
    }
    // 「画质」：像素（省电，30 帧、不画粒子和滤镜）/ 标准 / 极致 / Ultra。后两档用显卡渲染（发光面板皮肤）；
    // 本机建不起硬件显卡设备（或在远程桌面里）时输入法会按标准档画，这里照实说。
    {
        const wchar_t* const tiers[4] = {L"\u50cf\u7d20", L"\u6807\u51c6", L"\u6781\u81f4", L"Ultra"};
        label(ui, brushes.muted, L"\u753b\u8d28",
            D2D1::RectF(536, metrics.skins_top + 54.0f, 576, metrics.skins_top + 74.0f), ui.caption);
        quality_slider(ui, brushes, kQualityBase, 576, metrics.skins_top + 46.0f, 256, 34, ui.quality, 3, tiers);
        const wchar_t* note = ui.quality == 0 ? L"\u7701\u7535\uff1a30 \u5e27\u3001\u65e0\u7c92\u5b50"
            : ui.quality == 1 ? L"CPU \u6e32\u67d3"
            : !gpu_available() ? L"\u663e\u5361\u4e0d\u53ef\u7528\uff0c\u6309\u6807\u51c6\u6863\u6e32\u67d3"
            : ui.quality == 2 ? L"\u663e\u5361\u6e32\u67d3\u3001\u6cdb\u5149\u4e0e\u666f\u6df1"
                              : L"\u663e\u5361\u6e32\u67d3\u3001\u4e0d\u9650\u5e27\u7387";
        label(ui, brushes.muted, note, D2D1::RectF(580, metrics.skins_top + 100.0f, 832, metrics.skins_top + 120.0f), ui.caption);
    }
    label(ui, brushes.muted, L"\u76ae\u80a4",
        D2D1::RectF(48, metrics.skins_top + 136.0f, 200, metrics.skins_top + 156.0f), ui.caption);
    {
    const float gap = 10.0f;
    const float chip_w = (760.0f - gap * 3.0f) / 4.0f;
    const size_t local_count = ui.skins.size();
    const size_t remote_count = ui.remote_skins.size();
    const size_t cells = local_count + remote_count + 1;  // 末尾固定一格「添加皮肤」
    const int columns = metrics.columns;
    const int rows = std::max(1, static_cast<int>((cells + columns - 1) / columns));
    const int max_scroll = std::max(0, (rows - kSkinRows) * columns);
    ui.skin_scroll = std::max(0, std::min(ui.skin_scroll, max_scroll));
    const D2D1_RECT_F viewport = D2D1::RectF(40.0f, metrics.skins_top + 154.0f, 816.0f,
        metrics.skins_top + 154.0f + kSkinRows * 108.0f - 6.0f);
    ui.target->PushAxisAlignedClip(viewport, D2D1_ANTIALIAS_MODE_ALIASED);
    const int first = ui.skin_scroll;
    const int last = std::min(static_cast<int>(cells), ui.skin_scroll + kSkinRows * columns);
    for (int i = first; i < last; ++i) {
        const int slot = i - first;
        const float column = 48.0f + (slot % columns) * (chip_w + gap);
        const float row = metrics.skins_top + 160.0f + (slot / columns) * 108.0f;
        const D2D1_RECT_F box = D2D1::RectF(column, row, column + chip_w, row + 96);
        const D2D1_RECT_F art = D2D1::RectF(box.left + 8, box.top + 6, box.right - 8, box.top + 64);
        if (i < static_cast<int>(local_count)) {
            ui.hit(box, kSkinBase + i);
            const bool chosen = ui.skin == ui.skins[i].label;
            const D2D1_ROUNDED_RECT shape{box, 10, 10};
            ui.target->FillRoundedRectangle(shape, chosen ? brushes.selected : brushes.pill);
            if (chosen) ui.target->DrawRoundedRectangle(shape, brushes.accent, 1.4f);
            else if (ui.hover == kSkinBase + i) ui.target->DrawRoundedRectangle(shape, brushes.edge, 1.0f);
            if (ID2D1Bitmap* picture = load_thumb(ui, ui.skins[i].thumb); picture) {
                // 预览图等比塞进上方槽位，不拉伸。
                const D2D1_SIZE_F size = picture->GetSize();
                if (size.width > 0 && size.height > 0) {
                    const float fit = std::min((art.right - art.left) / size.width,
                        (art.bottom - art.top) / size.height);
                    const float w = size.width * fit, h = size.height * fit;
                    const float cx = (art.left + art.right) * 0.5f, cy = (art.top + art.bottom) * 0.5f;
                    ui.target->DrawBitmap(picture,
                        D2D1::RectF(cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f));
                }
            } else {
                ui.target->FillRoundedRectangle(D2D1_ROUNDED_RECT{art, 8, 8}, brushes.pill);
                label(ui, brushes.edge, L"\u9884\u89c8\u56fe",
                    D2D1::RectF(art.left, art.top + 16, art.right, art.top + 40), ui.caption);
            }
            // 双形态角标：皮肤自带浅/深两套配色时，在左上角挂一个「双」。
            if (ui.skins[i].dual) {
                const D2D1_RECT_F chip = D2D1::RectF(art.left + 4, art.top + 4, art.left + 30, art.top + 22);
                ui.target->FillRoundedRectangle(D2D1_ROUNDED_RECT{chip, 7, 7}, brushes.accent);
                label(ui, brushes.knob, L"\u53cc", chip, ui.caption);
            }
            label(ui, chosen ? brushes.text : brushes.muted, ui.skins[i].label,
                D2D1::RectF(box.left + 12, box.top + 68, box.right - 12, box.bottom - 4), ui.body);
        } else if (i < static_cast<int>(local_count + remote_count)) {
            const int index = i - static_cast<int>(local_count);
            ui.hit(box, kRemoteSkinBase + index);
            const bool busy = ui.skin_busy == ui.remote_skins[index].first;
            const D2D1_ROUNDED_RECT shape{box, 10, 10};
            ui.target->FillRoundedRectangle(shape, brushes.pill);
            ui.target->DrawRoundedRectangle(shape,
                ui.hover == kRemoteSkinBase + index ? brushes.accent : brushes.edge, 1.0f);
            ui.target->FillRoundedRectangle(D2D1_ROUNDED_RECT{art, 8, 8}, brushes.pill);
            label(ui, busy ? brushes.accent : brushes.muted,
                busy ? L"\u4e0b\u8f7d\u4e2d " + std::to_wstring(ui.skin_percent) + L"%"
                     : std::wstring(L"\u70b9\u51fb\u4e0b\u8f7d"),
                D2D1::RectF(art.left, art.top + 16, art.right, art.top + 40), ui.caption);
            std::wstring text = ui.remote_skins[index].first;
            if (!busy) text += L"  \u2193";
            label(ui, busy ? brushes.accent : brushes.muted, text,
                D2D1::RectF(box.left + 12, box.top + 68, box.right - 12, box.bottom - 4), ui.body);
        } else {
            // 最后一格固定是虚线框的「添加皮肤」。
            ui.hit(box, kAddSkin);
            const bool hot = ui.hover == kAddSkin;
            const D2D1_ROUNDED_RECT shape{box, 10, 10};
            ui.target->DrawRoundedRectangle(shape, hot ? brushes.accent : brushes.edge, 1.4f, brushes.dashed);
            label(ui, hot ? brushes.accent : brushes.muted, L"+",
                D2D1::RectF(box.left, art.top + 4, box.right, art.top + 40), ui.tile);
            label(ui, hot ? brushes.accent : brushes.muted, L"\u6dfb\u52a0\u76ae\u80a4",
                D2D1::RectF(box.left + 8, box.top + 66, box.right - 8, box.bottom - 6), ui.caption);
        }
    }
    ui.target->PopAxisAlignedClip();
    if (rows > kSkinRows) {
        const int page = ui.skin_scroll / columns + 1;
        const int pages = max_scroll / columns + 1;
        label(ui, brushes.muted, L"\u6eda\u8f6e\u7ffb\u9875 \u00b7 " + std::to_wstring(page) + L"/"
                + std::to_wstring(pages),
            D2D1::RectF(600, metrics.skins_top + 136.0f, 800, metrics.skins_top + 156.0f), ui.caption);
    }
    }

    // ---- 词\u9891
    card(ui, brushes, 24, metrics.words_y, 832, 84, L"\u8bcd\u9891\u5b66\u4e60");

    label(ui, brushes.text,
        L"\u5df2\u5b66\u4e60 " + std::to_wstring(ui.words) + L" \u4e2a\u8bcd\u6761 \u00b7 \u81ea\u9020\u8bcd "
            + std::to_wstring(ui.phrases) + L" \u6761",
        D2D1::RectF(48, metrics.words_y + 42.0f, 620, metrics.words_y + 68.0f), ui.body);
    button(ui, brushes, kClearWords,
        D2D1::RectF(660, metrics.words_y + 34.0f, 800, metrics.words_y + 70.0f),
        L"\u6e05\u7a7a\u8bcd\u9891", false);

    // ---- \u7ef4\u62a4
    card(ui, brushes, 24, metrics.maintain_y, 832, 132, L"\u7ef4\u62a4");
    button(ui, brushes, kOpenDir,
        D2D1::RectF(48, metrics.maintain_y + 30.0f, 208, metrics.maintain_y + 66.0f),
        L"\u6253\u5f00\u6570\u636e\u76ee\u5f55", false);
    button(ui, brushes, kOpenSkins,
        D2D1::RectF(48, metrics.maintain_y + 74.0f, 208, metrics.maintain_y + 110.0f),
        L"\u6253\u5f00\u76ae\u80a4\u76ee\u5f55", false);
    button(ui, brushes, kImportWords,
        D2D1::RectF(224, metrics.maintain_y + 74.0f, 384, metrics.maintain_y + 110.0f),
        L"\u5bfc\u5165\u81ea\u9020\u8bcd", false);
    button(ui, brushes, kOpenCrashLog,
        D2D1::RectF(400, metrics.maintain_y + 74.0f, 560, metrics.maintain_y + 110.0f),
        L"\u5d29\u6e83\u65e5\u5fd7", false);
    label(ui, brushes.muted, L"\u76ae\u80a4\u3001\u65e5\u5fd7\u3001\u5b57\u5178\u90fd\u5728\u6570\u636e\u76ee\u5f55\u91cc",
        D2D1::RectF(224, metrics.maintain_y + 36.0f, 700, metrics.maintain_y + 62.0f), ui.caption);
    // ---- \u66f4\u65b0
    card(ui, brushes, 24, metrics.update_y, 832, 126, L"\u66f4\u65b0");
    {
        label(ui, brushes.text, std::wstring(L"\u5f53\u524d\u7248\u672c v") + OPENIME_VERSION,
            D2D1::RectF(48, metrics.update_y + 38.0f, 420, metrics.update_y + 62.0f), ui.body);
        std::wstring note = ui.update_note;
        if (ui.update == 0 && ui.update_note.empty()) note = L"\u6253\u5f00\u9762\u677f\u65f6\u4f1a\u81ea\u52a8\u67e5\u4e00\u6b21 GitHub \u4e0a\u7684\u6700\u65b0\u7248\u672c";
        if (ui.update == 2) note = L"\u53d1\u73b0\u65b0\u7248\u672c " + ui.update_tag + L"\uff0c\u53ef\u4ee5\u76f4\u63a5\u4e0b\u8f7d";
        if (ui.update == 3) note = L"\u6b63\u5728\u4e0b\u8f7d " + std::to_wstring(ui.update_percent) + L"%";
        if (ui.update == 4) note = L"\u5df2\u4e0b\u8f7d\u5230 updates \u76ee\u5f55";
        label(ui, brushes.muted, note,
            D2D1::RectF(48, metrics.update_y + 62.0f, 640, metrics.update_y + 86.0f), ui.caption);

        if (ui.update == 1 || ui.update == 3) {
            for (int i = 0; i < 3; ++i) {
                const int lit = (ui.spin / 4 + i) % 3;
                const float alpha = lit == 0 ? 0.95f : (lit == 1 ? 0.45f : 0.18f);
                ID2D1Brush* dot = lit == 0 ? static_cast<ID2D1Brush*>(brushes.accent)
                                          : static_cast<ID2D1Brush*>(brushes.muted);
                const float previous = dot->GetOpacity();
                dot->SetOpacity(lit == 0 ? 1.0f : alpha);
                ui.target->FillEllipse(
                    D2D1::Ellipse(D2D1::Point2F(236.0f + i * 14.0f, metrics.update_y + 96.0f), 4.0f, 4.0f), dot);
                dot->SetOpacity(previous);
            }
        }
        if (ui.update == 3) {
            const D2D1_ROUNDED_RECT bar{
                D2D1::RectF(48, metrics.update_y + 88.0f, 620, metrics.update_y + 100.0f), 6, 6};
            ui.target->FillRoundedRectangle(bar, brushes.pill);
            const float filled = 48.0f + (620.0f - 48.0f) * (ui.update_percent / 100.0f);
            if (filled > 49.0f)
                ui.target->FillRoundedRectangle(
                    D2D1_ROUNDED_RECT{
                        D2D1::RectF(48, metrics.update_y + 88.0f, filled, metrics.update_y + 100.0f), 6, 6},
                    brushes.accent);
        }

        const wchar_t* caption = ui.update == 2 ? L"\u4e0b\u8f7d\u66f4\u65b0"
            : ui.update == 3 ? L"\u4e0b\u8f7d\u4e2d"
            : ui.update == 4 ? L"\u6253\u5f00\u76ee\u5f55"
            : ui.update == 5 ? L"\u91cd\u8bd5"
                             : L"\u68c0\u67e5\u66f4\u65b0";
        button(ui, brushes, kCheckUpdate,
            D2D1::RectF(660, metrics.update_y + 38.0f, 800, metrics.update_y + 74.0f), caption,
            ui.update == 1 || ui.update == 3);
    }

    if (!ui.status.empty())
        label(ui, brushes.accent, ui.status,
            D2D1::RectF(48, metrics.update_y + 104.0f, 640, metrics.update_y + 124.0f), ui.caption);

    label(ui, brushes.muted,
        L"\u6539\u52a8\u5728\u4e0b\u4e00\u4e2a\u65b0\u6fc0\u6d3b\u7684\u5e94\u7528\u4e2d\u751f\u6548 \u00b7 Ctrl+Shift+D \u5207\u6362\u5168\u62fc/\u53cc\u62fc \u00b7 Ctrl+Shift+S \u8f6e\u6362\u65b9\u6848",
        D2D1::RectF(24, metrics.footer_y, 856, metrics.footer_y + 22.0f), ui.caption);

    // ---- 从 GitHub 导入皮肤的弹窗（画在最上层）
    if (ui.modal) {
        ID2D1SolidColorBrush* scrim = nullptr;
        ID2D1SolidColorBrush* panel = nullptr;
        ID2D1SolidColorBrush* row = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0x07050C, 0.76f), &scrim)))
            rt->FillRectangle(D2D1::RectF(0, 0, kPanelWidth, g_panel_height), scrim);
        rt->CreateSolidColorBrush(D2D1::ColorF(0x1A1424), &panel);
        rt->CreateSolidColorBrush(D2D1::ColorF(0x251C36), &row);
        ID2D1SolidColorBrush* caret_brush = nullptr;
        const float w = 640.0f, h = 470.0f;
        const float x = (kPanelWidth - w) * 0.5f;
        const float y = std::max(16.0f, std::min((g_panel_height - h) * 0.4f, g_panel_height - h - 16.0f));
        const D2D1_ROUNDED_RECT dialog{D2D1::RectF(x, y, x + w, y + h), 18, 18};
        if (panel) rt->FillRoundedRectangle(dialog, panel);
        rt->DrawRoundedRectangle(dialog, brushes.edge, 1.2f);

        label(ui, brushes.text, L"\u4ece GitHub \u5bfc\u5165\u76ae\u80a4",
            D2D1::RectF(x + 28, y + 22, x + w - 28, y + 54), ui.section);

        const D2D1_RECT_F input = D2D1::RectF(x + 28, y + 72, x + w - 148, y + 116);
        ui.hit(input, kUrlBox);
        const bool typing = ui.url_focus;
        const bool pointed = ui.hover == kUrlBox;
        rt->FillRoundedRectangle(D2D1_ROUNDED_RECT{input, 10, 10},
            typing ? brushes.selected : (pointed ? brushes.hover : brushes.pill));
        rt->DrawRoundedRectangle(D2D1_ROUNDED_RECT{input, 10, 10},
            typing ? brushes.accent : (pointed ? brushes.accent : brushes.edge),
            typing ? 1.6f : 1.0f);
        const std::wstring shown = ui.url_input.empty()
            ? std::wstring(L"https://github.com/\u4f5c\u8005/\u4ed3\u5e93") : ui.url_input;
        const D2D1_RECT_F text_box = D2D1::RectF(input.left + 14, input.top + 12, input.right - 10, input.bottom - 8);
        label(ui, ui.url_input.empty() ? brushes.edge : brushes.text, shown, text_box, ui.body);
        // 插入符：只在可输入时闪，位置跟着文字实际宽度走。
        if (typing && (g_force_caret || (GetTickCount64() / 500) % 2 == 0)) {
            IDWriteTextLayout* layout = nullptr;
            float caret = input.left + 14;
            if (!ui.url_input.empty() && SUCCEEDED(g_text->CreateTextLayout(shown.c_str(), static_cast<UINT32>(shown.size()),
                    ui.body, text_box.right - text_box.left, text_box.bottom - text_box.top, &layout)) && layout) {
                DWRITE_TEXT_METRICS text_metrics{};
                if (SUCCEEDED(layout->GetMetrics(&text_metrics))) caret += text_metrics.width;
                layout->Release();
            }
            caret = std::min(caret, input.right - 12.0f);
            if (rt->CreateSolidColorBrush(kAccent, &caret_brush) == S_OK) {
                rt->FillRectangle(D2D1::RectF(caret + 1, input.top + 12, caret + 3.6f, input.bottom - 12), caret_brush);
                caret_brush->Release();
            }
        }
        button(ui, brushes, kModalFetch,
            D2D1::RectF(x + w - 136, y + 72, x + w - 28, y + 116),
            ui.modal_busy == 1 ? L"\u67e5\u627e\u4e2d\u2026" : L"\u67e5\u627e", false);

        if (!ui.modal_note.empty())
            label(ui, brushes.muted, ui.modal_note,
                D2D1::RectF(x + 28, y + 126, x + w - 28, y + 150), ui.caption);

        for (size_t i = 0; i < ui.found.size() && i < 4; ++i) {
            const float top = y + 156 + static_cast<float>(i) * 46.0f;
            const D2D1_RECT_F box{input.left, top, x + w - 28, top + 38};
            ui.hit(box, kFoundBase + static_cast<int>(i));
            const bool hot = ui.hover == kFoundBase + static_cast<int>(i);
            if (row) rt->FillRoundedRectangle(D2D1_ROUNDED_RECT{box, 8, 8}, row);
            if (hot) rt->DrawRoundedRectangle(D2D1_ROUNDED_RECT{box, 8, 8}, brushes.accent, 1.2f);
            label(ui, hot ? brushes.accent : brushes.text, ui.found[i].first,
                D2D1::RectF(box.left + 14, box.top + 9, box.right - 60, box.bottom - 5), ui.body);
            label(ui, hot ? brushes.accent : brushes.muted, L"\u5bfc\u5165",
                D2D1::RectF(box.right - 58, box.top + 9, box.right - 12, box.bottom - 5), ui.caption);
        }
        if (ui.found.size() > 4)
            label(ui, brushes.muted,
                L"\u8fd8\u6709 " + std::to_wstring(ui.found.size() - 4) + L" \u4e2a\u672a\u5217\u51fa",
                D2D1::RectF(x + 28, y + 156 + 4 * 46.0f, x + w - 28, y + 156 + 4 * 46.0f + 20), ui.caption);

        label(ui, brushes.muted,
            L"\u652f\u6301 https://github.com/\u4f5c\u8005/\u4ed3\u5e93 \u6216 \u2026/releases/tag/\u7248\u672c\u53f7\uff0c\u56de\u8f66\u5feb\u6377\u67e5\u627e",
            D2D1::RectF(x + 28, y + h - 72, x + w - 28, y + h - 48), ui.caption);
        button(ui, brushes, kModalCancel,
            D2D1::RectF(x + 28, y + h - 44, x + 148, y + h - 10), L"\u53d6\u6d88", false);
        if (scrim) scrim->Release();
        if (panel) panel->Release();
        if (row) row->Release();
    }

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
    } else if (id == kInlinePreedit) {
        ui.inline_preedit = !ui.inline_preedit;
        write_bool(L"inline_preedit", ui.inline_preedit);
    } else if (id >= kQualityBase && id < kQualityBase + 4) {
        ui.quality = id - kQualityBase;
        write_int(L"quality", ui.quality);
    } else if (id >= kThemeBase && id < kThemeBase + 3) {
        ui.theme = id - kThemeBase;
        write_int(L"themeMode", ui.theme);
    } else if (id >= kSkinBase && id < kSkinBase + static_cast<int>(ui.skins.size())) {
        const Skin& skin = ui.skins[static_cast<size_t>(id - kSkinBase)];
        const std::wstring target = app_dir() + L"\\" + kActiveSkin;
        if (openime::skins::apply({skin.path, skin.label}, target)) {
            ui.skin = skin.label;
        }
    } else if (id >= kRemoteSkinBase && id < kRemoteSkinBase + static_cast<int>(ui.remote_skins.size())) {
        start_skin_download(hwnd, ui, static_cast<size_t>(id - kRemoteSkinBase));
    } else if (id == kAddSkin) {
        ui.modal = 1;
        ui.modal_note.clear();
        ui.found.clear();
        ui.url_input.clear();
        ui.url_focus = true;   // 弹窗一开就能直接打字，不用先点一下
        SetTimer(g_main_window, 3, 60, nullptr);
    } else if (id == kModalCancel) {
        ui.modal = 0;
        ui.modal_busy = 0;
        ui.found.clear();
    } else if (id == kModalFetch) {
        start_skin_probe(hwnd, ui);
    } else if (id >= kFoundBase && id < kFoundBase + static_cast<int>(ui.found.size())) {
        start_skin_import(hwnd, ui, static_cast<size_t>(id - kFoundBase));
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
    } else if (id == kOpenCrashLog) {
        // 输入法 DLL 出事时写的 crash.log（只有异常码和调用栈，没有打过的字），反馈问题时附上它。
        const std::wstring log = app_dir() + L"\\crash.log";
        if (GetFileAttributesW(log.c_str()) == INVALID_FILE_ATTRIBUTES) {
            ui.status = L"没有崩溃记录";
        } else {
            ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + log + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        }
    } else if (id == kImportWords) {
        CreateDirectoryW(app_dir().c_str(), nullptr);
        int added = 0;
        std::wstring message;
        if (import_phrases(hwnd, added, message)) {
            ui.phrases = count_phrases();
            ui.status = message;
        }
    } else if (id == kCheckUpdate) {
        if (ui.update == 2) {
            start_download(hwnd, ui);
        } else if (ui.update == 4) {
            ShellExecuteW(nullptr, L"open", (app_dir() + L"\\updates").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (ui.update != 1 && ui.update != 3) {
            start_check(hwnd, ui);
        }
    }
    // 装好皮肤后格子数量变了，面板要重新适配高度，否则新加的那一行露不出来。
    fit_panel(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

// 按当前皮肤数量把面板调到该有的高度。
void fit_panel(HWND hwnd) {
    if (!g_ui) return;
    const UINT dpi = GetDpiForWindow(hwnd);
    g_panel_height = metrics_for(g_ui->skins.size() + g_ui->remote_skins.size() + 1).height;
    g_ui->scale = layout_scale(dpi);
    RECT frame{0, 0, static_cast<LONG>(kPanelWidth * g_ui->scale),
        static_cast<LONG>(g_panel_height * g_ui->scale)};
    AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE)), FALSE, 0, dpi);
    SetWindowPos(hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    Ui* ui = g_ui;
    switch (message) {
    case WM_CREATE:
        g_main_window = hwnd; {
        // 皮肤先扫完（reload）才知道面板到底该多高：默认 900 对 11 套皮肤不够，
        // 按旧高度定完尺寸再画，下面一行皮肤就被裁在窗口外面，滚轮也翻不到。
        create_formats(*g_ui);
        reload(*g_ui);
        fit_panel(hwnd);
        ensure_device(*g_ui, hwnd);
        // \u8fdb\u9762\u677f\u5c31\u67e5\u4e00\u6b21\uff1a\u4e0d\u5360\u4e3b\u7ebf\u7a0b\uff0c\u754c\u9762\u5148\u51fa\u6765\u3002
        start_check(hwnd, *g_ui);
        return 0;
    }
    case WM_TIMER:
        if (wparam == 1) {
            if (!ui->skin_busy.empty()) {
                ++ui->spin;
                ui->skin_percent = g_update_percent.load();
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (ui->update == 1 || ui->update == 3) {
                ++ui->spin;
                if (ui->update == 3) ui->update_percent = g_update_percent.load();
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                KillTimer(hwnd, 1);
            }
        }
        return 0;
    case kUpdateChecked: {
        KillTimer(hwnd, 1);
        reload(*ui);
        if (!ui->remote_skins.empty()) resize_panel(hwnd, *ui);
        if (g_update_tag.empty()) {
            ui->update = 5;
            ui->update_note = L"\u67e5\u4e0d\u5230\u6700\u65b0\u7248\u672c\uff08\u7f51\u7edc\u4e0d\u901a\u6216\u8fd8\u6ca1\u6709\u53d1\u5e03\uff09";
        } else if (version_code(g_update_tag) > version_code(OPENIME_VERSION)) {
            // \u8fdb\u6765\u5c31\u81ea\u52a8\u4e0b\uff0c\u4e0d\u8ba9\u4eba\u518d\u70b9\u4e00\u6b21
            ui->update = 2;
            ui->update_tag = g_update_tag;
            start_download(hwnd, *ui);
        } else {
            ui->update = 0;
            ui->update_note = L"\u5df2\u662f\u6700\u65b0\u7248\u672c\uff08" + g_update_tag + L"\uff09";
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case kUpdateFinished: {
        KillTimer(hwnd, 1);
        if (wparam == 2) {
            // 单张皮肤下完：装进本地目录后重新扫一遍，列表里就变成可选项。
            const std::wstring done = ui->skin_busy;
            ui->skin_busy.clear();
            ui->skin_percent = 0;
            g_update_percent = 0;
            reload(*ui);
            resize_panel(hwnd, *ui);
            ui->status = done.empty() ? L"\u76ae\u80a4\u5df2\u4e0b\u8f7d"
                                      : L"\u76ae\u80a4 " + done + L" \u5df2\u4e0b\u8f7d\uff0c\u53ef\u4ee5\u76f4\u63a5\u9009";
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (wparam) {
            ui->update = 4;
            ui->update_percent = 100;
            // 不自动弹资源管理器：下载完只是把包放在那里，点按钮才去看。
            ui->update_note = L"\u5df2\u4e0b\u8f7d " + g_update_tag + L"\uff0c\u89e3\u538b\u540e\u66ff\u6362\u5373\u53ef";
        } else {
            ui->update = 5;
            ui->update_note = L"\u4e0b\u8f7d\u5931\u8d25\uff0c\u53ef\u4ee5\u91cd\u8bd5";
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case kSkinProbe: {
        KillTimer(hwnd, 1);
        ui->modal_busy = 0;
        g_update_percent = 0;
        if (!wparam) {
            ui->modal_note = L"\u8fd9\u4e2a\u5730\u5740\u6253\u4e0d\u5f00\uff0c\u68c0\u67e5\u4e00\u4e0b\u7f51\u7edc\u6216\u94fe\u63a5";
        } else {
            ui->found = parse_skin_assets(g_probe_body);
            if (ui->found.empty())
                ui->modal_note = L"\u8fd9\u4e2a\u5730\u5740\u91cc\u6ca1\u6709 .openime-skin \u6587\u4ef6";
            else
                ui->modal_note = L"\u627e\u5230 " + std::to_wstring(ui->found.size()) + L" \u4e2a\u76ae\u80a4\uff0c\u70b9\u4e00\u4e2a\u5bfc\u5165";
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case kSkinImport: {
        KillTimer(hwnd, 1);
        ui->modal_busy = 0;
        ui->skin_busy.clear();
        ui->skin_percent = 0;
        g_update_percent = 0;
        if (wparam) {
            ui->thumbs.clear();     // 新皮肤可能带来新的预览图
            reload(*ui);
            resize_panel(hwnd, *ui);
            ui->modal = 0;
            ui->found.clear();
            ui->status = L"\u76ae\u80a4\u5df2\u5bfc\u5165\uff0c\u53ef\u4ee5\u76f4\u63a5\u9009";
        } else {
            ui->modal_note = L"\u4e0b\u8f7d\u5931\u8d25\uff0c\u53ef\u4ee5\u91cd\u8bd5";
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (ui->modal) return 0;
        const int delta = GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
        const Metrics metrics = metrics_for(ui->skins.size() + ui->remote_skins.size() + 1);
        const float top = metrics.skins_top + 154.0f;
        const float bottom = top + kSkinRows * 108.0f;
        if (ui->mouse_y < top - 8 || ui->mouse_y > bottom + 8) return 0;
        const size_t cells = ui->skins.size() + ui->remote_skins.size() + 1;
        const int columns = metrics.columns;
        const int rows = std::max(1, static_cast<int>((cells + columns - 1) / columns));
        const int max_scroll = std::max(0, (rows - kSkinRows) * columns);
        ui->skin_scroll = std::max(0, std::min(ui->skin_scroll - delta * columns, max_scroll));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CHAR: {
        if (!ui->modal) break;
        if (wparam == VK_BACK) {
            if (!ui->url_input.empty()) ui->url_input.pop_back();
        } else if (wparam == VK_RETURN) {
            // Enter is handled by WM_KEYDOWN.
        } else if (wparam == 0x16) {           // Ctrl+V
            paste_url(hwnd, *ui);
        } else if (wparam == 0x03) {           // Ctrl+C：整框复制
            copy_text(hwnd, ui->url_input);
        } else if (wparam >= 32 && wparam < 127 && ui->url_input.size() < kUrlMax) {
            ui->url_input.push_back(static_cast<wchar_t>(wparam));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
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
        // 悬停形状靠 hover 判断，这里主动让光标跟着变。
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
    case WM_LBUTTONDOWN: {
        const float x = static_cast<float>(GET_X_LPARAM(lparam)) / ui->scale;
        const float y = static_cast<float>(GET_Y_LPARAM(lparam)) / ui->scale;
        ui->pressed = hit_test(*ui, x, y);
        // 点进地址框就开始接受输入，点别处收回焦点。
        const bool on_url = ui->pressed == kUrlBox;
        if (on_url != ui->url_focus) {
            ui->url_focus = on_url;
            if (on_url) SetTimer(hwnd, 3, 60, nullptr);
            else KillTimer(hwnd, 3);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        const float x = static_cast<float>(GET_X_LPARAM(lparam)) / ui->scale;
        const float y = static_cast<float>(GET_Y_LPARAM(lparam)) / ui->scale;
        const int pressed = ui->pressed;
        ui->pressed = kNone;
        const int id = hit_test(*ui, x, y);
        // 只有按下和松开落在同一个控件上才算一次点击。
        if (id && id == pressed) act(*ui, id, hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && ui) {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(hwnd, &cursor);
            const int id = hit_test(*ui, cursor.x / ui->scale, cursor.y / ui->scale);
            if (id == kUrlBox) {
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                return TRUE;
            }
            if (id) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            if (ui->modal) {
                ui->modal = 0;
                ui->found.clear();
                ui->modal_busy = 0;
                ui->url_focus = false;
                KillTimer(hwnd, 3);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                DestroyWindow(hwnd);
            }
        }
        if (ui->modal) {
            // TranslateMessage delivers Backspace as WM_CHAR.
            if (wparam == VK_BACK) return 0;
            if (wparam == VK_INSERT && GetKeyState(VK_SHIFT) < 0) {   // Shift+Insert 不产生 WM_CHAR
                paste_url(hwnd, *ui);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wparam == VK_DELETE) {
                ui->url_input.clear();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wparam == VK_RETURN) {
                start_skin_probe(hwnd, *ui);
                return 0;
            }
        }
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
bool render_shot(const std::wstring& path, int press, float hover_x = -1.0f, float hover_y = -1.0f, bool focus_url = false, const std::wstring& preset_url = L"") {
    g_force_caret = true;  // 截图时插入符固定为“亮”
    const int width = 880;
    const int height = static_cast<int>(g_panel_height);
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
        // 鼠标位置与焦点可以伪造，这样才能离屏截到悬停/聚焦的样式。
        ui.mouse_x = hover_x;
        ui.mouse_y = hover_y;
        ui.url_focus = focus_url;
        if (!preset_url.empty()) ui.url_input = preset_url;
        paint(ui);
        if (press >= 0) {
            act(ui, press, nullptr);
            reload(ui);
            paint(ui);
        }
        if (hover_x >= 0 || focus_url || !preset_url.empty()) {
            ui.mouse_x = hover_x;
            ui.mouse_y = hover_y;
            ui.url_focus = focus_url;
            // act(press) 打开弹窗时会把输入清空，所以预填要放在它之后。
            if (!preset_url.empty()) ui.url_input = preset_url;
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

// lpCmdLine 是「程序名之后」那一段，开头常常带一个空格（PowerShell 的
// Start-Process、Inno 的 Exec 都是这样）。原来直接 wcscmp，参数永远对不上，
// 结果 --enable-profile 被当成「打开设置面板」，装包脚本等的是一个永远不退出
// 的 GUI，等于把安装挂死。
static bool has_switch(PCWSTR command, PCWSTR name) {
    if (!command) return false;
    while (*command == L' ' || *command == L'\t') ++command;
    const size_t length = wcslen(name);
    if (_wcsnicmp(command, name, length) != 0) return false;
    const wchar_t rest = command[length];
    return rest == L'\0' || rest == L' ' || rest == L'\t';
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command, int show) {
    // 装包程序是 32 位的，加载不了 64 位的 LocalPinyin.dll；注册 / 反注册交给本程序（64 位、asInvoker，
    // 装包本身已经提权，不会多一次 UAC）。DLL 在本程序上一级目录：{app}\settings\.. = {app}。
    if (has_switch(command, L"--register") || has_switch(command, L"--unregister")) {
        wchar_t path[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (!length || length >= MAX_PATH) return 2;
        for (int up = 0; up < 2; ++up) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (!slash) return 2;
            *slash = L'\0';
        }
        if (wcscat_s(path, L"\\LocalPinyin.dll") != 0) return 2;
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        HMODULE dll = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
        if (dll) {
            using Entry = HRESULT (STDAPICALLTYPE*)();
            const auto entry = reinterpret_cast<Entry>(GetProcAddress(dll,
                has_switch(command, L"--register") ? "DllRegisterServer" : "DllUnregisterServer"));
            hr = entry ? entry() : E_NOINTERFACE;
            FreeLibrary(dll);
        }
        if (SUCCEEDED(com)) CoUninitialize();
        return SUCCEEDED(hr) ? 0 : 3;
    }
    if (has_switch(command, L"--enable-profile") || has_switch(command, L"--disable-profile")) {
        HMODULE input = LoadLibraryExW(L"input.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!input) return 1;
        using LayoutAction = BOOL (WINAPI*)(LPCWSTR, DWORD);
        auto action = reinterpret_cast<LayoutAction>(GetProcAddress(input, "InstallLayoutOrTip"));
        constexpr wchar_t profile[] = L"0x0804:{D82DB557-F1DE-4FAD-9EB9-EC300FFC059A}"
                                      L"{9CC05222-FB72-425E-9002-AE6ACDAF94F6}";
        const bool ok = action && action(profile, has_switch(command, L"--disable-profile") ? 1 : 0);
        FreeLibrary(input);
        return ok ? 0 : 1;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // WIC 解码皮肤缩略图要走 COM；显式初始化，别指望 OLE 自动起来。
    (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&g_text));

    int arg_count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &arg_count);
    if (arg_count >= 3 && std::wstring(arguments[1]) == L"--shot") {
        int press = -1;
        float hover_x = -1.0f, hover_y = -1.0f;
        bool focus_url = false;
        std::wstring preset_url;
        for (int i = 3; i < arg_count;) {
            const std::wstring flag = arguments[i];
            if (flag == L"--focus") {
                focus_url = true;
                ++i;
                continue;
            }
            if (flag == L"--url" && i + 1 < arg_count) {
                preset_url = arguments[i + 1];
                ++i;
                continue;
            }
            if (i + 1 >= arg_count) break;
            if (flag == L"--press") press = _wtoi(arguments[i + 1]);
            else if (flag == L"--point") {
                const std::wstring pair = arguments[i + 1];
                const size_t comma = pair.find(L',');
                if (comma != std::wstring::npos) {
                    hover_x = static_cast<float>(_wtoi(pair.substr(0, comma).c_str()));
                    hover_y = static_cast<float>(_wtoi(pair.substr(comma + 1).c_str()));
                }
            }
            i += 2;
        }
        const bool ok = render_shot(arguments[2], press, hover_x, hover_y, focus_url, preset_url);
        LocalFree(arguments);
        if (g_text) g_text->Release();
        if (g_d2d) g_d2d->Release();
        return ok ? 0 : 1;
    }
    // --check：不开窗口，直接把更新检查的结果打出来，给脚本和排查用。
    if (arg_count >= 2 && std::wstring(arguments[1]) == L"--check") {
        std::string body;
        const bool ok = http_request(update_endpoint(), nullptr, nullptr, &body);
        const std::wstring tag = ok ? extract_between(body, "\"tag_name\"") : std::wstring();
        const int local = version_code(OPENIME_VERSION);
        const int remote = version_code(tag);
        std::wstring line = std::wstring(L"local ") + OPENIME_VERSION + L" remote " + (tag.empty() ? L"?" : tag)
            + (remote > local ? L" -> newer" : L" -> up to date") + L"\n";
        if (ok) {
            scan_release(body);
            line += std::wstring(L"assets: core=") + (g_core_url.empty() ? L"no" : L"yes")
                + L" skins=" + std::to_wstring(g_remote_skins.size()) + L"\n";
            line += L"names:";
            for (const auto& entry : g_remote_skins) line += L" " + entry.first;
            line += L"\n";
            // 本地面板会显示成“需下载”的那几个：名字和文件名都没对上才算。
            const std::vector<Skin> installed_skins = find_skins();
            line += L"pending:";
            for (const auto& entry : g_remote_skins) {
                const std::wstring stem = asset_name(entry.second);
                bool installed = false;
                for (const Skin& skin : installed_skins) {
                    if (skin.label == entry.first) installed = true;
                    std::wstring file = skin.path;
                    const size_t slash = file.find_last_of(L"\\");
                    if (slash != std::wstring::npos) file.erase(0, slash + 1);
                    const size_t dot = file.rfind(L'.');
                    if (dot != std::wstring::npos) file.erase(dot);
                    if (file == stem) installed = true;
                }
                if (!installed) line += L" " + entry.first;
            }
            line += L"\n";
        }
        // GUI 子系统没有控制台，结果落文件（默认 %TEMP%\openime-update-check.txt）。
        std::wstring out = arg_count >= 3 ? std::wstring(arguments[2]) : std::wstring();
        if (out.empty()) {
            wchar_t temp[MAX_PATH]{};
            GetTempPathW(MAX_PATH, temp);
            out = std::wstring(temp) + L"openime-update-check.txt";
        }
        if (HANDLE file = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL, nullptr)) {
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()),
                nullptr, 0, nullptr, nullptr);
            std::string utf8(static_cast<size_t>(bytes), '\0');
            WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()), utf8.data(), bytes,
                nullptr, nullptr);
            DWORD written = 0;
            WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
            CloseHandle(file);
        }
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
    RECT frame{0, 0, static_cast<LONG>(kPanelWidth * ui_scale), static_cast<LONG>(g_panel_height * ui_scale)};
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

