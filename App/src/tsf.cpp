#include "engine.h"
#include "candidate_popup.h"
#include "rime_backend.h"
#include <windows.h>
#include <msctf.h>
#include <ctffunc.h>
#include <wrl/client.h>
#include <atomic>
#include <new>
#include <utility>
#include <cstdio>

using Microsoft::WRL::ComPtr;
namespace {
constexpr CLSID service = {0xd82db557,0xf1de,0x4fad,{0x9e,0xb9,0xec,0x30,0x0f,0xfc,0x05,0x9a}};
constexpr GUID profile = {0x9cc05222,0xfb72,0x425e,{0x90,0x02,0xae,0x6a,0xcd,0xaf,0x94,0xf6}};
constexpr LANGID language = 0x0804;
constexpr wchar_t name[] = L"OpenIME 拼音";
HMODULE module;
std::atomic<long> objects{0};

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
    Insert(ITfContext* context, const std::wstring& text, bool learn)
        : context_(context), text_(text), learn_(learn) {}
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
        if (learn_) pinyin::learn(text_);
        return S_OK;
    }
private:
    ComPtr<ITfContext> context_;
    std::wstring text_;
    bool learn_;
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
    Replace(ITfContext* context, std::wstring text, std::wstring expect, bool learn,
        void (*note)(const char*, long, long, long))
        : context_(context), text_(std::move(text)), expect_(std::move(expect)),
          learn_(learn), note_(note) {}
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
        if (FAILED(hr)) { note_("fail-insertion", hr, 0, 0); return hr; }
        ComPtr<ITfRange> caret;
        hr = insertion->InsertTextAtSelection(cookie, TF_IAS_QUERYONLY, nullptr, 0, &caret);
        if (FAILED(hr) || !caret) { note_("fail-query", hr, 0, 0); return FAILED(hr) ? hr : E_FAIL; }

        ComPtr<ITfRange> range;
        if (expect_.empty()) {
            hr = caret->Clone(&range);
            if (FAILED(hr) || !range) { note_("fail-clone", hr, 0, 0); return FAILED(hr) ? hr : E_FAIL; }
        } else {
            // 从「上次写的长度」开始往回找，直到读回的文字与上次写的一致。
            size_t matched = 0;
            for (size_t k = expect_.size(); k >= 1; --k) {
                ComPtr<ITfRange> probe;
                if (FAILED(caret->Clone(&probe)) || !probe) break;
                LONG shifted = 0;
                if (FAILED(probe->ShiftStart(cookie, -static_cast<LONG>(k), &shifted, nullptr))) continue;
                wchar_t buffer[256] = {};
                ULONG got = 0;
                if (FAILED(probe->GetText(cookie, 0, buffer,
                        static_cast<ULONG>(std::size(buffer) - 1), &got))) continue;
                if (got == static_cast<LONG>(k) && expect_ == std::wstring(buffer, static_cast<size_t>(got))) {
                    range = probe;
                    matched = k;
                    break;
                }
            }
            if (!range) {
                // 文档里不是我们写的东西：放弃这一帧，只把计数清掉，让下次重新开始。
                note_("drift", static_cast<long>(expect_.size()), 0, 0);
                return S_OK;
            }
            (void)matched;
        }
        hr = range->SetText(cookie, 0, text_.c_str(), static_cast<LONG>(text_.size()));
        if (FAILED(hr)) { note_("fail-text", hr, 0, static_cast<long>(text_.size())); return hr; }
        if (SUCCEEDED(range->Collapse(cookie, TF_ANCHOR_END))) {
            const TF_SELECTION selection{range.Get(), {TF_AE_END, FALSE}};
            context_->SetSelection(cookie, 1, &selection);
        }
        if (learn_ && !text_.empty()) pinyin::learn(text_);
        return S_OK;
    }
private:
    ComPtr<ITfContext> context_;
    std::wstring text_;
    std::wstring expect_;
    bool learn_;
    void (*note_)(const char*, long, long, long);
};

class Input final : public Counted<ITfTextInputProcessor>, public ITfKeyEventSink,
    public ITfThreadMgrEventSink, public ITfThreadFocusSink {
public:
    Input() : popup_(select_with_mouse, this, dismiss_popup) {}
    ~Input() override { clear(); }
    ULONG STDMETHODCALLTYPE AddRef() override { return Counted::AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return Counted::Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ITfTextInputProcessor)
            *out = static_cast<ITfTextInputProcessor*>(this);
        else if (iid == IID_ITfKeyEventSink) *out = static_cast<ITfKeyEventSink*>(this);
        else if (iid == IID_ITfThreadMgrEventSink) *out = static_cast<ITfThreadMgrEventSink*>(this);
        else if (iid == IID_ITfThreadFocusSink) *out = static_cast<ITfThreadFocusSink*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Activate(ITfThreadMgr* manager, TfClientId id) override {
        HRESULT hr = manager->QueryInterface(IID_PPV_ARGS(&keys_));
        if (FAILED(hr)) return hr;
        hr = keys_->AdviseKeyEventSink(id, this, TRUE);
        if (FAILED(hr)) {
            keys_.Reset();
            return hr;
        }
        id_ = id;
        // Warm the popup's d2d device while the user is still idle; otherwise
        // the first keystroke pays ~150 ms for it.
        popup_.warm_up_soon();
        // 皮肤里带动作的装饰图层被点中时回到这里：不抢焦点，只切自己的状态。
        popup_.set_stage_action([this](const std::string& action) {
            if (action == "toggle") {
                chinese_ = !chinese_;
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
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Deactivate() override {
        clear();
        if (focus_source_) {
            if (focus_cookie_ != TF_INVALID_COOKIE)
                focus_source_->UnadviseSink(std::exchange(focus_cookie_, TF_INVALID_COOKIE));
            if (document_cookie_ != TF_INVALID_COOKIE)
                focus_source_->UnadviseSink(std::exchange(document_cookie_, TF_INVALID_COOKIE));
            focus_source_.Reset();
        }
        if (keys_) keys_->UnadviseKeyEventSink(id_);
        keys_.Reset();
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
        *eaten = accepts(context, key);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnTestKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* eaten) override {
        *eaten = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnKeyUp(ITfContext*, WPARAM key, LPARAM, BOOL* eaten) override {
        *eaten = FALSE;
        // A bare Shift tap flips between Chinese and English the way every
        // mainstream IME does; Shift used as a modifier is left alone.
        if (key == VK_SHIFT) {
            if (!shift_consumed_) {
                chinese_ = !chinese_;
                if (!chinese_) release_letters();
                clear();
                // Without a badge the switch is invisible: show a short
                // 中文/英文 card so the user can see which mode is armed.
                popup_.flash_mode(chinese_);
            }
            shift_consumed_ = false;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPreservedKey(ITfContext*, REFGUID, BOOL* eaten) override {
        *eaten = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnKeyDown(ITfContext* context, WPARAM key, LPARAM, BOOL* eaten) override {
        *eaten = FALSE;
        try {
            if (key != VK_SHIFT && (GetKeyState(VK_SHIFT) & 0x8000)) shift_consumed_ = true;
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
            if (key == VK_SPACE && (GetKeyState(VK_CONTROL) & 0x8000)) {
                chinese_ = !chinese_;
                if (!chinese_) release_letters();
                clear();
                popup_.flash_mode(chinese_);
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
                note("key", static_cast<long>(key), static_cast<long>(code_.size()));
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
            } else if (key == VK_BACK) {
                code_.pop_back();
                if (code_.empty()) clear(true);
                else refresh();
            } else if (key == VK_ESCAPE) {
                clear(true);
            } else if (const int delta = page_delta(key)) {
                const size_t current = popup_.page();
                const size_t target = delta < 0 ? (current ? current - 1 : 0) : current + 1;
                popup_.show(code_, choices_, target, code_hint());
            } else {
                const size_t number = candidate_number(key);
                const size_t index = popup_.first_index() + (number ? number - 1 : 0);
                const bool literal = key == VK_RETURN || choices_.empty();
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
        // 有自己写进去的字母：原地换成词，光标自然落到词后面。
        if (inserted_) {
            compose(resolution.text, !literal);
            inserted_ = 0;
            written_.clear();
        } else {
            ComPtr<ITfEditSession> edit;
            edit.Attach(new Insert(context.Get(), resolution.text, !literal));
            HRESULT result = E_FAIL;
            const HRESULT hr = context->RequestEditSession(id_, edit.Get(), TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &result);
            if (FAILED(hr) || (result != S_OK && result != TF_S_ASYNC)) return false;
            pinyin::learn(resolution.text);
        }
        if (resolution.remainder.empty()) {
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
        if (const int delta = page_delta(key))
            return delta < 0 ? popup_.page() > 0 : popup_.page() + 1 < popup_.page_count();
        const size_t number = candidate_number(key);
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

    // 候选框上那行编码：双拼先展开成全拼，再按音节加撇号。
    std::wstring display_code() const {
        const std::string full = pinyin::shuangpin_display(code_);
        const std::string split = pinyin::pinyin_split(full.empty() ? code_ : full);
        return std::wstring(split.begin(), split.end());
    }
    bool compose(const std::wstring& text, bool learn = false) {
        if (!context_ || !id_) return false;
        ComPtr<ITfEditSession> edit;
        edit.Attach(new Replace(context_.Get(), text, written_, learn, &note));
        HRESULT result = E_FAIL;
        const HRESULT hr = context_->RequestEditSession(id_, edit.Get(),
            TF_ES_SYNC | TF_ES_READWRITE, &result);
        if (FAILED(hr) || FAILED(result)) {
            note("compose-fail", hr, result, static_cast<long>(text.size()));
            return false;
        }
        inserted_ = text.size();
        written_ = text;
        return true;
    }
    // 切到英文时，正在拼的字母要留在文档里（用户要求 Ctrl+Space 后字母保留），
    // 所以把分隔符去掉、原样写成一串普通字母，并清掉自己的计数。
    void release_letters() {
        if (!inserted_ || code_.empty()) return;
        std::wstring plain;
        plain.reserve(code_.size());
        for (const char c : code_) plain.push_back(static_cast<wchar_t>(c));
        compose(plain);
        inserted_ = 0;
        written_.clear();
    }

    void refresh() {
        choices_ = pinyin::candidates(code_);
        compose(display_code());
        popup_.show(code_, choices_, 0, code_hint());
    }
    void clear(bool animate = false) {
        if (inserted_) {
            compose(L"");
            inserted_ = 0;
            written_.clear();
        }
        code_.clear();
        choices_.clear();
        popup_.hide(animate);
    }
    ComPtr<ITfKeystrokeMgr> keys_;
    ComPtr<ITfSource> focus_source_;
    DWORD document_cookie_ = TF_INVALID_COOKIE;
    DWORD focus_cookie_ = TF_INVALID_COOKIE;
    ComPtr<ITfContext> context_;
    // 上次自己写进文档的字符数：下一键要先把它们删掉再写新的。
    size_t inserted_ = 0;
    std::wstring written_;
    TfClientId id_{};
    std::string code_;
    bool chinese_ = true;
    bool traditional_ = false;
    bool shift_consumed_ = false;
    std::vector<pinyin::Choice> choices_;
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
    if (reason == DLL_PROCESS_ATTACH) module = instance;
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
    if (SUCCEEDED(hr)) hr = categories->UnregisterCategory(service, GUID_TFCAT_TIP_KEYBOARD, service);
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
    if (FAILED(hr)) DllUnregisterServer();
    return hr;
}
















