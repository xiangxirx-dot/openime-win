// SPDX-License-Identifier: GPL-3.0-or-later
// 非 Windows 平台（macOS / Linux）上的 rime 后端：与 App/src/rime_backend.cpp 同一组接口，
// 改用 librime 的 C API。词库、方案都来自 Resources/rime-data（Windows 版
// resources/rime/runtime/rime-data 的副本）。

#include "rime_backend.h"
#include "rime_api.h"

#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace pinyin {
namespace {

std::string env_or(const char* key, const char* fallback) {
    const char* value = std::getenv(key);
    return value && *value ? std::string(value) : std::string(fallback);
}

std::wstring widen(const std::string& utf8) {
    std::wstring out;
    out.reserve(utf8.size());
    size_t i = 0;
    while (i < utf8.size()) {
        const unsigned char lead = static_cast<unsigned char>(utf8[i]);
        unsigned point = 0;
        size_t extra = 0;
        if (lead < 0x80) { point = lead; }
        else if ((lead & 0xE0) == 0xC0) { point = lead & 0x1F; extra = 1; }
        else if ((lead & 0xF0) == 0xE0) { point = lead & 0x0F; extra = 2; }
        else if ((lead & 0xF8) == 0xF0) { point = lead & 0x07; extra = 3; }
        else { ++i; continue; }
        if (i + extra >= utf8.size()) break;
        for (size_t k = 1; k <= extra; ++k) point = (point << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
        i += extra + 1;
        out.push_back(static_cast<wchar_t>(point));
    }
    return out;
}

// librime 的 C API 是全局状态：一个进程只有一个 session，所有调用串行化。
struct RimeState {
    std::mutex lock;
    bool ready = false;
    RimeSessionId session = 0;
};

RimeState& state() {
    static RimeState instance;
    return instance;
}

bool ensure_ready_locked() {
    RimeState& s = state();
    if (s.ready && s.session) return true;

    const std::string shared = env_or("OPENIME_RIME_DATA", "");
    if (shared.empty()) return false;
    // 用户目录绝不能落在 $HOME 根上：rime 会往里写 build/、user.yaml、installation.yaml。
#ifdef __APPLE__
    const std::string fallback = env_or("HOME", "/tmp") + "/Library/Application Support/OpenIME/Rime";
#else
    const std::string data_home = env_or("XDG_DATA_HOME", (env_or("HOME", "/tmp") + "/.local/share").c_str());
    const std::string fallback = data_home + "/openime/rime";
#endif
    const std::string user = env_or("OPENIME_RIME_USER", fallback.c_str());

    RimeApi* api = rime_get_api();
    if (!api) return false;

    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = shared.c_str();
    traits.user_data_dir = user.c_str();
    traits.distribution_name = "OpenIME";
    traits.distribution_code_name = "openime";
    traits.distribution_version = "0.2.0";
    traits.app_name = "rime.openime";
    std::error_code ec;
    std::filesystem::create_directories(user, ec);

    api->setup(&traits);
    api->initialize(&traits);
    // 第一次跑（user 目录里还没有 build/）要现编词库，几十秒。
    api->start_maintenance(True);
    api->join_maintenance_thread();

    s.session = api->create_session();
    s.ready = s.session != 0;
    return s.ready;
}

}  // namespace

std::vector<Choice> rime_choices(const std::string& code, size_t want, bool* more) {
    std::vector<Choice> out;
    if (more) *more = false;
    RimeState& s = state();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!ensure_ready_locked()) return out;

    RimeApi* api = rime_get_api();
    if (!api->set_input(s.session, code.c_str())) return out;

    RIME_STRUCT(RimeContext, ctx);
    if (!api->get_context(s.session, &ctx)) return out;

    const int count = ctx.menu.num_candidates;
    for (int i = 0; i < count && out.size() < want; ++i) {
        Choice choice;
        choice.word = widen(ctx.menu.candidates[i].text ? ctx.menu.candidates[i].text : "");
        choice.hint = widen(ctx.menu.candidates[i].comment ? ctx.menu.candidates[i].comment : "");
        choice.index = i;
        out.push_back(std::move(choice));
    }
    if (more) *more = ctx.menu.is_last_page == False;
    api->free_context(&ctx);
    return out;
}

std::vector<Choice> rime_choices(const std::string& code) {
    return rime_choices(code, kRimeFull, nullptr);
}

Resolution rime_resolve(const std::string& code, int index, bool allow_partial) {
    (void)allow_partial;
    Resolution resolution;
    RimeState& s = state();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!ensure_ready_locked()) return resolution;

    RimeApi* api = rime_get_api();
    if (!api->set_input(s.session, code.c_str())) return resolution;
    if (index >= 0 && !api->select_candidate(s.session, static_cast<size_t>(index))) return resolution;

    RIME_STRUCT(RimeCommit, commit);
    if (api->get_commit(s.session, &commit)) {
        if (commit.text) resolution.text = widen(commit.text);
        api->free_commit(&commit);
    }
    return resolution;
}

std::vector<std::wstring> rime_preview(const std::string& code, size_t limit) {
    std::vector<std::wstring> out;
    RimeState& s = state();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!ensure_ready_locked()) return out;

    RimeApi* api = rime_get_api();
    if (!api->set_input(s.session, code.c_str())) return out;

    RIME_STRUCT(RimeCommit, commit);
    if (api->get_commit(s.session, &commit) && commit.text && *commit.text) {
        out.push_back(widen(commit.text));
        api->free_commit(&commit);
    }
    if (out.size() > limit) out.resize(limit);
    return out;
}

bool rime_loaded() {
    RimeState& s = state();
    std::lock_guard<std::mutex> guard(s.lock);
    return ensure_ready_locked();
}

bool rime_set_option(const std::string& name, bool value) {
    RimeState& s = state();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!ensure_ready_locked()) return false;
    RimeApi* api = rime_get_api();
    api->set_option(s.session, name.c_str(), value ? True : False);   // librime 的 set_option 返回 void
    return true;
}

bool rime_get_option(const std::string& name) {
    RimeState& s = state();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!ensure_ready_locked()) return false;
    RimeApi* api = rime_get_api();
    return api->get_option(s.session, name.c_str()) != 0;
}

}  // namespace pinyin
