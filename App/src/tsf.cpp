// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include "candidate_popup.h"
#include "rime_backend.h"
#include "version.h"
#include "skin_history.h"
#include "crash_log.h"
#include <windows.h>
#include <msctf.h>
#include <ctffunc.h>
#include <oleauto.h>
#include <olectl.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <new>
#include <utility>
#include <cstdio>

using Microsoft::WRL::ComPtr;
namespace {
constexpr CLSID service = {0xd82db557,0xf1de,0x4fad,{0x9e,0xb9,0xec,0x30,0x0f,0xfc,0x05,0x9a}};
constexpr GUID profile = {0x9cc05222,0xfb72,0x425e,{0x90,0x02,0xae,0x6a,0xcd,0xaf,0x94,0xf6}};
constexpr GUID toggle_language_key = {0x837e422f,0xc36c,0x4bc0,{0xb2,0xce,0x47,0x05,0xe6,0x2b,0xed,0xb3}};
constexpr TF_PRESERVEDKEY ctrl_space{VK_SPACE, TF_MOD_CONTROL};
constexpr LANGID language = 0x0804;
constexpr wchar_t name[] = L"OpenIME 拼音";
HMODULE module;
std::atomic<long> objects{0};

ComPtr<ITfTextInputProcessorEx> load_published_processor() {
    wchar_t path[32768]{};
    const DWORD length = GetModuleFileNameW(module, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return {};
    const std::wstring current(path, length);
    const auto slash = current.find_last_of(L'\\');
    if (slash == std::wstring::npos) return {};
    const std::wstring directory = current.substr(0, slash + 1) + L"reload\\";
    FILE* marker = nullptr;
    if (_wfopen_s(&marker, (directory + L"current.txt").c_str(), L"rb") != 0 || !marker) return {};
    char bytes[65]{};
    const size_t size = fread(bytes, 1, sizeof(bytes), marker);
    fclose(marker);
    if (size != 32) return {};
    for (size_t i = 0; i < size; ++i) {
        const char ch = bytes[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return {};
    }
    const auto dll = directory + std::wstring(bytes, bytes + size) + L"\\LocalPinyin.dll";
    HMODULE loaded = LoadLibraryExW(dll.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!loaded) return {};
    const auto get_factory = reinterpret_cast<decltype(&DllGetClassObject)>(
        GetProcAddress(loaded, "DllGetClassObject"));
    ComPtr<IClassFactory> factory;
    ComPtr<ITfTextInputProcessorEx> processor;
    HMODULE pinned = nullptr;
    if (get_factory && SUCCEEDED(get_factory(service, IID_PPV_ARGS(&factory)))
        && SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&processor)))) {
        // A generation can initialize librime and keep process-wide callbacks alive.
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, dll.c_str(), &pinned)) processor.Reset();
    }
    factory.Reset();
    FreeLibrary(loaded);
    return processor;
}

bool is_shift(WPARAM key) {
    return key == VK_SHIFT || key == VK_LSHIFT || key == VK_RSHIFT;
}

bool modifier_down(int key) {
    return ((GetKeyState(key) | GetAsyncKeyState(key)) & 0x8000) != 0;
}

bool is_ctrl_space(WPARAM key) {
    return key == VK_SPACE && modifier_down(VK_CONTROL) && !modifier_down(VK_SHIFT)
        && !modifier_down(VK_MENU) && !modifier_down(VK_LWIN) && !modifier_down(VK_RWIN);
}

bool popup_preedit_host() {
    wchar_t path[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, path, MAX_PATH)) {
        const wchar_t* slash = wcsrchr(path, L'\\');
        const wchar_t* exe = slash ? slash + 1 : path;
        if (!_wcsicmp(exe, L"Weixin.exe") || !_wcsicmp(exe, L"WeChat.exe")) return true;
    }
    wchar_t window_class[64]{};
    if (!GetClassNameW(GetForegroundWindow(), window_class, ARRAYSIZE(window_class))) return false;
    const std::wstring_view class_name(window_class);
    return class_name.starts_with(L"Chrome_WidgetWin_") || class_name == L"MozillaWindowClass";
}

template<class Interface>
class Counted : public Interface {
public:
    Counted() { ++objects; }
    virtual ~Counted() { --objects; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = --refs_;
        if (!remaining) delete this;
        return remaining;
    }
private:
    std::atomic<ULONG> refs_{1};
};

class Insert final : public Counted<ITfEditSession> {
public:
    Insert(ITfContext* context, const std::wstring& text, bool learn, std::string code = {})
        : context_(context), text_(text), learn_(learn), code_(std::move(code)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfEditSession) return E_NOINTERFACE;
        *out = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
        ComPtr<ITfInsertAtSelection> insertion;
        HRESULT hr = context_.As(&insertion);
        if (FAILED(hr)) return hr;
        ComPtr<ITfRange> inserted;
        hr = insertion->InsertTextAtSelection(cookie, 0, text_.c_str(),
            static_cast<LONG>(text_.size()), &inserted);
        if (FAILED(hr)) return hr;
        if (inserted && SUCCEEDED(inserted->Collapse(cookie, TF_ANCHOR_END))) {
            const TF_SELECTION selection{inserted.Get(), {TF_AE_END, FALSE}};
            context_->SetSelection(cookie, 1, &selection);
        }
        if (learn_) {
            pinyin::learn(code_, text_);
            pinyin::note_commit(text_);
        }
        return S_OK;
    }
private:
    ComPtr<ITfContext> context_;
    std::wstring text_;
    bool learn_;
    std::string code_;
};

// 组字不进 TSF 组合，直接当普通文本写进文档：每一键都把「上次写的 n 个字符」
// 换成新的字符串。组合（ITfComposition）要求宿主配合，实测在不少宿主里
// range 会漂、残留下半截代理对（看到的就是一堆生僻符号），所以这里只用
// 选区 + SetText 这两件确定性最高的事。
class Replace final : public Counted<ITfEditSession> {
public:
    // expect = 上一次写进文档的那串字符。写入前先读回来核对，对不上就说明
    // 光标已经不在我们以为的地方（宿主移动过、别的输入法抢过），这时宁可不写，
    // 也不要按错误的长度去删别人的文字。
    Replace(ITfContext* context, std::wstring text, std::wstring expect, bool learn, std::string code,
        void (*note)(const char*, long, long, long))
        : context_(context), text_(std::move(text)), expect_(std::move(expect)),
          learn_(learn), code_(std::move(code)), note_(note) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfEditSession) return E_NOINTERFACE;
        *out = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT outcome() const { return outcome_; }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override { return outcome_ = replace(cookie); }
private:
    HRESULT replace(TfEditCookie cookie) {
        TF_SELECTION selection{};
        ULONG fetched = 0;
        HRESULT hr = context_->GetSelection(cookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched);
        ComPtr<ITfRange> range;
        range.Attach(selection.range);
        if (FAILED(hr) || fetched != 1 || !range) {
            note_("fail-selection", hr, fetched, 0);
            return FAILED(hr) ? hr : E_FAIL;
        }
        if (!expect_.empty()) {
            BOOL empty = FALSE;
            LONG moved = 0;
            const LONG length = static_cast<LONG>(expect_.size());
            wchar_t buffer[256]{};
            ULONG got = 0;
            if (expect_.size() >= std::size(buffer)
                || FAILED(range->IsEmpty(cookie, &empty)) || !empty
                || FAILED(range->ShiftStart(cookie, -length, &moved, nullptr)) || moved != -length
                || FAILED(range->GetText(cookie, 0, buffer, static_cast<ULONG>(std::size(buffer)), &got))
                || got != static_cast<ULONG>(length)
                || std::wstring_view(buffer, got) != expect_) {
                note_("drift", length, moved, static_cast<long>(got));
                return S_FALSE;
            }
        }
        hr = range->SetText(cookie, 0, text_.c_str(), static_cast<LONG>(text_.size()));
        if (FAILED(hr)) { note_("fail-text", hr, 0, static_cast<long>(text_.size())); return hr; }
        if (SUCCEEDED(range->Collapse(cookie, TF_ANCHOR_END))) {
            const TF_SELECTION after{range.Get(), {TF_AE_END, FALSE}};
            context_->SetSelection(cookie, 1, &after);
        }
        if (learn_ && !text_.empty()) {
            pinyin::learn(code_, text_);
            pinyin::note_commit(text_);
        }
        return S_OK;
    }
    HRESULT outcome_ = E_PENDING;
    ComPtr<ITfContext> context_;
    std::wstring text_;
    std::wstring expect_;
    bool learn_;
    std::string code_;
    void (*note_)(const char*, long, long, long);
};

class ReadCaret final : public Counted<ITfEditSession> {
public:
    explicit ReadCaret(ITfContext* context) : context_(context) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfEditSession) return E_NOINTERFACE;
        *out = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
        ComPtr<ITfContextView> view;
        HRESULT hr = context_->GetActiveView(&view);
        if (FAILED(hr) || !view) return FAILED(hr) ? hr : S_FALSE;
        view->GetWnd(&window);
        TF_SELECTION selection{};
        ULONG count = 0;
        hr = context_->GetSelection(cookie, TF_DEFAULT_SELECTION, 1, &selection, &count);
        ComPtr<ITfRange> range;
        range.Attach(selection.range);
        if (FAILED(hr) || count != 1 || !range) return FAILED(hr) ? hr : S_FALSE;
        hr = range->Collapse(cookie, selection.style.ase == TF_AE_START ? TF_ANCHOR_START : TF_ANCHOR_END);
        if (FAILED(hr)) return hr;
        RECT bounds{};
        BOOL clipped = FALSE;
        hr = view->GetTextExt(cookie, range.Get(), &bounds, &clipped);
        if (FAILED(hr)) return hr;
        if (clipped || bounds.bottom <= bounds.top) return S_FALSE;
        position = {bounds.left, bounds.bottom};
        return S_OK;
    }

    POINT position{};
    HWND window{};
private:
    ComPtr<ITfContext> context_;
};

class CompositionLifetime final : public Counted<ITfCompositionSink> {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfCompositionSink) return E_NOINTERFACE;
        *out = static_cast<ITfCompositionSink*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnCompositionTerminated(TfEditCookie, ITfComposition*) override {
        terminated = true;
        return S_OK;
    }
    bool terminated = false;
};

class CompositionEdit final : public Counted<ITfEditSession> {
public:
    CompositionEdit(ITfContext* context, ITfComposition* composition, std::wstring text, std::wstring expected,
        bool finish, bool learn, std::string code)
        : context_(context), composition_(composition), text_(std::move(text)), expected_(std::move(expected)), finish_(finish),
          learn_(learn), code_(std::move(code)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfEditSession) return E_NOINTERFACE;
        *out = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    ITfComposition* composition() const { return composition_.Get(); }
    CompositionLifetime* lifetime() const { return lifetime_.Get(); }
    bool lost_range() const { return lost_range_; }
    long phase() const { return phase_; }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
        const bool opening = !composition_;
        if (opening) {
            ComPtr<ITfContextComposition> host;
            HRESULT hr = context_.As(&host);
            if (FAILED(hr)) return hr;
            phase_ = 1;
            ComPtr<ITfInsertAtSelection> insertion;
            hr = context_.As(&insertion);
            if (FAILED(hr)) return hr;
            ComPtr<ITfRange> range;
            hr = insertion->InsertTextAtSelection(cookie, TF_IAS_QUERYONLY, nullptr, 0, &range);
            if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;
            phase_ = 2;
            lifetime_.Attach(new CompositionLifetime);
            hr = host->StartComposition(cookie, range.Get(), lifetime_.Get(), &composition_);
            if (FAILED(hr) || !composition_) return FAILED(hr) ? hr : E_FAIL;
        }
        ComPtr<ITfRange> range;
        phase_ = 3;
        HRESULT hr = composition_->GetRange(&range);
        lost_range_ = FAILED(hr) || !range;
        if (!lost_range_ && !opening) {
            wchar_t current[64]{};
            ULONG length = 0;
            hr = range->GetText(cookie, 0, current, ARRAYSIZE(current), &length);
            if (FAILED(hr)) return hr;
            if (std::wstring_view(current, length) != expected_) {
                if (finish_ && text_.empty()) return composition_->EndComposition(cookie);
                return E_FAIL;
            }
        }
        phase_ = 4;
        if (SUCCEEDED(hr) && range)
            hr = range->SetText(cookie, 0, text_.c_str(), static_cast<LONG>(text_.size()));
        else if (SUCCEEDED(hr))
            hr = E_FAIL;
        if (FAILED(hr)) {
            if (opening) composition_->EndComposition(cookie);
            return hr;
        }
        ComPtr<ITfRange> caret_range;
        if (SUCCEEDED(range->Clone(&caret_range)) && SUCCEEDED(caret_range->Collapse(cookie, TF_ANCHOR_END))) {
            const TF_SELECTION caret{caret_range.Get(), {TF_AE_NONE, FALSE}};
            context_->SetSelection(cookie, 1, &caret);
        }
        if (!finish_) return S_OK;
        hr = composition_->EndComposition(cookie);
        if (SUCCEEDED(hr) && learn_) {
            pinyin::learn(code_, text_);
            pinyin::note_commit(text_);
        }
        return hr;
    }
private:
    ComPtr<ITfContext> context_;
    ComPtr<ITfComposition> composition_;
    ComPtr<CompositionLifetime> lifetime_;
    std::wstring text_;
    std::wstring expected_;
    bool finish_;
    bool learn_;
    std::string code_;
    bool lost_range_ = false;
    long phase_ = 0;
};

struct NewSkinMenuRow {
    const std::wstring& label;
    HFONT font;
    UINT dpi;
    int scale(int pixels) const { return MulDiv(pixels, dpi, 96); }
};

LRESULT CALLBACK draw_mode_menu(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_MEASUREITEM) {
        auto& measure = *reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
        if (measure.CtlType == ODT_MENU && measure.itemData) {
            const auto& row = *reinterpret_cast<const NewSkinMenuRow*>(measure.itemData);
            HDC dc = GetDC(window);
            SIZE text{};
            if (dc) {
                const auto old = SelectObject(dc, row.font);
                GetTextExtentPoint32W(dc, row.label.c_str(), static_cast<int>(row.label.size()), &text);
                SelectObject(dc, old);
                ReleaseDC(window, dc);
            }
            measure.itemWidth = text.cx + row.scale(63);
            measure.itemHeight = std::max(static_cast<int>(text.cy) + row.scale(6), row.scale(25));
            return TRUE;
        }
    } else if (message == WM_DRAWITEM) {
        const auto& draw = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        if (draw.CtlType == ODT_MENU && draw.itemData) {
            const auto& row = *reinterpret_cast<const NewSkinMenuRow*>(draw.itemData);
            const bool selected = (draw.itemState & ODS_SELECTED) != 0;
            FillRect(draw.hDC, &draw.rcItem, GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_MENU));
            const int state = SaveDC(draw.hDC);
            SelectObject(draw.hDC, row.font);
            SetBkMode(draw.hDC, TRANSPARENT);
            SetTextColor(draw.hDC, GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT));
            RECT badge = draw.rcItem;
            badge.right -= row.scale(10);
            badge.left = badge.right - row.scale(24);
            badge.top += (badge.bottom - badge.top - row.scale(17)) / 2;
            badge.bottom = badge.top + row.scale(17);
            RECT title = draw.rcItem;
            title.left += row.scale(8);
            title.right = badge.left - row.scale(8);
            DrawTextW(draw.hDC, row.label.c_str(), -1, &title, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            if (const HBRUSH green = CreateSolidBrush(RGB(22, 121, 67))) {
                FillRect(draw.hDC, &badge, green);
                DeleteObject(green);
            }
            SetTextColor(draw.hDC, RGB(255, 255, 255));
            DrawTextW(draw.hDC, L"新", 1, &badge, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
            if (state) RestoreDC(draw.hDC, state);
            return TRUE;
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

class ModeMenu final : public Counted<ITfLangBarItemButton>, public ITfSource {
public:
    explicit ModeMenu(std::function<void()> toggle) : toggle_(std::move(toggle)) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return Counted::AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return Counted::Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ITfLangBarItem || iid == IID_ITfLangBarItemButton)
            *out = static_cast<ITfLangBarItemButton*>(this);
        else if (iid == IID_ITfSource) *out = static_cast<ITfSource*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetInfo(TF_LANGBARITEMINFO* info) override {
        *info = {};
        info->clsidService = service;
        info->guidItem = GUID_LBI_INPUTMODE;
        info->dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY | TF_LBI_STYLE_TEXTCOLORICON;
        wcscpy_s(info->szDescription, L"OpenIME 菜单");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(DWORD* status) override {
        *status = hidden_ ? TF_LBI_STATUS_HIDDEN : 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Show(BOOL visible) override {
        hidden_ = !visible;
        if (sink_) sink_->OnUpdate(TF_LBI_STATUS);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTooltipString(BSTR* tip) override {
        *tip = SysAllocString(L"OpenIME 菜单");
        return *tip ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetText(BSTR* text) override {
        *text = SysAllocString(chinese_ ? L"中" : L"英");
        return *text ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetIcon(HICON* icon) override {
        *icon = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(chinese_ ? 102 : 103),
            IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        return *icon ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE InitMenu(ITfMenu* menu) override {
        if (!menu) return E_INVALIDARG;
        refresh_entries();
        for (UINT id = 1; id <= 1 + openime::skins::history_limit; ++id) {
            const auto label = menu_label(id) + (id == 2 && has_new_skin_ ? L"\t新" : L"");
            const DWORD flags = id > 1 && id - 2 >= entries_.size() ? TF_LBMENUF_GRAYED : 0;
            const HRESULT hr = menu->AddMenuItem(id, flags, nullptr, nullptr, label.c_str(),
                static_cast<ULONG>(label.size()), nullptr);
            if (FAILED(hr)) return hr;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnMenuSelect(UINT id) override {
        if (!toggle_) return S_FALSE;
        if (id == 1) toggle_();
        else if (id >= 2 && id - 2 < entries_.size()) {
            if (!openime::skins::apply(entries_[id - 2], candidate_skin_file())) return E_FAIL;
        } else return S_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnClick(TfLBIClick, POINT point, const RECT*) override {
        if (!toggle_) return S_FALSE;
        HWND host = GetFocus();
        if (!host) host = GetForegroundWindow();
        if (!host) return S_FALSE;
        HMENU menu = CreatePopupMenu();
        if (!menu) return E_FAIL;
        refresh_entries();
        HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
            point.x, point.y, 0, 0, nullptr, nullptr, nullptr, nullptr);
        if (owner && !SetWindowLongPtrW(owner, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(draw_mode_menu))) {
            DestroyWindow(owner);
            owner = nullptr;
        }
        const UINT dpi = GetDpiForWindow(host);
        NONCLIENTMETRICSW metrics{sizeof(metrics)};
        HFONT font = nullptr;
        if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi ? dpi : 96))
            font = CreateFontIndirectW(&metrics.lfMenuFont);
        const std::wstring newest = menu_label(2);
        const NewSkinMenuRow row{newest, font ? font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT)), dpi ? dpi : 96};
        for (UINT id = 1; id <= 1 + openime::skins::history_limit; ++id) {
            const bool is_new = id == 2 && has_new_skin_;
            if (is_new && owner) {
                MENUITEMINFOW item{sizeof(item)};
                item.fMask = MIIM_FTYPE | MIIM_ID | MIIM_DATA | MIIM_STRING;
                item.fType = MFT_OWNERDRAW;
                item.wID = id;
                item.dwItemData = reinterpret_cast<ULONG_PTR>(&row);
                item.dwTypeData = const_cast<wchar_t*>(newest.c_str());
                if (InsertMenuItemW(menu, id - 1, TRUE, &item)) continue;
            }
            const auto label = menu_label(id) + (is_new ? L"\t新" : L"");
            const UINT flags = id > 1 && id - 2 >= entries_.size() ? MF_GRAYED : MF_ENABLED;
            AppendMenuW(menu, MF_STRING | flags, id, label.c_str());
        }
        const UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_BOTTOMALIGN,
            point.x, point.y, 0, owner ? owner : host, nullptr);
        DestroyMenu(menu);
        if (owner) DestroyWindow(owner);
        if (font) DeleteObject(font);
        return chosen ? OnMenuSelect(chosen) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE AdviseSink(REFIID iid, IUnknown* source, DWORD* cookie) override {
        if (iid != IID_ITfLangBarItemSink || !source || !cookie) return E_INVALIDARG;
        if (sink_) return CONNECT_E_ADVISELIMIT;
        const HRESULT hr = source->QueryInterface(IID_PPV_ARGS(&sink_));
        if (SUCCEEDED(hr)) *cookie = 1;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE UnadviseSink(DWORD cookie) override {
        if (cookie != 1 || !sink_) return CONNECT_E_NOCONNECTION;
        sink_.Reset();
        return S_OK;
    }
    void update_mode(bool chinese) {
        chinese_ = chinese;
        if (sink_) sink_->OnUpdate(TF_LBI_ICON | TF_LBI_TEXT);
    }
    void disconnect() { toggle_ = {}; }
private:
    void refresh_entries() {
        entries_ = openime::skins::recent();
        auto next = openime::skins::next_new(candidate_skin_file(), entries_);
        has_new_skin_ = !next.path.empty();
        if (has_new_skin_) entries_.insert(entries_.begin(), std::move(next));
        if (entries_.size() > openime::skins::history_limit) entries_.resize(openime::skins::history_limit);
    }
    std::wstring menu_label(UINT id) const {
        if (id == 1) return chinese_ ? L"中英切换 · 切到英文" : L"中英切换 · 切到中文";
        return id - 2 < entries_.size() ? entries_[id - 2].label : L"暂无最近使用的皮肤";
    }
    std::function<void()> toggle_;
    ComPtr<ITfLangBarItemSink> sink_;
    std::vector<openime::skins::Entry> entries_;
    bool has_new_skin_ = false;
    bool chinese_ = true;
    bool hidden_ = false;
};

class Input final : public Counted<ITfTextInputProcessorEx>, public ITfKeyEventSink,
    public ITfThreadMgrEventSink, public ITfThreadFocusSink, public ITfCompartmentEventSink {
public:
    Input() : popup_(select_with_mouse, this, dismiss_popup) { popup_.set_page_handler(page_with_mouse); }
    ~Input() override {
        if (mode_menu_) mode_menu_->disconnect();
        stop_shortcut_hook();
        clear();
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return Counted::AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return Counted::Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ITfTextInputProcessor)
            *out = static_cast<ITfTextInputProcessor*>(this);
        else if (iid == IID_ITfTextInputProcessorEx) *out = static_cast<ITfTextInputProcessorEx*>(this);
        else if (iid == IID_ITfKeyEventSink) *out = static_cast<ITfKeyEventSink*>(this);
        else if (iid == IID_ITfThreadMgrEventSink) *out = static_cast<ITfThreadMgrEventSink*>(this);
        else if (iid == IID_ITfThreadFocusSink) *out = static_cast<ITfThreadFocusSink*>(this);
        else if (iid == IID_ITfCompartmentEventSink) *out = static_cast<ITfCompartmentEventSink*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Activate(ITfThreadMgr* manager, TfClientId id) override {
        return ActivateEx(manager, id, 0);
    }
    HRESULT STDMETHODCALLTYPE ActivateEx(ITfThreadMgr* manager, TfClientId id, DWORD flags) override {
        if (!manager) return E_INVALIDARG;
        if (auto published = load_published_processor()) {
            const HRESULT updated = published->ActivateEx(manager, id, flags);
            if (SUCCEEDED(updated)) {
                published_processor_ = std::move(published);
                return updated;
            }
        }
        immersive_ = (flags & TF_TMF_IMMERSIVEMODE) != 0;
        HRESULT hr = manager->QueryInterface(IID_PPV_ARGS(&keys_));
        if (FAILED(hr)) return hr;
        hr = keys_->AdviseKeyEventSink(id, this, TRUE);
        if (FAILED(hr)) {
            keys_.Reset();
            return hr;
        }
        id_ = id;
        constexpr wchar_t description[] = L"OpenIME 中英文切换";
        const HRESULT shortcut = keys_->PreserveKey(id_, toggle_language_key, &ctrl_space,
            description, ARRAYSIZE(description) - 1);
        ctrl_space_registered_ = SUCCEEDED(shortcut);
        if (!ctrl_space_registered_) note("shortcut-register-fail", shortcut);
        // Warm the popup's d2d device while the user is still idle; otherwise
        // the first keystroke pays ~150 ms for it.
        popup_.warm_up_soon();
        // 把当前加载的版本写进 tsf.log：出问题时先看这一行，就知道宿主持有的
        // 是哪一个包，不用再靠"感觉没生效"猜。
        note("build " OPENIME_VERSION_UTF8);
        // 皮肤里带动作的装饰图层被点中时回到这里：不抢焦点，只切自己的状态。
        popup_.set_stage_action([this](const std::string& action) {
            if (action == "toggle") {
                chinese_ = !chinese_;
                if (mode_menu_) mode_menu_->update_mode(chinese_);
                popup_.flash_text(chinese_ ? L"\u4e2d\u6587\u8f93\u5165" : L"\u82f1\u6587\u8f93\u5165",
                    chinese_ ? L"\u4e2d" : L"\u82f1", chinese_ ? "cn" : "en");
            } else if (action == "traditional") {
                traditional_ = !traditional_;
                pinyin::rime_set_option("traditional", traditional_);
                popup_.flash_text(traditional_ ? L"\u7e41\u9ad4" : L"\u7b80\u4f53",
                    traditional_ ? L"\u7e41" : L"\u7b80", "trad");
            }
        });
        // Apply the persisted defaults the settings app writes.
        traditional_ = pinyin::traditional_enabled();
        pinyin::rime_set_option("traditional", traditional_);
        popup_.set_effects(pinyin::animations_enabled());
        hr = advise_focus(manager);
        if (FAILED(hr)) Deactivate();
        else {
            advise_open_mode(manager);
            if (!immersive_) start_shortcut_hook();
            if (SUCCEEDED(manager->QueryInterface(IID_PPV_ARGS(&langbar_)))) {
                mode_menu_.Attach(new ModeMenu([this] { toggle_language(); }));
                mode_menu_->update_mode(chinese_);
                if (FAILED(langbar_->AddItem(mode_menu_.Get()))) {
                    mode_menu_.Reset();
                    langbar_.Reset();
                }
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Deactivate() override {
        if (published_processor_) {
            auto published = std::move(published_processor_);
            return published->Deactivate();
        }
        stop_shortcut_hook();
        if (mode_menu_) {
            mode_menu_->disconnect();
            langbar_->RemoveItem(mode_menu_.Get());
            mode_menu_.Reset();
            langbar_.Reset();
        }
        if (open_mode_source_) {
            open_mode_source_->UnadviseSink(std::exchange(open_mode_cookie_, TF_INVALID_COOKIE));
            open_mode_source_.Reset();
        }
        clear();
        if (focus_source_) {
            if (focus_cookie_ != TF_INVALID_COOKIE)
                focus_source_->UnadviseSink(std::exchange(focus_cookie_, TF_INVALID_COOKIE));
            if (document_cookie_ != TF_INVALID_COOKIE)
                focus_source_->UnadviseSink(std::exchange(document_cookie_, TF_INVALID_COOKIE));
            focus_source_.Reset();
        }
        if (keys_) {
            if (std::exchange(ctrl_space_registered_, false))
                keys_->UnpreserveKey(toggle_language_key, &ctrl_space);
            keys_->UnadviseKeyEventSink(id_);
        }
        keys_.Reset();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnChange(REFGUID compartment) override {
        if (compartment == GUID_COMPARTMENT_KEYBOARD_OPENCLOSE
            && open_mode_cookie_ != TF_INVALID_COOKIE && modifier_down(VK_CONTROL)
            && shortcut_in_foreground()) {
            // Let TSF finish its own mode change before editing the pending text.
            if (!shortcut_window_ || !PostMessageW(shortcut_window_, dispatch_shortcut, TRUE, 0))
                handle_ctrl_space(true);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnInitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnUninitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnSetFocus(ITfDocumentMgr* focus, ITfDocumentMgr* previous) override {
        if (focus != previous) clear();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPushContext(ITfContext*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPopContext(ITfContext* context) override {
        if (context == context_.Get()) clear();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnSetThreadFocus() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnKillThreadFocus() override {
        clear();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnSetFocus(BOOL foreground) override {
        if (!foreground) clear();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnTestKeyDown(ITfContext* context, WPARAM key, LPARAM, BOOL* eaten) override {
        if (is_shift(key)) shift_consumed_ = false;
        else if (modifier_down(VK_SHIFT)) shift_consumed_ = true;
        *eaten = is_ctrl_space(key) || accepts(context, key);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnTestKeyUp(ITfContext*, WPARAM key, LPARAM, BOOL* eaten) override {
        *eaten = is_shift(key) && !shift_consumed_ && !modifier_down(VK_CONTROL)
            && !modifier_down(VK_MENU) && !modifier_down(VK_LWIN) && !modifier_down(VK_RWIN);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnKeyUp(ITfContext*, WPARAM key, LPARAM, BOOL* eaten) override {
        *eaten = FALSE;
        // A bare Shift tap flips between Chinese and English the way every
        // mainstream IME does; Shift used as a modifier is left alone.
        if (is_shift(key)) {
            if (!shift_consumed_ && !modifier_down(VK_CONTROL) && !modifier_down(VK_MENU)
                && !modifier_down(VK_LWIN) && !modifier_down(VK_RWIN)) {
                *eaten = TRUE;
                note("shortcut-shift", static_cast<long>(code_.size()));
                toggle_language();
            }
            shift_consumed_ = false;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPreservedKey(ITfContext*, REFGUID key, BOOL* eaten) override {
        *eaten = key == toggle_language_key;
        if (*eaten) {
            handle_ctrl_space(false);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnKeyDown(ITfContext* context, WPARAM key, LPARAM, BOOL* eaten) override {
        *eaten = FALSE;
        // Modifier presses leave pending pinyin intact until the shortcut resolves.
        if (is_shift(key) || key == VK_CONTROL || key == VK_LCONTROL || key == VK_RCONTROL) return S_OK;
        try {
            if (!is_shift(key) && modifier_down(VK_SHIFT)) shift_consumed_ = true;
            // Ctrl+. flips 簡/繁 through the rime schema switch.
            if (key == VK_OEM_PERIOD && (GetKeyState(VK_CONTROL) & 0x8000)) {
                traditional_ = !traditional_;
                pinyin::rime_set_option("traditional", traditional_);
                popup_.flash_text(traditional_ ? L"\u7e41\u9ad4" : L"\u7b80\u4f53",
                    traditional_ ? L"\u7e41" : L"\u7b80", "ctrl+.");
                if (!code_.empty()) refresh();
                *eaten = TRUE;
                return S_OK;
            }
            // Ctrl+Space 是中英切换的通用键位；切到英文时已经打进去的拼音留在
            // 文档里，只是把撇号去掉，等于「这一串就按字母提交」。
            if (is_ctrl_space(key)) {
                handle_ctrl_space(false);
                *eaten = TRUE;
                return S_OK;
            }
            // Ctrl+Shift+D arms 小鹤双拼; the keys keep going to the same rime
            // dictionary, so candidate quality does not change with the scheme.
            if (key == 'D' && (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_SHIFT) & 0x8000)) {
                const bool enabled = !pinyin::shuangpin_enabled();
                pinyin::set_shuangpin(enabled);
                popup_.flash_text(enabled ? L"\u53cc\u62fc" : L"\u5168\u62fc",
                    enabled ? pinyin::scheme_label(pinyin::shuangpin_scheme()) : L"quan", "ctrl+shift+d");
                if (!code_.empty()) refresh();
                *eaten = TRUE;
                return S_OK;
            }
            // Ctrl+Shift+S cycles 小鹤 / 自然码 / 微软; the keys keep going to the
            // same dictionary, so only the key map changes.
            if (key == 'S' && (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_SHIFT) & 0x8000)) {
                const pinyin::Scheme scheme = pinyin::next_scheme(pinyin::shuangpin_scheme());
                pinyin::set_shuangpin_scheme(scheme);
                if (!pinyin::shuangpin_enabled()) pinyin::set_shuangpin(true);
                popup_.flash_text(pinyin::scheme_label(scheme), L"\u53cc\u62fc", "ctrl+shift+s");
                if (!code_.empty()) refresh();
                *eaten = TRUE;
                return S_OK;
            }
            if (context_ && context != context_.Get()) clear();
            if (!accepts(context, key)) {
                clear();
                return S_OK;
            }
            if (key >= 'A' && key <= 'Z') {
                context_ = context;
                code_.push_back(static_cast<char>(key - 'A' + 'a'));
                refresh();
            } else if (key == VK_OEM_1) {
                context_ = context;
                code_.push_back(';');
                refresh();
            } else if (const wchar_t* mark = punctuation(key)) {
                // 标点永远是中文标点；如果手上还有拼音，先把当前候选提交掉。
                if (!code_.empty()) commit(0, false);
                *eaten = insert_text(mark);
                return S_OK;
            } else if (key == VK_BACK && !code_.empty()) {
                code_.pop_back();
                if (code_.empty()) clear(true);
                else refresh();
            } else if (key == VK_ESCAPE) {
                clear(true);
            } else if (const int delta = page_delta(key)) {
                turn_page(delta);
            } else if (key == VK_LEFT || key == VK_RIGHT) {
                move_focus(key == VK_RIGHT ? 1 : -1);
            } else {
                // 空格上屏的是选中的那个（方向键挪过就不是第一个了）；数字键照旧按序号。
                // 回车平时上屏拼音字母，方向键挪过焦点之后改成上屏选中的候选。
                const size_t number = candidate_number(key);
                const size_t index = popup_.first_index() + (number ? number - 1 : popup_.focus());
                const bool literal = (key == VK_RETURN && !focus_moved_) || choices_.empty();
                *eaten = commit(index, literal);
                return S_OK;
            }
            *eaten = TRUE;
            return S_OK;
        } catch (...) {
            clear();
            return E_FAIL;
        }
    }
private:
    HRESULT advise_focus(ITfThreadMgr* manager) {
        HRESULT hr = manager->QueryInterface(IID_PPV_ARGS(&focus_source_));
        if (SUCCEEDED(hr)) hr = focus_source_->AdviseSink(IID_ITfThreadMgrEventSink,
            static_cast<ITfThreadMgrEventSink*>(this), &document_cookie_);
        if (SUCCEEDED(hr)) hr = focus_source_->AdviseSink(IID_ITfThreadFocusSink,
            static_cast<ITfThreadFocusSink*>(this), &focus_cookie_);
        return hr;
    }

    static void dismiss_popup(void* owner) {
        static_cast<Input*>(owner)->clear();
    }

    static void page_with_mouse(void* owner, int delta) {
        auto* input = static_cast<Input*>(owner);
        try {
            if (!input->code_.empty()) input->turn_page(delta);
        } catch (...) {
            input->clear();
        }
    }

    // 翻页（键盘 -/= 、PageUp/PageDown，或者点候选行右端的箭头）。
    void turn_page(int delta) {
        if (delta > 0) complete_choices();
        const size_t current = popup_.page();
        const size_t target = delta < 0 ? (current ? current - 1 : 0) : current + 1;
        update_popup_caret();
        popup_.set_more(!choices_complete_);
        popup_.show(code_, choices_, target, code_hint());
    }

    // 左右方向键挪选中的候选；挪出这一页就顺势翻页（往左翻过去落在上一页最后一个）。
    void move_focus(int delta) {
        focus_moved_ = true;
        const size_t focus = popup_.focus();
        const size_t count = popup_.visible_count();
        if (delta > 0) {
            if (focus + 1 < count) {
                popup_.set_focus(focus + 1);
            } else if (popup_.page() + 1 < popup_.page_count() || !choices_complete_) {
                const size_t before = popup_.page();
                turn_page(1);
                if (popup_.page() == before) popup_.set_focus(popup_.visible_count() - 1);   // 已经到底了
            }
        } else if (focus > 0) {
            popup_.set_focus(focus - 1);
        } else if (popup_.page() > 0) {
            turn_page(-1);
            popup_.set_focus(popup_.visible_count() ? popup_.visible_count() - 1 : 0);
        }
    }

    static void select_with_mouse(void* owner, size_t index) {
        auto* input = static_cast<Input*>(owner);
        try {
            input->commit(index, false);
        } catch (...) {
            input->clear();
        }
    }

    bool commit(size_t index, bool literal) {
        if (!context_ || code_.empty() || (!literal && index >= choices_.size())) return false;
        const auto context = context_;
        pinyin::Resolution resolution{std::wstring(code_.begin(), code_.end()), {}};
        if (!literal) resolution = pinyin::commit(code_, choices_[index]);
        if (resolution.text.empty()) return false;
        // 只有整串都被这个候选吃光时，键位与词才是一一对应的；分段选词留下的
        // 那截余码不能用整串 code 去记，否则下次同码会顶出一个半截词。
        const bool whole = resolution.remainder.empty();
        // 这一段吃掉的键位：整串被吃完就是全部，否则是去掉余码的那截。
        const size_t consumed = whole ? code_.size() : code_.size() - resolution.remainder.size();
        const std::string segment_code = code_.substr(0, consumed);
        // 用户常常一段一段选（字 / 的 / 组合），单段学不到整句；所以逐段累积，
        // 整串收尾时再用「完整键位 → 完整文本」记一次。
        const std::string learn_code = literal ? std::string() : segment_code;
        // 这一段是用户自己选的：攒着，整串收尾时拼成一条组合词。
        if (!literal) {
            combo_code_ += segment_code;
            combo_text_ += resolution.text;
            ++combo_parts_;
            if (resolution.text.size() != 1) combo_all_single_ = false;
        }
        // 有自己写进去的字母：原地换成词，光标自然落到词后面。
        bool committed_now = true;
        if (composition_) {
            // 组合态：把拼音换成选中的词再 EndComposition，学习在组合内部完成一次。
            const HRESULT hr = edit_composition(resolution.text, true, !literal, learn_code);
            committed_now = hr == S_OK || hr == TF_S_ASYNC;
            composition_.Reset();
            composition_lifetime_.Reset();
            composition_text_.clear();
            if (!committed_now) return false;
        } else if (inserted_) {
            if (!compose(resolution.text, !literal, learn_code)) return false;
            inserted_ = 0;
            written_.clear();
        } else {
            ComPtr<ITfEditSession> edit;
            edit.Attach(new Insert(context.Get(), resolution.text, !literal, learn_code));
            HRESULT result = E_FAIL;
            const HRESULT hr = context->RequestEditSession(id_, edit.Get(), TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &result);
            if (FAILED(hr) || (result != S_OK && result != TF_S_ASYNC)) return false;
            committed_now = result == S_OK;
        }
        if (!literal && committed_now) popup_.confirm_sonar(index, resolution.remainder.empty());
        if (resolution.remainder.empty()) {
            // 一段一段选出来的整串都记下来。每个字都是他挨个点的（张 + 祈 + 雪、
            // 张 + 三）就标 combo —— 下次同码直接给第一位；中间夹着整词
            // （值得 + 组合）就当普通自造词攒权重。
            if (!literal && combo_parts_ >= 2 && !combo_text_.empty()) {
                const bool every_char_picked = combo_all_single_ && combo_parts_ >= 2;
                pinyin::learn(combo_code_, combo_text_, every_char_picked);
            }
            clear(true);
        } else {
            // A segment row leaves the rest of the input pending; keep the popup
            // alive on the remainder instead of dropping what was typed.
            code_ = resolution.remainder;
            refresh();
        }
        return true;
    }
    // PageUp/PageDown and the -/= pair both page; the pair is what fingers
    // actually reach for while typing.
    static int page_delta(WPARAM key) {
        if (key == VK_PRIOR || key == VK_OEM_MINUS) return -1;
        if (key == VK_NEXT || key == VK_OEM_PLUS) return 1;
        return 0;
    }

    // 键盘送上来的是虚拟键码：逗号是 VK_OEM_COMMA(0xBC)，不是字符 ','。
    // 这张表原先按 ASCII 写，所以一个都没命中，标点全走了英文。
    static const wchar_t* punctuation(WPARAM key) {
        switch (key) {
        case VK_OEM_COMMA: return L"\uff0c";
        case VK_OEM_PERIOD: return L"\u3002";
        case VK_OEM_2: return L"\u3001";
        case VK_OEM_1: return L"\uff1b";
        case VK_OEM_7: return L"\u2019";
        case VK_OEM_4: return L"\u3010";
        case VK_OEM_6: return L"\u3011";
        case VK_OEM_5: return L"\u3001";
        case VK_OEM_3: return L"\u00b7";
        default: return nullptr;
        }
    }

    bool insert_text(const wchar_t* text) {
        if (!context_ || !text || !*text) return false;
        ComPtr<ITfEditSession> edit;
        edit.Attach(new Insert(context_.Get(), std::wstring(text), false));
        HRESULT result = E_FAIL;
        const HRESULT hr = context_->RequestEditSession(id_, edit.Get(),
            TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &result);
        return SUCCEEDED(hr) && (result == S_OK || result == TF_S_ASYNC);
    }

    static size_t candidate_number(WPARAM key) {
        if (key >= '1' && key <= '9') return key - '0';
        if (key >= VK_NUMPAD1 && key <= VK_NUMPAD9) return key - VK_NUMPAD0;
        return 0;
    }

    bool accepts(ITfContext* context, WPARAM key) const {
        if (!context || (GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_MENU) & 0x8000)
            || (GetKeyState(VK_SHIFT) & 0x8000) || (GetKeyState(VK_CAPITAL) & 1)
            || (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) return false;
        // English mode: every key belongs to the application.
        if (!chinese_) return false;
        TF_STATUS status{};
        if (FAILED(context->GetStatus(&status)) || (status.dwDynamicFlags & TF_SD_READONLY)) return false;
        if (key >= 'A' && key <= 'Z') return context != context_.Get() || code_.size() < 32;
        // 微软双拼 needs ";" for ing; no other scheme claims it.
        if (key == VK_OEM_1 && pinyin::shuangpin_enabled() && pinyin::shuangpin_scheme() == pinyin::Scheme::Mspy)
            return context != context_.Get() || code_.size() < 32;
        if (punctuation(key)) return true;
        if (context != context_.Get()) return false;
        // 没有正在组字时，退格/空格/回车/Esc/数字都该归应用——否则中文模式下
        // 连英文内容都删不掉（退格在这里被抢走，应用永远收不到）。
        if (code_.empty()) return false;
        if (const int delta = page_delta(key))
            // 候选只取了第一页时，往后翻也得吃掉这个键（翻页时才去补全）：
            // 否则 = / PageDown 会漏给应用，在文档里打出一个「=」。
            return delta < 0 ? popup_.page() > 0 : popup_.page() + 1 < popup_.page_count() || !choices_complete_;
        const size_t number = candidate_number(key);
        // 左右方向键：有候选时归输入法（挪选中），不然组字时一按方向键整串就被丢掉了。
        if ((key == VK_LEFT || key == VK_RIGHT) && popup_.visible_count()) return true;
        return key == VK_SPACE || key == VK_BACK || key == VK_ESCAPE || key == VK_RETURN
            || (number != 0 && number <= popup_.visible_count());
    }
    std::wstring code_hint() const {
        const std::string full = pinyin::shuangpin_display(code_);
        return full.empty() ? std::wstring() : std::wstring(full.begin(), full.end());
    }

    // 组合文本一旦出问题，编辑区就是空的、而且没有任何提示，所以留一条
    // 结构化日志：%LOCALAPPDATA%\\OpenIME\\tsf.log（超过 256 KB 就重来）。
    static void note(const char* what, long a = 0, long b = 0, long c = 0) {
        wchar_t folder[MAX_PATH]{};
        if (!GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH)) return;
        const std::wstring path = std::wstring(folder) + L"\\OpenIME\\tsf.log";
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)
            && info.nFileSizeHigh == 0 && info.nFileSizeLow > 256u * 1024u) {
            DeleteFileW(path.c_str());
        }
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"a") == 0 && file) {
            fprintf(file, "%s a=0x%08lx b=0x%08lx c=%ld\n", what, a, b, c);
            fclose(file);
        }
    }

    // 输入栏里的组字预览：双拼先展开成全拼，再按音节加撇号。
    std::wstring display_code() const {
        const std::string full = pinyin::shuangpin_display(code_);
        const std::string& plain = full.empty() ? code_ : full;
        // 写进文档的永远是光秃秃的字母：分隔符只属于候选框，落进文件名/正文就是垃圾。
        std::wstring display;
        display.reserve(plain.size());
        for (char ch : plain) display.push_back(static_cast<wchar_t>(ch));
        return display;
    }
    bool compose(const std::wstring& text, bool learn = false, std::string code = {}) {
        if (!context_ || !id_) return false;
        // 宿主不配合（资源管理器重命名那种一次性编辑框）时，就退回“只出候选、
        // 选完一次性上屏”，宁可没有行内字母，也不要往人家的文件名里写乱码。
        if (!inline_ok_) return false;
        ComPtr<Replace> edit;
        edit.Attach(new Replace(context_.Get(), text, written_, learn, std::move(code), &note));
        HRESULT result = E_FAIL;
        const HRESULT hr = context_->RequestEditSession(id_, edit.Get(),
            TF_ES_SYNC | TF_ES_READWRITE, &result);
        if (hr != S_OK || result != S_OK || edit->outcome() != S_OK) {
            if (edit->outcome() == S_FALSE) {
                // 文档内容和我们的记录对不上：光标被宿主挪过，或者这个编辑框
                // 根本不吃 SetText。关掉行内组字，避免继续往里面堆垃圾。
                inline_ok_ = false;
                note("inline-off", 0, 0, 0);
                inserted_ = 0;
                written_.clear();
                return false;
            }
            note("compose-fail", hr, edit->outcome(), result);
            return false;
        }
        inserted_ = text.size();
        written_ = text;
        return true;
    }
    bool shortcut_in_foreground() const {
        const HWND foreground = GetForegroundWindow();
        const DWORD foreground_thread = GetWindowThreadProcessId(foreground, nullptr);
        const DWORD owner_thread = GetCurrentThreadId();
        if (foreground_thread == owner_thread) return true;
        GUITHREADINFO gui{sizeof(gui)};
        return foreground_thread && GetGUIThreadInfo(foreground_thread, &gui)
            && gui.hwndFocus && GetWindowThreadProcessId(gui.hwndFocus, nullptr) == owner_thread;
    }

    static constexpr UINT dispatch_shortcut = WM_APP + 1;
    static inline thread_local Input* shortcut_owner_ = nullptr;

    static LRESULT CALLBACK shortcut_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<Input*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == dispatch_shortcut && self && self == shortcut_owner_) {
            if (self->shortcut_in_foreground()) {
                if (!wparam) note("shortcut-hook-dispatch", static_cast<long>(self->code_.size()));
                self->handle_ctrl_space(wparam != 0);
            }
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    static LRESULT CALLBACK shortcut_hook_proc(int code, WPARAM message, LPARAM data) {
        auto* self = shortcut_owner_;
        if (code == HC_ACTION && self
            && reinterpret_cast<const KBDLLHOOKSTRUCT*>(data)->vkCode == VK_SPACE) {
            const bool focused = self->shortcut_in_foreground();
            if (message == WM_KEYUP || message == WM_SYSKEYUP) {
                if (std::exchange(self->shortcut_space_down_, false) && focused) return 1;
            } else if (focused && message == WM_KEYDOWN) {
                if (self->shortcut_space_down_) return 1;
                const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
                if (down(VK_CONTROL) && !down(VK_SHIFT) && !down(VK_MENU)
                    && !down(VK_LWIN) && !down(VK_RWIN)
                    && PostMessageW(self->shortcut_window_, dispatch_shortcut, 0, 0)) {
                    self->shortcut_space_down_ = true;
                    return 1;
                }
            }
        }
        return CallNextHookEx(nullptr, code, message, data);
    }

    void start_shortcut_hook() {
        if (shortcut_owner_) return;
        shortcut_window_ = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
            HWND_MESSAGE, nullptr, nullptr, nullptr);
        if (!shortcut_window_) return;
        SetWindowLongPtrW(shortcut_window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        if (SetWindowLongPtrW(shortcut_window_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(shortcut_window_proc))) {
            shortcut_owner_ = this;
            shortcut_hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, shortcut_hook_proc, module, 0);
        }
        if (!shortcut_hook_) {
            note("shortcut-hook-fail", static_cast<long>(GetLastError()));
            stop_shortcut_hook();
        }
    }

    void stop_shortcut_hook() {
        if (shortcut_hook_) UnhookWindowsHookEx(std::exchange(shortcut_hook_, nullptr));
        if (shortcut_owner_ == this) shortcut_owner_ = nullptr;
        if (shortcut_window_) DestroyWindow(std::exchange(shortcut_window_, nullptr));
        shortcut_space_down_ = false;
    }

    void advise_open_mode(ITfThreadMgr* manager) {
        ComPtr<ITfCompartmentMgr> compartments;
        ComPtr<ITfCompartment> mode;
        ComPtr<ITfSource> source;
        if (FAILED(manager->QueryInterface(IID_PPV_ARGS(&compartments)))
            || FAILED(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &mode))
            || FAILED(mode.As(&source))) return;
        if (SUCCEEDED(source->AdviseSink(IID_ITfCompartmentEventSink,
                static_cast<ITfCompartmentEventSink*>(this), &open_mode_cookie_)))
            open_mode_source_ = std::move(source);
    }

    void handle_ctrl_space(bool system_notification) {
        const auto now = GetTickCount64();
        // Windows can deliver both a key event and a mode notification for one press.
        if (last_ctrl_space_ && system_notification != last_ctrl_space_was_system_
            && now - last_ctrl_space_ < 120) return;
        last_ctrl_space_ = now;
        last_ctrl_space_was_system_ = system_notification;
        note(system_notification ? "shortcut-ctrl-space-system" : "shortcut-ctrl-space",
            static_cast<long>(code_.size()));
        toggle_language();
    }

    void toggle_language() {
        if (chinese_ && !release_letters()) return;
        chinese_ = !chinese_;
        if (mode_menu_) mode_menu_->update_mode(chinese_);
        note("shortcut-mode", chinese_);
        clear();
        popup_.flash_mode(chinese_);
    }

    HRESULT edit_composition(const std::wstring& text, bool finish, bool learn = false, std::string code = {}) {
        if (!context_ || !id_) return E_FAIL;
        if (composition_lifetime_ && composition_lifetime_->terminated) {
            composition_.Reset();
            composition_lifetime_.Reset();
            composition_text_.clear();
            return E_FAIL;
        }
        const bool opening = !composition_;
        ComPtr<CompositionEdit> edit;
        edit.Attach(new CompositionEdit(context_.Get(), composition_.Get(), text, composition_text_,
            finish, learn, std::move(code)));
        HRESULT result = E_FAIL;
        const DWORD mode = finish ? TF_ES_ASYNCDONTCARE : TF_ES_SYNC;
        const HRESULT hr = context_->RequestEditSession(id_, edit.Get(), mode | TF_ES_READWRITE, &result);
        if (FAILED(hr) || FAILED(result)) note("inline-composition-edit", FAILED(hr) ? hr : result, edit->phase(), finish);
        if (FAILED(hr)) return hr;
        if (edit->lost_range() || (finish && (result == S_OK || result == TF_S_ASYNC))) {
            composition_.Reset();
            composition_lifetime_.Reset();
            composition_text_.clear();
        } else if (!finish && result == S_OK) {
            composition_ = edit->composition();
            if (opening) {
                composition_lifetime_ = edit->lifetime();
                note("inline-composition-started");
            }
            composition_text_ = text;
        }
        return result;
    }

    bool release_letters() {
        if (code_.empty()) return true;
        if (!context_ || !id_) return false;
        const std::wstring plain(code_.begin(), code_.end());
        if (composition_) {
            const HRESULT result = edit_composition(plain, true);
            return result == S_OK || result == TF_S_ASYNC;
        }
        if (plain != written_) {
            ComPtr<ITfEditSession> edit;
            if (inserted_)
                edit.Attach(new Replace(context_.Get(), plain, written_, false, {}, &note));
            else
                edit.Attach(new Insert(context_.Get(), plain, false));

            // A preserved-key callback can run while the host holds the text lock.
            HRESULT result = E_FAIL;
            const HRESULT hr = context_->RequestEditSession(id_, edit.Get(),
                TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &result);
            if (FAILED(hr) || (result != S_OK && result != TF_S_ASYNC)) {
                note("release-fail", hr, result, static_cast<long>(plain.size()));
                return false;
            }
        }
        // The edit session owns the pending text now. Clearing the popup must not erase it.
        inserted_ = 0;
        written_.clear();
        return true;
    }

    void update_popup_caret() {
        if (!context_ || !id_) return;
        ComPtr<ReadCaret> caret;
        caret.Attach(new ReadCaret(context_.Get()));
        HRESULT result = E_FAIL;
        const HRESULT requested = context_->RequestEditSession(id_, caret.Get(), TF_ES_SYNC | TF_ES_READ, &result);
        if (SUCCEEDED(requested) && result == S_OK) popup_.set_caret_position(caret->position, caret->window);
    }

    bool inline_preedit() const {
        // 行内拼音默认开启：打字时字母直接写进文档（走 Replace 的纯文本改写，不是
        // ITfComposition），所以宿主不会把退格/方向键吞掉，退格由我们自己删字母。
        // 遇到不吃 SetText 的宿主会自动降级（inline_ok_ = false）并记 inline-off。
        // 设置面板的「行内拼音」开关，或注册表 inline_preedit=0，可以关掉它。
        static const bool enabled = [] {
            DWORD value = 0;
            DWORD size = sizeof(value);
            if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\XiangLocalPinyinSettings", L"inline_preedit",
                    RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
                return true;
            return value != 0;
        }();
        return enabled;
    }
    void refresh() {
        if (immersive_ && context_) {
            ComPtr<ITfContextView> view;
            HWND host = nullptr;
            if (SUCCEEDED(context_->GetActiveView(&view)) && view) view->GetWnd(&host);
            if (!host) host = GetFocus();
            popup_.set_host_window(host ? GetAncestor(host, GA_ROOT) : nullptr);
        }
        // 打字时 Rime 只算第一页（每键快约 35 µs），翻页时 complete_choices() 再取全。
        bool truncated = false;
        choices_ = pinyin::quick_candidates(code_, truncated);
        choices_complete_ = !truncated;
        // 行内拼音走 ITfComposition：文本归输入法所有，宿主不会自己再插一份，
        // 也就不会出现「n你好」那种重影（Replace 方案是在宿主文本上做偏移替换，
        // 宿主抢先插一个字符就对不上了）。退格/空格/回车/Esc/数字都由 OnKeyDown 吃掉。
        if (inline_preedit()) edit_composition(display_code(), false);
        update_popup_caret();
        focus_moved_ = false;   // 又打了字：选中回到第一个，回车也回到「上屏字母」
        popup_.set_more(!choices_complete_);
        popup_.show(code_, choices_, 0, code_hint());
    }
    // 第一次往后翻页时把候选补全。已经显示过的（当前页及以前）原样留在前面，
    // 补进来的接在后面：完整列表的排序和第一页可能不同（深处的生僻字会被「拼写
    // 完全一致」提前），直接换掉的话，看过的词会在第二页再出现一次，
    // 而被提前的词又永远翻不到。
    void complete_choices() {
        if (choices_complete_) return;
        choices_complete_ = true;
        const size_t seen = std::min(choices_.size(), popup_.first_index() + popup_.visible_count());
        std::vector<pinyin::Choice> merged(choices_.begin(), choices_.begin() + static_cast<long>(seen));
        for (auto& choice : pinyin::candidates(code_)) {
            if (merged.size() >= 90) break;
            if (std::none_of(merged.begin(), merged.end(),
                    [&choice](const pinyin::Choice& kept) { return kept.word == choice.word; }))
                merged.push_back(std::move(choice));
        }
        // 两份列表各自编的负数序号可能撞号；负序号只表示「直接上屏这个词」，重排一遍保持各不相同。
        int next_negative = -1;
        for (auto& choice : merged)
            if (choice.index < 0) choice.index = next_negative--;
        choices_ = std::move(merged);
    }
    void clear(bool animate = false) {
        inline_ok_ = true;  // 每次收尾都重新给宿主一次机会
        if (composition_) {
            edit_composition(L"", true);
            composition_.Reset();
            composition_lifetime_.Reset();
            composition_text_.clear();
        }
        if (inserted_) {
            compose(L"");
            inserted_ = 0;
            written_.clear();
        }
        code_.clear();
        choices_.clear();
        focus_moved_ = false;
        combo_code_.clear();
        combo_text_.clear();
        combo_parts_ = 0;
        combo_all_single_ = true;
        popup_.hide(animate);
        popup_.set_host_window(nullptr);
        popup_.reset_caret_position();
    }
    ComPtr<ITfKeystrokeMgr> keys_;
    ComPtr<ITfLangBarItemMgr> langbar_;
    ComPtr<ModeMenu> mode_menu_;
    ComPtr<ITfTextInputProcessorEx> published_processor_;
    ComPtr<ITfSource> focus_source_;
    ComPtr<ITfSource> open_mode_source_;
    HWND shortcut_window_ = nullptr;
    HHOOK shortcut_hook_ = nullptr;
    bool shortcut_space_down_ = false;
    DWORD open_mode_cookie_ = TF_INVALID_COOKIE;
    ULONGLONG last_ctrl_space_ = 0;
    bool last_ctrl_space_was_system_ = false;
    DWORD document_cookie_ = TF_INVALID_COOKIE;
    DWORD focus_cookie_ = TF_INVALID_COOKIE;
    ComPtr<ITfContext> context_;
    ComPtr<ITfComposition> composition_;
    ComPtr<CompositionLifetime> composition_lifetime_;
    std::wstring composition_text_;
    // 上次自己写进文档的字符数：下一键要先把它们删掉再写新的。
    size_t inserted_ = 0;
    // 行内组字是否还能用：宿主拒绝一次就关掉，直到下次重新激活。
    bool inline_ok_ = true;
    std::wstring written_;
    TfClientId id_{};
    std::string code_;
    // 一次组字里逐段选出来的键位与文本，收尾时合成一条 combo 用户词。
    std::string combo_code_;
    std::wstring combo_text_;
    size_t combo_parts_ = 0;
    // 每一段是不是「就一个字」——只有每个字都是用户挨个点的，才算他亲手拼的组合。
    bool combo_all_single_ = true;
    bool immersive_ = false;
    bool chinese_ = true;
    bool traditional_ = false;
    bool shift_consumed_ = false;
    bool ctrl_space_registered_ = false;
    std::vector<pinyin::Choice> choices_;
    bool focus_moved_ = false;       // 这一串里用方向键挪过选中：回车改成上屏选中的候选
    bool choices_complete_ = true;   // false = 只取了 Rime 第一页，翻页时要补全
    CandidatePopup popup_;
};

class Factory final : public Counted<IClassFactory> {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IClassFactory) return E_NOINTERFACE;
        *out = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** out) override {
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* input = new (std::nothrow) Input;
        if (!input) return E_OUTOFMEMORY;
        const HRESULT hr = input->QueryInterface(iid, out);
        input->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) ++objects;
        else --objects;
        return S_OK;
    }
};

std::wstring class_path() {
    wchar_t id[40]{};
    StringFromGUID2(service, id, 40);
    return std::wstring(L"Software\\Classes\\CLSID\\") + id;
}

HRESULT put(HKEY key, const wchar_t* property, const std::wstring& value) {
    return HRESULT_FROM_WIN32(RegSetValueExW(key, property, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))));
}

class ComScope {
public:
    ComScope() : status(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComScope() { if (SUCCEEDED(status)) CoUninitialize(); }
    HRESULT status;
};
}

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        module = instance;
        crash::install(instance);
    } else if (reason == DLL_PROCESS_DETACH) {
        crash::uninstall();
    }
    return TRUE;
}
extern "C" HRESULT WINAPI DllCanUnloadNow() {
    return objects == 0 && !pinyin::rime_loaded() ? S_OK : S_FALSE;
}
extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** out) {
    *out = nullptr;
    if (clsid != service) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) Factory;
    if (!factory) return E_OUTOFMEMORY;
    const HRESULT hr = factory->QueryInterface(iid, out);
    factory->Release();
    return hr;
}

extern "C" HRESULT WINAPI DllUnregisterServer() {
    ComScope com;
    if (FAILED(com.status) && com.status != RPC_E_CHANGED_MODE) return com.status;
    ComPtr<ITfInputProcessorProfiles> profiles;
    HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profiles));
    if (SUCCEEDED(hr)) hr = profiles->RemoveLanguageProfile(service, language, profile);
    ComPtr<ITfCategoryMgr> categories;
    if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&categories));
    if (categories) {
        categories->UnregisterCategory(service, GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT, service);
        categories->UnregisterCategory(service, GUID_TFCAT_TIP_KEYBOARD, service);
    }
    if (SUCCEEDED(hr)) hr = profiles->Unregister(service);
    // The CTF tip entry lives under HKLM and may need an elevated run to go
    // away; leaving it behind is what makes a reinstall look broken.
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, class_path().c_str());
    const auto result = RegDeleteTreeW(HKEY_CURRENT_USER, class_path().c_str());
    if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) return HRESULT_FROM_WIN32(result);
    return hr;
}

extern "C" HRESULT WINAPI DllRegisterServer() {
    ComScope com;
    if (FAILED(com.status) && com.status != RPC_E_CHANGED_MODE) return com.status;
    wchar_t dll[32768]{};
    const DWORD length = GetModuleFileNameW(module, dll, ARRAYSIZE(dll));
    if (!length || length == ARRAYSIZE(dll)) return E_FAIL;
    HKEY key;
    const auto path = class_path() + L"\\InprocServer32";
    HRESULT hr = HRESULT_FROM_WIN32(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0,
        nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr));
    if (FAILED(hr)) return hr;
    hr = put(key, nullptr, dll);
    if (SUCCEEDED(hr)) hr = put(key, L"ThreadingModel", L"Apartment");
    RegCloseKey(key);
    ComPtr<ITfInputProcessorProfiles> profiles;
    if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profiles));
    if (SUCCEEDED(hr)) hr = profiles->Register(service);
    if (SUCCEEDED(hr)) hr = profiles->AddLanguageProfile(service, language, profile,
        name, ARRAYSIZE(name) - 1, dll, length, 0);
    ComPtr<ITfCategoryMgr> categories;
    if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&categories));
    if (SUCCEEDED(hr)) hr = categories->RegisterCategory(service, GUID_TFCAT_TIP_KEYBOARD, service);
    if (SUCCEEDED(hr)) hr = categories->RegisterCategory(service, GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT, service);
    if (FAILED(hr)) DllUnregisterServer();
    return hr;
}


















