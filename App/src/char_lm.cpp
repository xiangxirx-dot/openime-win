// SPDX-License-Identifier: GPL-3.0-or-later
#include "char_lm.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace pinyin::lm {
namespace {

// 文件格式（小端，见 Addons/tools/lm_eval.py 的 KneserNey.export / BinaryLM）：
//   'OLM1' | u32 阶数(=3) | u32 条数 ×5（tri, uni, bi, ctx1, ctx2）| f32 未见字的对数概率
//   tri：u64 键[n] + f32 值[n]；其余四张：u32 键[n] + f32 值[n]。键升序，每字 16 位，靠前的字在高位。
template <typename Key>
struct Table {
    const Key* keys = nullptr;
    const float* values = nullptr;
    uint32_t size = 0;
    bool find(Key key, float& out) const {
        const Key* end = keys + size;
        const Key* at = std::lower_bound(keys, end, key);
        if (at == end || *at != key) return false;
        out = values[at - keys];
        return true;
    }
};

struct Model {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const uint8_t* view = nullptr;
    size_t bytes = 0;
    Table<uint64_t> tri;
    Table<uint32_t> uni, bi, ctx1, ctx2;
    float floor = -20.0f;
    bool ok = false;

    ~Model() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

std::filesystem::path module_directory() {
    HMODULE module = nullptr;
    static const int anchor = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&anchor), &module))
        return {};
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(module, path, MAX_PATH)) return {};
    return std::filesystem::path(path).parent_path();
}

template <typename Key>
bool take(Table<Key>& table, uint32_t size, const uint8_t* base, size_t bytes, size_t& at) {
    const size_t need = size_t(size) * (sizeof(Key) + sizeof(float));
    if (at % alignof(Key) != 0 || at + need > bytes) return false;
    table.keys = reinterpret_cast<const Key*>(base + at);
    table.values = reinterpret_cast<const float*>(base + at + size_t(size) * sizeof(Key));
    table.size = size;
    at += need;
    return true;
}

void load(Model& model) {
    std::filesystem::path path = module_directory() / L"rime-data" / L"openime_lm.bin";
    // 自检/诊断工具可以指到别的模型（对拍、调参），生产环境没人设这个变量。
    wchar_t override_path[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"OPENIME_LM", override_path, MAX_PATH)) path = override_path;
    model.file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (model.file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(model.file, &size) || size.QuadPart < 32 || size.QuadPart > (256ll << 20)) return;
    model.mapping = CreateFileMappingW(model.file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!model.mapping) return;
    model.view = static_cast<const uint8_t*>(MapViewOfFile(model.mapping, FILE_MAP_READ, 0, 0, 0));
    if (!model.view) return;
    model.bytes = size_t(size.QuadPart);
    const uint8_t* base = model.view;
    uint32_t header[6];
    if (std::memcmp(base, "OLM1", 4) != 0) return;
    std::memcpy(header, base + 4, sizeof(header));
    if (header[0] != 3) return;
    std::memcpy(&model.floor, base + 28, sizeof(float));
    size_t at = 32;
    model.ok = take(model.tri, header[1], base, model.bytes, at) && take(model.uni, header[2], base, model.bytes, at) &&
               take(model.bi, header[3], base, model.bytes, at) && take(model.ctx1, header[4], base, model.bytes, at) &&
               take(model.ctx2, header[5], base, model.bytes, at) && at == model.bytes;
}

Model& model() {
    static Model instance;
    static std::once_flag once;
    std::call_once(once, [] { load(instance); });
    return instance;
}

}  // namespace

bool ready() { return model().ok; }

size_t mapped_bytes() { return model().ok ? model().bytes : 0; }

float logp(wchar_t h1, wchar_t h2, wchar_t c) {
    const Model& m = model();
    if (!m.ok) return 0.0f;
    float value = 0.0f;
    if (m.tri.find((uint64_t(uint16_t(h1)) << 32) | (uint64_t(uint16_t(h2)) << 16) | uint16_t(c), value)) return value;
    float gamma = 0.0f;   // 上下文没见过：回退系数为 1（对数 0）
    m.ctx2.find((uint32_t(uint16_t(h1)) << 16) | uint16_t(h2), gamma);
    if (m.bi.find((uint32_t(uint16_t(h2)) << 16) | uint16_t(c), value)) return gamma + value;
    float gamma1 = 0.0f;
    m.ctx1.find(uint16_t(h2), gamma1);
    if (!m.uni.find(uint16_t(c), value)) value = m.floor;
    return gamma + gamma1 + value;
}

}  // namespace pinyin::lm
