#include "rime_backend.h"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include "rime_api.h"

namespace pinyin {
namespace {
namespace fs = std::filesystem;

std::string utf8(const fs::path& path) {
    const auto encoded = path.u8string();
    return {encoded.begin(), encoded.end()};
}

std::wstring wide(const char* text) {
    if (!text || !*text) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, nullptr, 0);
    if (!length) return {};
    std::wstring result(length, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, result.data(), length)) return {};
    result.pop_back();
    return result;
}

void append_unique(std::vector<Choice>& words, std::wstring word, std::wstring hint, int index) {
    if (word.empty() || word.find_first_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::wstring::npos)
        return;
    for (const auto& existing : words)
        if (existing.word == word) return;
    words.push_back({std::move(word), std::move(hint), index});
}

fs::path module_directory() {
    HMODULE module = nullptr;
    static const int anchor = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&anchor), &module)) return {};
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(module, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return {};
    return fs::path(path, path + length).parent_path();
}

class Runtime {
public:
    Runtime() {
        const fs::path directory = module_directory();
        if (directory.empty()) return;
        const fs::path data = directory / L"rime-data";
        std::error_code error;
        // Only the source schema has to be there: the compiled artifacts under
        // build/ are produced by the deployer below, so a missing build
        // directory is a first run, not a broken install.
        if (!fs::is_regular_file(data / L"local_pinyin.schema.yaml", error)) return;
        PWSTR local = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) return;
        fs::path user = fs::path(local) / L"XiangLocalPinyin" / L"Rime";
        CoTaskMemFree(local);
        // 测试用：装机后 Rime 把编译产物锁在用户目录里，想试新词典就得换一个用户目录。
        // 设了 OPENIME_RIME_USER 就走它，生产环境没人设这个变量。
        if (const wchar_t* override_dir = _wgetenv(L"OPENIME_RIME_USER"))
            if (*override_dir) user = fs::path(override_dir);
        fs::create_directories(user, error);
        if (error) return;
        HMODULE library = LoadLibraryExW((directory / L"rime.dll").c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) return;
        const auto get_api = reinterpret_cast<decltype(&rime_get_api)>(GetProcAddress(library, "rime_get_api"));
        RimeApi* api = get_api ? get_api() : nullptr;
        if (!api || !RIME_API_AVAILABLE(api, set_input) || !RIME_API_AVAILABLE(api, select_candidate)) {
            FreeLibrary(library);
            return;
        }

        // Rime owns process-wide state. Keep the runtime and its hosting TSF DLL loaded.
        started_ = true;
        const std::string shared = utf8(data);
        const std::string user_path = utf8(user);
        const std::string compiled = utf8(data / L"build");
        RimeTraits traits{};
        RIME_STRUCT_INIT(RimeTraits, traits);
        traits.shared_data_dir = shared.c_str();
        traits.prebuilt_data_dir = compiled.c_str();
        // Program Files is read-only for normal typing sessions.
        const std::string staging = utf8(user / L"build");
        traits.staging_dir = staging.c_str();
        traits.user_data_dir = user_path.c_str();
        traits.app_name = "rime.xiang-local-pinyin";
        traits.min_log_level = 3;
        traits.log_dir = user_path.c_str();
        api->setup(&traits);
        api->initialize(&traits);
        // Deploy before opening a session: without this the runtime happily
        // uses whatever compiled artifacts shipped in build/, so方案改动
        // (page size, fuzzy spelling, filters) silently never take effect.
        if (RIME_API_AVAILABLE(api, start_maintenance) && RIME_API_AVAILABLE(api, join_maintenance_thread))
            api->start_maintenance(True) ? api->join_maintenance_thread() : void();
        session_ = api->create_session();
        if (!session_ || !api->select_schema(session_, "local_pinyin")) return;
        api_ = api;
    }

    bool started() const { return started_; }

    std::vector<Choice> choices(const std::string& input) {
        std::vector<Choice> result;
        if (!api_) return result;
        const std::scoped_lock lock(mutex_);
        api_->clear_composition(session_);
        if (!api_->set_input(session_, input.c_str())) return result;
        RIME_STRUCT(RimeContext, context);
        if (!api_->get_context(session_, &context)) return result;
        // The preview is rime's conversion of everything typed; the menu alone
        // is segmented, so the whole phrase gets its own row on top.
        append_unique(result, wide(context.commit_text_preview), {}, -1);
        const int count = context.menu.candidates ? context.menu.num_candidates : 0;
        for (int i = 0; i < count && result.size() < 90; ++i) {
            const auto& candidate = context.menu.candidates[i];
            append_unique(result, wide(candidate.text),
                candidate.comment ? wide(candidate.comment) : std::wstring{}, i);
        }
        api_->free_context(&context);
        // 候选里偶尔会有一条和整句预览一模一样的词（rime 的首个 candidate 常常就是
        // 它自己的 commit_text_preview），留着会让两行指向同一个 index。
        std::vector<Choice> unique;
        for (auto& choice : result) {
            bool duplicate = false;
            for (const auto& kept : unique)
                if (kept.word == choice.word) { duplicate = true; break; }
            if (!duplicate) unique.push_back(std::move(choice));
        }
        return unique;
    }

    std::vector<std::wstring> preview(const std::string& input, size_t limit) {
        std::vector<std::wstring> result;
        if (!api_) return result;
        const std::scoped_lock lock(mutex_);
        for (size_t index = 0; index < 16 && result.size() < limit; ++index) {
            api_->clear_composition(session_);
            if (!api_->set_input(session_, input.c_str()) || !api_->select_candidate(session_, index)) break;
            RIME_STRUCT(RimeCommit, commit);
            if (api_->get_commit(session_, &commit)) {
                auto word = wide(commit.text);
                api_->free_commit(&commit);
                if (!word.empty() && std::find(result.begin(), result.end(), word) == result.end())
                    result.push_back(std::move(word));
            } else {
                RIME_STRUCT(RimeContext, context);
                if (api_->get_context(session_, &context)) {
                    auto word = wide(context.commit_text_preview);
                    api_->free_context(&context);
                    if (!word.empty() && std::find(result.begin(), result.end(), word) == result.end())
                        result.push_back(std::move(word));
                }
            }
        }
        api_->clear_composition(session_);
        return result;
    }

    Resolution resolve(const std::string& input, int index, bool allow_partial) {
        Resolution result;
        if (!api_ || index < 0) return result;
        const std::scoped_lock lock(mutex_);
        api_->clear_composition(session_);
        if (!api_->set_input(session_, input.c_str()) || !api_->select_candidate(session_, index))
            return result;
        RIME_STRUCT(RimeCommit, commit);
        if (api_->get_commit(session_, &commit)) {
            result.text = wide(commit.text);
            api_->free_commit(&commit);
        }
        if (!result.text.empty()) return result;

        RIME_STRUCT(RimeContext, context);
        if (api_->get_context(session_, &context)) {
            result.text = wide(context.commit_text_preview);
            const std::string_view preedit = context.composition.preedit ? context.composition.preedit : "";
            const int selected_end = context.composition.sel_start;
            if (allow_partial && selected_end > 0 && static_cast<size_t>(selected_end) < preedit.size()) {
                std::string remainder;
                for (const char c : preedit.substr(selected_end)) {
                    if (c >= 'a' && c <= 'z') remainder.push_back(c);
                    else if (c != ' ' && c != '\'') {
                        remainder.clear();
                        break;
                    }
                }
                if (!remainder.empty() && remainder.size() < input.size() && input.ends_with(remainder)) {
                    const std::string prefix(preedit.substr(0, selected_end));
                    auto selected = wide(prefix.c_str());
                    if (!selected.empty()) {
                        result.text = std::move(selected);
                        result.remainder = std::move(remainder);
                    }
                }
            }
            api_->free_context(&context);
        }
        api_->clear_composition(session_);
        return result;
    }

    bool loaded() const { return started_; }
    void set_option(const std::string& name, bool value) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!api_ || !session_ || !RIME_API_AVAILABLE(api_, set_option)) return;
        api_->set_option(session_, name.c_str(), value);
    }
    bool get_option(const std::string& name) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!api_ || !session_ || !RIME_API_AVAILABLE(api_, get_option)) return false;
        return api_->get_option(session_, name.c_str()) != False;
    }

private:
    bool started_{};
    RimeApi* api_{};
    RimeSessionId session_{};
    std::mutex mutex_;
};

// DllCanUnloadNow can read this flag from a different host thread.
std::atomic<bool> started{false};

Runtime& runtime() {
    static Runtime instance;
    started.store(instance.started(), std::memory_order_release);
    return instance;
}
}

bool rime_loaded() {
    return started.load(std::memory_order_acquire);
}

bool rime_set_option(const std::string& name, bool value) {
    Runtime& instance = runtime();
    if (!instance.loaded()) return false;
    instance.set_option(name, value);
    return true;
}

bool rime_get_option(const std::string& name) {
    Runtime& instance = runtime();
    return instance.loaded() && instance.get_option(name);
}

std::vector<Choice> rime_choices(const std::string& code) {
    return runtime().choices(code);
}

std::vector<std::wstring> rime_preview(const std::string& code, size_t limit) {
    return runtime().preview(code, limit);
}

Resolution rime_resolve(const std::string& code, int index, bool allow_partial) {
    return runtime().resolve(code, index, allow_partial);
}
}



