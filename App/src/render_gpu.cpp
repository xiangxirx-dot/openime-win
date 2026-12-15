// SPDX-License-Identifier: GPL-3.0-or-later
// GPU 渲染器（GPU 渲染器设计 §4、§8）：D3D11 设备 + DirectComposition 交换链交给屏幕，不再用分层窗口。
// R2：两层仍由 CPU 画、CPU 合成，整帧上传成交换链的后台缓冲；R3 起合成挪到着色器里。
// 系统 DLL 全部按需加载：输入法装进每个宿主进程，不给它们多挂硬依赖。
#include "render.h"
#include "render_d2d.h"
#include "crash_log.h"
#include "fx/fx_expr.h"
#include <map>
#include <string>
#include <d3d11.h>
#include <d3dcommon.h>
#include <d3dcompiler.h>
#include <shlobj.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace openime::render {
namespace {

// 设备丢失（驱动更新、TDR、睡眠唤醒）连续这么多次，本进程就一直用 CPU。
constexpr int kGiveUpAfter = 3;
std::atomic<int> g_failures{0};

HMODULE load_system(const wchar_t* name) { return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }

bool remote_session() { return GetSystemMetrics(SM_REMOTESESSION) != 0; }

// 调试：OPENIME_RENDER_LOG=路径 时把选了哪个渲染器、为什么退回 CPU 记下来（追加，不含任何输入内容）。
void note(const char* text) {
    char path[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableA("OPENIME_RENDER_LOG", path, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    FILE* file = nullptr;
    if (fopen_s(&file, path, "a") != 0 || !file) return;
    std::fprintf(file, "%s\n", text);
    std::fclose(file);
}

bool forced_cpu() {
    char value[8]{};
    return GetEnvironmentVariableA("OPENIME_RENDER", value, sizeof(value)) > 0 && std::strcmp(value, "cpu") == 0;
}

// 显卡设备、DXGI 工厂、DirectComposition 设备；系统模块只加载一次，进程结束前不卸。
struct Device {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDCompositionDevice> composition;

    bool create() {
        static HMODULE d3d11 = load_system(L"d3d11.dll");
        static HMODULE dxgi_dll = load_system(L"dxgi.dll");
        static HMODULE dcomp = load_system(L"dcomp.dll");
        if (!d3d11 || !dxgi_dll || !dcomp) return false;
        using CreateDevice = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*,
            UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
        using CreateFactory = HRESULT(WINAPI*)(UINT, REFIID, void**);
        using CreateComposition = HRESULT(WINAPI*)(IDXGIDevice*, REFIID, void**);
        const auto create_device = reinterpret_cast<CreateDevice>(
            reinterpret_cast<void*>(GetProcAddress(d3d11, "D3D11CreateDevice")));
        const auto create_factory = reinterpret_cast<CreateFactory>(
            reinterpret_cast<void*>(GetProcAddress(dxgi_dll, "CreateDXGIFactory2")));
        const auto create_composition = reinterpret_cast<CreateComposition>(
            reinterpret_cast<void*>(GetProcAddress(dcomp, "DCompositionCreateDevice")));
        if (!create_device || !create_factory || !create_composition) return false;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                            D3D_FEATURE_LEVEL_10_0};
        // 只要硬件设备：软件模拟（WARP）比现在的 CPU 渲染器还慢，不如直接走 CPU。
        HRESULT hr = create_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
            ARRAYSIZE(levels), D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, context.GetAddressOf());
        if (hr == E_INVALIDARG)   // 老运行时不认识 11_1
            hr = create_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels + 1,
                ARRAYSIZE(levels) - 1, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, context.GetAddressOf());
        if (FAILED(hr) || FAILED(device.As(&dxgi))) return false;
        if (FAILED(create_factory(0, IID_PPV_ARGS(factory.GetAddressOf())))) return false;
        return SUCCEEDED(create_composition(dxgi.Get(), IID_PPV_ARGS(composition.GetAddressOf())));
    }
    bool lost() const { return !device || device->GetDeviceRemovedReason() != S_OK; }
};

// 一个界面线程一台：D3D11 的立即上下文和 DirectComposition 设备都不是线程安全的，
// 而同一个宿主进程里可能有几个线程各自挂着输入法。
Device* shared_device() {
    thread_local Device* device = nullptr;
    if (device && device->lost()) {
        delete device;
        device = nullptr;
    }
    if (!device) {
        auto fresh = new Device();
        if (!fresh->create()) {
            delete fresh;
            return nullptr;
        }
        device = fresh;
    }
    return device;
}


// ── R3：合成与粒子投影的着色器（逐像素照抄 render_cpu.cpp 的整数算式） ──────────────
constexpr char kCompositeHlsl[] = R"HLSL(
cbuffer Frame : register(b0) {
    int width, height, left, top;
    int panel_w, panel_h, radius, reach;
    int has_shadow, background_ready, interior_l, interior_t;
    int interior_r, interior_b, tap_count, margins;
    float panel_opacity, pad0, pad1, pad2;
};
struct Column { float border_ready; float resize_opacity; int rounding; int hit_top; int hit_bottom; };
Texture2D<float4> base_layer : register(t0);
Texture2D<float4> ink_layer : register(t1);
Texture2D<float> coverage : register(t2);
StructuredBuffer<Column> columns : register(t3);
StructuredBuffer<uint> settled : register(t4);
Texture2D<uint> shadow_map : register(t5);
StructuredBuffer<int2> taps : register(t6);
StructuredBuffer<uint> shade : register(t7);     // tap × 256
StructuredBuffer<uint> stops : register(t8);     // 256

float4 vs_main(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

uint3 load_rgb(Texture2D<float4> layer, int2 p, out uint a) {
    float4 v = layer.Load(int3(p, 0));
    uint4 u = uint4(round(v * 255.0));
    a = u.a;
    return u.rgb;
}

// 粒子投影：CPU 版是「每个亮点往四周撒」，这里倒过来「每个像素往四周收」，取最大值，结果相同。
uint ps_shadow(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    uint best = 0;
    for (int i = 0; i < tap_count; ++i) {
        int2 src = p - taps[i];
        if (src.x < 0 || src.y < 0 || src.x >= width || src.y >= height) continue;
        if (src.y > interior_t && src.y < interior_b && src.x > interior_l && src.x < interior_r) continue;
        uint a;
        uint3 c = load_rgb(ink_layer, src, a);
        if ((c.r | c.g | c.b) == 0) continue;
        uint b = max(c.r, max(c.g, c.b));
        if (b < 5 || (uint)i >= stops[b]) continue;
        best = max(best, shade[i * 256 + b]);
    }
    return best;
}

float border_halo(int x, int y) {
    int dx = max(radius - x, x - (panel_w - 1 - radius));
    int dy = max(radius - y, y - (panel_h - 1 - radius));
    if (dx > radius + reach || dy > radius + reach) return 0;
    int ex = max(0, dx), ey = max(0, dy);
    float edge = sqrt((float)(ex * ex + ey * ey)) - radius;
    if (edge < 0 || edge >= reach) return 0;
    float fade = 1 - edge / reach;
    return 0.23 * fade * fade * fade;
}

float4 ps_composite(float4 pos : SV_Position) : SV_Target {
    int col = (int)pos.x, row = (int)pos.y;
    int x = col - left, y = row - top;
    Column column = columns[col];
    uint unused;
    uint3 bg = load_rgb(base_layer, int2(col, row), unused);
    uint3 fg = load_rgb(ink_layer, int2(col, row), unused);
    int rounding = column.rounding;
    bool inside = x >= 0 && x < panel_w && y >= rounding && y < panel_h - rounding;
    bool beyond_halo = column.border_ready <= 0 || x < -reach || x > panel_w - 1 + reach || y < -reach || y > panel_h - 1 + reach;
    uint shadow_cov = has_shadow ? shadow_map.Load(int3(col, row, 0)) : 0;
    uint hit = (y >= column.hit_top && y < column.hit_bottom) ? 1 : 0;
    if (!inside && (fg.r | fg.g | fg.b) == 0 && beyond_halo && !(has_shadow && shadow_cov))
        return float4(0, 0, 0, hit / 255.0);
    uint alpha = max(fg.r, max(fg.g, fg.b));
    uint beneath = 0;
    if (inside && background_ready && column.resize_opacity == 1.0) {
        beneath = settled[alpha];
    } else if (inside) {
        float deposited = background_ready ? 1.0 : coverage.Load(int3(x, y, 0));
        beneath = (uint)((255 - alpha) * deposited * column.resize_opacity * panel_opacity);
    }
    bool rim = x < 0 || x >= panel_w || y < rounding || y >= panel_h - rounding;
    uint shadow = 0;
    if (has_shadow && rim) shadow = shadow_cov * (255 - alpha) / 255;
    uint halo = 0;
    if (column.border_ready > 0 && rim) halo = (uint)((255 - alpha - shadow) * border_halo(x, y) * column.border_ready);
    uint a = max(alpha + beneath + shadow + halo, hit);
    uint r = fg.r + (bg.r * beneath + 205 * halo) / 255;
    uint g = fg.g + (bg.g * beneath + 157 * halo) / 255;
    uint b = fg.b + (bg.b * beneath + 255 * halo) / 255;
    return float4(r, g, b, a) / 255.0;
}
)HLSL";

// ── R5：post 滤镜（scanlines / band / tear），整数算式照抄 fx_paint.cpp 的 apply_filters ──
constexpr char kFilterHlsl[] = R"HLSL(
cbuffer Filter : register(b0) {
    int kind, view_l, view_t, view_w;
    int view_h, unit, every, keep;
    float center, reach, amount, edge;
    float4 tint;                 // 0–255
    int4 bands[6];               // y0, y1, shift, tint
    int band_count, split, pad0, pad1;
    float4 tints[3];
    float tint_amount, pad2, pad3, pad4;
};
Texture2D<float4> source : register(t0);
uint4 load(int x, int y) { return uint4(round(source.Load(int3(x, y, 0)) * 255.0)); }   // rgba
float4 vs_main(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
uint4 add_light(uint4 p, float r, float g, float b) {
    uint pr = min(255u, p.r + (uint)r), pg = min(255u, p.g + (uint)g), pb = min(255u, p.b + (uint)b);
    return uint4(pr, pg, pb, max(p.a, max(pr, max(pg, pb))));
}
float4 ps_filter(float4 pos : SV_Position) : SV_Target {
    int col = (int)pos.x, row = (int)pos.y;
    uint4 p = load(col, row);
    int x = col - view_l, y = row - view_t;
    if (x < 0 || y < 0 || x >= view_w || y >= view_h) return p / 255.0;
    if (kind == 0) {
        if ((y / unit) % every != every - 1 || p.a < 8) return p / 255.0;
        return uint4(p.r * keep / 256, p.g * keep / 256, p.b * keep / 256, p.a) / 255.0;
    }
    if (kind == 1) {
        float d = abs(y - center) / reach;
        if (d >= 1 || p.a < 8) return p / 255.0;
        float k = amount * (1 - d) * (1 - d);
        if (y - center > 0 && y - center < unit) k += edge;
        return add_light(p, tint.r * k, tint.g * k, tint.b * k) / 255.0;
    }
    int found = -1;
    for (int i = 0; i < band_count; ++i)
        if (y >= bands[i].x && y < bands[i].y) found = i;
    if (found < 0 && split == 0) return p / 255.0;
    if (p.a == 0) return p / 255.0;
    int shift = found >= 0 ? bands[found].z : 0;
    int spread = found >= 0 ? split * 2 : split;
    uint4 red = load(view_l + clamp(x - shift + spread, 0, view_w - 1), row);
    uint4 green = load(view_l + clamp(x - shift, 0, view_w - 1), row);
    uint4 blue = load(view_l + clamp(x - shift - spread, 0, view_w - 1), row);
    uint4 o = uint4(red.r, green.g, blue.b, max(max(red.a, max(green.a, blue.a)), max(red.r, max(green.g, blue.b))));
    if (found >= 0 && o.a != 0) {
        float4 t = tints[bands[found].w];
        o = add_light(o, t.r * tint_amount, t.g * tint_amount, t.b * tint_amount);
    }
    return o / 255.0;
}
)HLSL";

struct FilterConstants {
    int kind, view_l, view_t, view_w;
    int view_h, unit, every, keep;
    float center, reach, amount, edge;
    float tint[4];
    int bands[6][4];
    int band_count, split, pad0, pad1;
    float tints[3][4];
    float tint_amount, pad2, pad3, pad4;
};

struct FrameConstants {
    int width, height, left, top;
    int panel_w, panel_h, radius, reach;
    int has_shadow, background_ready, interior_l, interior_t;
    int interior_r, interior_b, tap_count, margins;
    float panel_opacity, pad0, pad1, pad2;
};
struct GpuColumn { float border_ready, resize_opacity; int rounding, hit_top, hit_bottom; };

// 粒子投影的抽头和深浅表：和 render_cpu.cpp 的 scatter_particle_shadow 同一套算法（排序、提前停）。
struct ShadowTable {
    int radius = -1;
    std::vector<int> taps;            // dx, dy 交替
    std::vector<std::uint32_t> shade; // tap × 256
    std::vector<std::uint32_t> stop;  // 256
    int count = 0;
    void build(int r) {
        if (radius == r) return;
        radius = r;
        struct Tap { int x, y, weight; };
        Tap list[121];
        count = 0;
        const int span = (r + 1) * (r + 1);
        for (int dy = -r; dy <= r; ++dy)
            for (int dx = -r; dx <= r; ++dx) {
                const int d = dx * dx + dy * dy;
                if (d && d <= r * r) list[count++] = {dx, dy, (span - d) * (span - d)};
            }
        const unsigned divisor = static_cast<unsigned>(span * span * 5);
        std::stable_sort(list, list + count, [](const Tap& a, const Tap& b) { return a.weight > b.weight; });
        taps.assign(static_cast<size_t>(count) * 2, 0);
        for (int i = 0; i < count; ++i) taps[2 * i] = list[i].x, taps[2 * i + 1] = list[i].y;
        shade.assign(static_cast<size_t>(count) * 256, 0);
        stop.assign(256, 0);
        for (unsigned level = 0; level < 256; ++level) {
            int live = 0;
            for (int i = 0; i < count; ++i) {
                const unsigned strength = level * static_cast<unsigned>(list[i].weight) / divisor;
                if (!strength) break;
                shade[static_cast<size_t>(i) * 256 + level] = std::min(42u, strength);
                live = i + 1;
            }
            stop[level] = static_cast<std::uint32_t>(live);
        }
    }
};


using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
    ID3DBlob**, ID3DBlob**);

CompileFn shader_compiler() {
    static HMODULE module = load_system(L"d3dcompiler_47.dll");
    static CompileFn compile = module ? reinterpret_cast<CompileFn>(
        reinterpret_cast<void*>(GetProcAddress(module, "D3DCompile"))) : nullptr;
    return compile;
}

// 着色器缓存（GPU 渲染器设计 §5）：按「源码 + 入口 + 目标 + 版本」的哈希，把编好的字节码存在
// %LOCALAPPDATA%\OpenIME\shader-cache\（OPENIME_SHADER_CACHE 可改目录，测试用）。第二次启动直接读，不再编译。
constexpr char kCacheVersion[] = "openime-shader-1";

std::wstring cache_directory() {
    wchar_t custom[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"OPENIME_SHADER_CACHE", custom, MAX_PATH);
    if (length && length < MAX_PATH) return custom;
    wchar_t local[MAX_PATH]{};
    const DWORD got = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (!got || got >= MAX_PATH) return {};
    return std::wstring(local) + L"\\OpenIME\\shader-cache";
}

std::uint64_t cache_key(const char* source, size_t length, const char* entry, const char* target) {
    std::uint64_t hash = 1469598103934665603ull;
    const auto feed = [&](const char* data, size_t size) {
        for (size_t i = 0; i < size; ++i) {
            hash ^= static_cast<unsigned char>(data[i]);
            hash *= 1099511628211ull;
        }
        hash ^= 0xff;
        hash *= 1099511628211ull;
    };
    feed(kCacheVersion, sizeof(kCacheVersion) - 1);
    feed(source, length);
    feed(entry, std::strlen(entry));
    feed(target, std::strlen(target));
    return hash;
}

using CreateBlobFn = HRESULT(WINAPI*)(SIZE_T, ID3DBlob**);

ComPtr<ID3DBlob> compile_shader(const char* source, size_t length, const char* entry, const char* target) {
    const CompileFn compile = shader_compiler();
    if (!compile) return nullptr;
    static HMODULE module = load_system(L"d3dcompiler_47.dll");
    static CreateBlobFn create_blob = module ? reinterpret_cast<CreateBlobFn>(
        reinterpret_cast<void*>(GetProcAddress(module, "D3DCreateBlob"))) : nullptr;
    const std::wstring directory = cache_directory();
    wchar_t name[32];
    swprintf_s(name, L"\\%016llx.cso", static_cast<unsigned long long>(cache_key(source, length, entry, target)));
    const std::wstring path = directory.empty() ? std::wstring() : directory + name;
    if (!path.empty() && create_blob) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size{};
            ComPtr<ID3DBlob> cached;
            DWORD read = 0;
            const bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 22)
                && SUCCEEDED(create_blob(static_cast<SIZE_T>(size.QuadPart), cached.GetAddressOf()))
                && ReadFile(file, cached->GetBufferPointer(), static_cast<DWORD>(size.QuadPart), &read, nullptr)
                && read == size.QuadPart;
            CloseHandle(file);
            if (ok) return cached;
        }
    }
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(compile(source, length, "openime", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
            code.GetAddressOf(), errors.GetAddressOf()))) {
        if (errors) note(static_cast<const char*>(errors->GetBufferPointer()));
        return nullptr;
    }
    if (!path.empty()) {
        // 先写临时文件再改名：几个进程同时写同一个缓存不会读到半截。
        SHCreateDirectoryExW(nullptr, directory.c_str(), nullptr);
        const std::wstring temporary = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            const bool ok = WriteFile(file, code->GetBufferPointer(), static_cast<DWORD>(code->GetBufferSize()), &written, nullptr)
                && written == code->GetBufferSize();
            CloseHandle(file);
            if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(temporary.c_str());
        }
    }
    return code;
}

// 一个结构化缓冲（只读，着色器里按 StructuredBuffer 用）：内容变了就整块重传，大小变了就重建。
struct GpuBuffer {
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ShaderResourceView> view;
    UINT stride = 0, count = 0;
    bool upload(ID3D11Device* device, ID3D11DeviceContext* context, const void* data, UINT element, UINT n) {
        if (!n) return false;
        if (!buffer || stride != element || count < n) {
            buffer.Reset();
            view.Reset();
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = element * n;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.StructureByteStride = element;
            if (FAILED(device->CreateBuffer(&desc, nullptr, buffer.GetAddressOf()))) return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = DXGI_FORMAT_UNKNOWN;
            srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            srv.Buffer.NumElements = n;
            if (FAILED(device->CreateShaderResourceView(buffer.Get(), &srv, view.GetAddressOf()))) return false;
            stride = element;
            count = n;
        }
        D3D11_BOX box{0, 0, 0, element * n, 1, 1};
        context->UpdateSubresource(buffer.Get(), 0, &box, data, 0, 0);
        return true;
    }
};

// 一张 2D 纹理（可选可渲染）：尺寸变了才重建。
struct GpuTexture {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<ID3D11RenderTargetView> target;
    int width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool ensure(ID3D11Device* device, int w, int h, DXGI_FORMAT f, bool renderable) {
        if (texture && w == width && h == height && f == format) return true;
        texture.Reset();
        view.Reset();
        target.Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(w);
        desc.Height = static_cast<UINT>(h);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = f;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (renderable ? D3D11_BIND_RENDER_TARGET : 0);
        if (FAILED(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()))
            || FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf())))
            return false;
        if (renderable && FAILED(device->CreateRenderTargetView(texture.Get(), nullptr, target.GetAddressOf())))
            return false;
        width = w;
        height = h;
        format = f;
        return true;
    }
};

// 着色器和常量缓冲：每台设备编一次。
// ── R7：最后一遍（倾斜、高光、泛光）──
// 泛光：半分辨率的浮点纹理里先取亮部（2×2 平均），横竖各模糊一遍，最后加回去。
// 倾斜：每个输出像素按逆透视变换找回合成图上的位置，双线性取样；角度为 0 时正好取在像素中心，和原图一样。
constexpr char kStageHlsl[] = R"HLSL(
cbuffer Stage : register(b0) {
    float4 h0, h1, h2;        // 逆透视矩阵的三行：输出像素 → 合成图上的位置
    float2 size; float bloom; float highlight;
    float4 panel;             // 面板在合成图里的 l, t, r, b（像素）
    float2 texel; float spread; float threshold;
    float2 direction; float2 pad;
};
Texture2D<float4> source : register(t0);
Texture2D<float4> glow : register(t1);
SamplerState smooth_clamp : register(s0);

float4 vs_main(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 ps_bright(float4 pos : SV_Position) : SV_Target {
    float4 c = source.SampleLevel(smooth_clamp, pos.xy * 2 * texel, 0);
    float peak = max(c.r, max(c.g, c.b));
    float k = saturate((peak - threshold) / max(1e-4, 1 - threshold));
    return float4(c.rgb * k * k, 0);
}

float4 ps_blur(float4 pos : SV_Position) : SV_Target {
    const float w[5] = {0.2270270270, 0.1945945946, 0.1216216216, 0.0540540541, 0.0162162162};
    float2 uv = pos.xy * texel;
    float4 sum = source.SampleLevel(smooth_clamp, uv, 0) * w[0];
    [unroll] for (int i = 1; i < 5; ++i) {
        float2 o = direction * texel * (i * spread);
        sum += (source.SampleLevel(smooth_clamp, uv + o, 0) + source.SampleLevel(smooth_clamp, uv - o, 0)) * w[i];
    }
    return sum;
}

float4 ps_stage(float4 pos : SV_Position) : SV_Target {
    float3 p = float3(pos.xy, 1);
    float w = dot(h2.xyz, p);
    float2 s = abs(w) > 1e-6 ? float2(dot(h0.xyz, p), dot(h1.xyz, p)) / w : float2(-1, -1);
    float4 c = 0;
    if (s.x >= 0 && s.y >= 0 && s.x <= size.x && s.y <= size.y) c = source.SampleLevel(smooth_clamp, s / size, 0);
    if (highlight >= 0 && c.a > 0) {
        // 一道斜着的光从左上扫到右下，只亮在有东西的地方
        float2 q = (s - panel.xy) / max(panel.zw - panel.xy, float2(1, 1));
        float d = (q.x * 0.8 + q.y * 0.35 - (highlight * 1.6 - 0.3)) / 0.09;
        c.rgb += exp(-d * d) * 0.2 * c.a;
    }
    if (bloom > 0) c.rgb += glow.SampleLevel(smooth_clamp, pos.xy / size, 0).rgb * bloom;
    float a = max(c.a, max(c.r, max(c.g, c.b)));    // 预乘：加上去的光自己带不透明度
    return saturate(float4(c.rgb, a));
}
)HLSL";

struct StageConstants {
    float h0[4], h1[4], h2[4];
    float size[2], bloom, highlight;
    float panel[4];
    float texel[2], spread, threshold;
    float direction[2], pad[2];
};
static_assert(sizeof(StageConstants) % 16 == 0);

struct Pipeline {
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> shadow, composite, filter;
    ComPtr<ID3D11Buffer> constants, filter_constants;
    // R7 的最后一遍：第一次用到时才编（低档位永远不编）。
    ComPtr<ID3D11PixelShader> bright, blur, stage;
    ComPtr<ID3D11Buffer> stage_constants;
    ComPtr<ID3D11SamplerState> sampler;
    bool stage_ready = false, stage_failed = false;
    bool build_stage(ID3D11Device* device) {
        if (stage_ready || stage_failed) return stage_ready;
        stage_failed = true;
        const size_t length = sizeof(kStageHlsl) - 1;
        auto ps_bright = compile_shader(kStageHlsl, length, "ps_bright", "ps_5_0");
        auto ps_blur = compile_shader(kStageHlsl, length, "ps_blur", "ps_5_0");
        auto ps_stage = compile_shader(kStageHlsl, length, "ps_stage", "ps_5_0");
        if (!ps_bright || !ps_blur || !ps_stage) return false;
        if (FAILED(device->CreatePixelShader(ps_bright->GetBufferPointer(), ps_bright->GetBufferSize(), nullptr, bright.GetAddressOf()))
            || FAILED(device->CreatePixelShader(ps_blur->GetBufferPointer(), ps_blur->GetBufferSize(), nullptr, blur.GetAddressOf()))
            || FAILED(device->CreatePixelShader(ps_stage->GetBufferPointer(), ps_stage->GetBufferSize(), nullptr, stage.GetAddressOf())))
            return false;
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(StageConstants);
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&desc, nullptr, stage_constants.GetAddressOf()))) return false;
        D3D11_SAMPLER_DESC sampling{};
        sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampling.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&sampling, sampler.GetAddressOf()))) return false;
        stage_failed = false;
        stage_ready = true;
        return true;
    }
    bool ready = false, failed = false;
    bool build(ID3D11Device* device) {
        if (ready || failed) return ready;
        failed = true;
        const size_t length = sizeof(kCompositeHlsl) - 1;
        auto vs = compile_shader(kCompositeHlsl, length, "vs_main", "vs_5_0");
        auto ps_shadow = compile_shader(kCompositeHlsl, length, "ps_shadow", "ps_5_0");
        auto ps_composite = compile_shader(kCompositeHlsl, length, "ps_composite", "ps_5_0");
        auto ps_filter = compile_shader(kFilterHlsl, sizeof(kFilterHlsl) - 1, "ps_filter", "ps_5_0");
        if (!vs || !ps_shadow || !ps_composite || !ps_filter) return false;
        if (FAILED(device->CreatePixelShader(ps_filter->GetBufferPointer(), ps_filter->GetBufferSize(), nullptr,
                filter.GetAddressOf())))
            return false;
        if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, vertex.GetAddressOf()))
            || FAILED(device->CreatePixelShader(ps_shadow->GetBufferPointer(), ps_shadow->GetBufferSize(), nullptr,
                shadow.GetAddressOf()))
            || FAILED(device->CreatePixelShader(ps_composite->GetBufferPointer(), ps_composite->GetBufferSize(), nullptr,
                composite.GetAddressOf())))
            return false;
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(FrameConstants);
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&desc, nullptr, constants.GetAddressOf()))) return false;
        desc.ByteWidth = sizeof(FilterConstants);
        if (FAILED(device->CreateBuffer(&desc, nullptr, filter_constants.GetAddressOf()))) return false;
        failed = false;
        ready = true;
        return true;
    }
};

// 每个界面线程一套（跟设备走）；设备换了就重编。
Pipeline* pipeline_for(Device* device) {
    thread_local Pipeline pipeline;
    thread_local ID3D11Device* owner = nullptr;
    if (owner != device->device.Get()) {
        pipeline = Pipeline{};
        owner = device->device.Get();
    }
    return pipeline.build(device->device.Get()) ? &pipeline : nullptr;
}

bool env_set(const char* name) {
    char value[4]{};
    return GetEnvironmentVariableA(name, value, sizeof(value)) > 0;
}

class GpuRenderer final : public Renderer {
public:
    explicit GpuRenderer(Device* device)
        : device_(device), compositor_(make_cpu_compositor()), painter_(make_d2d_painter(device->dxgi.Get())) {}

    // 有 D2D 画面时两层直接画在显卡纹理上（direct_）；没有就退回 R3：GDI 画在 CPU 位图上，再上传。
    bool begin(int w, int h, POINT origin) override {
        width_ = w;
        height_ = h;
        origin_ = origin;
        direct_ = false;
        if (painter_ && base_.ensure(device_->device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM, true)
            && ink_.ensure(device_->device.Get(), w, h, DXGI_FORMAT_B8G8R8A8_UNORM, true)
            && painter_->begin(base_.texture.Get(), ink_.texture.Get(), origin)) {
            direct_ = true;
            return true;
        }
        return compositor_->begin(w, h, origin);
    }
    Surface* layer_surface(int layer) override { return direct_ && painter_ ? painter_->surface(layer) : nullptr; }
    HDC base_dc() override { return compositor_->base_dc(); }
    HDC ink_dc() override { return compositor_->ink_dc(); }
    DWORD* ink_pixels() override { return compositor_->ink_pixels(); }
    void reset_cache() override {
        compositor_->reset_cache();
        if (painter_) painter_->reset_cache();
    }
    bool gpu() const override { return true; }
    DWORD window_style() const override {
        // 不是分层窗口：画面由 DirectComposition 给，窗口自己没有重定向位图。鼠标靠 WM_NCHITTEST（面板外回 HTTRANSPARENT）。
        return WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP;
    }

    bool present(HWND window, POINT position, const FrameInput& input) override {
        if (direct_ && !painter_->end()) return fail();
        // CPU 上的 post 程序只有 CPU 渲染器会给；GPU 渲染器拿到的是滤镜参数（input.filters），在着色器里跑。
        Pipeline* pipeline = input.post ? nullptr : pipeline_for(device_);
        if (!pipeline) {
            if (direct_ && !layers_to_cpu()) return fail();
            return show(window, position, compositor_->compose(cpu_ready(input)));
        }
        if (!size_chain(width_, height_) || !bind(window)) return fail();
        ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(chain_->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf())))) return fail();
        // R7 的最后一遍（倾斜 / 高光 / 泛光）要做时，合成和滤镜先写进中间纹理 staged_，最后一遍再写进交换链。
        // 着色器编不出来就不做这一遍，画面照常（平面版）。
        const bool staged = input.stage.active() && pipeline->build_stage(device_->device.Get())
            && staged_.ensure(device_->device.Get(), width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, true);
        ID3D11Texture2D* composed = staged ? staged_.texture.Get() : buffer.Get();
        if (input.filters.empty()) {
            if (!compose_on_gpu(*pipeline, input, composed, !direct_)) return fail();
        } else {
            // 合成进中间纹理，滤镜一遍遍来回倒，最后一遍写进交换链（或 staged_）。
            if (!post_a_.ensure(device_->device.Get(), width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, true)
                || !post_b_.ensure(device_->device.Get(), width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, true)
                || !compose_on_gpu(*pipeline, input, post_a_.texture.Get(), !direct_)
                || !run_filters(*pipeline, input, composed))
                return fail();
        }
        const bool dump = env_set("OPENIME_DUMP_FRAME"), verify = env_set("OPENIME_RENDER_VERIFY");
        // 对照只比合成（CPU 渲染器没有最后一遍）；转储的是最终画面。
        if (verify) {
            std::vector<DWORD> frame;
            if (read_back(composed, frame)) compare_with_cpu(input, frame);
        }
        if (staged && env_set("OPENIME_RENDER_VERIFY"))
        {
            char line[128];
            std::snprintf(line, sizeof(line), "stage: tilt %.2f %.2f, highlight %.2f, bloom %.2f", input.stage.tilt_x,
                input.stage.tilt_y, input.stage.highlight, input.stage.bloom);
            note(line);
        }
        if (staged && !run_stage(*pipeline, input, buffer.Get())) return fail();
        if (dump) {
            std::vector<DWORD> frame;
            if (read_back(buffer.Get(), frame)) dump_frame(frame.data(), width_, height_);
        }
        return finish(window, position);
    }
    bool present_glow(HWND window, POINT position) override {
        if (direct_ && (!painter_->end() || !layers_to_cpu())) return fail();
        return show(window, position, compositor_->compose_glow());
    }

    void set_opacity(HWND window, BYTE alpha) override {
        opacity_ = alpha;
        if (window != window_ || !effect_) return;
        effect_->SetOpacity(alpha / 255.0f);
        device_->composition->Commit();
    }

private:
    bool bind(HWND window) {
        if (window == window_ && target_) return true;
        target_.Reset();
        visual_.Reset();
        effect_.Reset();
        window_ = window;
        auto* composition = device_->composition.Get();
        if (FAILED(composition->CreateTargetForHwnd(window, TRUE, target_.GetAddressOf()))
            || FAILED(composition->CreateVisual(visual_.GetAddressOf()))
            || FAILED(composition->CreateEffectGroup(effect_.GetAddressOf())))
            return false;
        effect_->SetOpacity(opacity_ / 255.0f);
        visual_->SetEffect(effect_.Get());
        if (chain_) visual_->SetContent(chain_.Get());
        return SUCCEEDED(target_->SetRoot(visual_.Get()));
    }

    bool size_chain(int w, int h) {
        if (chain_ && w == chain_w_ && h == chain_h_) return true;
        if (chain_) {
            if (FAILED(chain_->ResizeBuffers(2, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_B8G8R8A8_UNORM, 0)))
                return false;
        } else {
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = static_cast<UINT>(w);
            desc.Height = static_cast<UINT>(h);
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            if (FAILED(device_->factory->CreateSwapChainForComposition(device_->device.Get(), &desc, nullptr,
                    chain_.GetAddressOf())))
                return false;
            if (visual_) visual_->SetContent(chain_.Get());
        }
        chain_w_ = w;
        chain_h_ = h;
        return true;
    }

    bool show(HWND window, POINT position, const DWORD* pixels) {
        if (!pixels || width_ <= 0 || height_ <= 0) return false;
        if (!size_chain(width_, height_) || !bind(window)) return fail();
        ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(chain_->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf())))) return fail();
        device_->context->UpdateSubresource(buffer.Get(), 0, nullptr, pixels, static_cast<UINT>(width_) * 4, 0);
        return finish(window, position);
    }

    bool finish(HWND window, POINT position) {
        // 不等垂直同步：特效帧跑在宿主的界面线程上，等一次就是卡一次；节拍由 FramePacer 管。
        const HRESULT presented = chain_->Present(0, 0);
        if (presented == DXGI_ERROR_DEVICE_REMOVED || presented == DXGI_ERROR_DEVICE_RESET || FAILED(presented))
            return fail();
        if (FAILED(device_->composition->Commit())) return fail();
        // 分层窗口的 UpdateLayeredWindow 会顺手挪窗口、改大小；这里自己来。
        SetWindowPos(window, nullptr, position.x, position.y, width_, height_,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
        if (!shown_once_) note("gpu: first frame presented");
        shown_once_ = true;
        g_failures = 0;
        return true;
    }

    // ── R3：合成在显卡上做（算式见 kCompositeHlsl，与 render_cpu.cpp 逐项对应） ──
    bool compose_on_gpu(Pipeline& pipeline, const FrameInput& input, ID3D11Texture2D* target, bool upload) {
        ID3D11Device* device = device_->device.Get();
        ID3D11DeviceContext* context = device_->context.Get();
        const int w = width_, h = height_;
        const UINT pitch = static_cast<UINT>(w) * 4;
        if (upload) {
            if (!base_.ensure(device, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, true)
                || !ink_.ensure(device, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, true))
                return false;
            context->UpdateSubresource(base_.texture.Get(), 0, nullptr, compositor_->base_pixels(), pitch, 0);
            context->UpdateSubresource(ink_.texture.Get(), 0, nullptr, compositor_->ink_pixels(), pitch, 0);
        }

        const int left = input.left, top = input.top, radius = input.radius;
        const int panel_width = input.panel_width, panel_height = input.panel_height;
        const auto* mask = input.mask;
        const bool background_ready = !mask || !mask->cover;
        const bool edge_halo = mask && mask->edge && !mask->halo.empty();
        columns_.resize(static_cast<size_t>(w));
        for (int col = 0; col < w; ++col) {
            const int x = col - left;
            auto& column = columns_[static_cast<size_t>(col)];
            column.border_ready = edge_halo
                ? static_cast<float>(mask->halo[static_cast<size_t>(std::clamp(x, 0, panel_width - 1))]) : 0.0f;
            column.hit_top = column.hit_bottom = 0;
            for (const auto& hit : input.hits) {
                if (x >= hit.left && x < hit.right) {
                    column.hit_top = static_cast<int>(hit.top);
                    column.hit_bottom = static_cast<int>(hit.bottom);
                    break;
                }
            }
            double resize_opacity = 1.0;
            if (input.resize_time < input.resize_duration && panel_width > input.resize_from && x >= input.resize_from) {
                const double along = (x - input.resize_from) / double(panel_width - input.resize_from);
                const double coverage = std::clamp((input.resize_time / input.resize_duration - 0.58 * along) / 0.42, 0.0, 1.0);
                resize_opacity = coverage * coverage * (3 - 2 * coverage);
            }
            column.resize_opacity = static_cast<float>(resize_opacity);
            const int corner = std::max({0, radius - x, x - (panel_width - 1 - radius)});
            column.rounding = corner > radius ? h : radius - static_cast<int>(std::sqrt(radius * radius - corner * corner));
        }
        std::uint32_t settled[256];
        for (unsigned level = 0; level < 256; ++level)
            settled[level] = static_cast<std::uint32_t>((255 - level) * 1.0 * 1.0 * input.panel_opacity);
        if (!columns_buffer_.upload(device, context, columns_.data(), sizeof(GpuColumn), static_cast<UINT>(w))
            || !settled_buffer_.upload(device, context, settled, 4, 256))
            return false;
        ID3D11ShaderResourceView* coverage_view = nullptr;
        if (!background_ready && panel_width > 0 && panel_height > 0 && mask->gpu) {
            if (!render_mask(pipeline, *mask, panel_width, panel_height)) return false;
            coverage_view = coverage_.view.Get();
        } else if (!background_ready && panel_width > 0 && panel_height > 0) {
            if (!coverage_.ensure(device, panel_width, panel_height, DXGI_FORMAT_R32_FLOAT, true)) return false;
            coverage_values_.resize(mask->coverage.size());
            for (size_t i = 0; i < coverage_values_.size(); ++i) coverage_values_[i] = static_cast<float>(mask->coverage[i]);
            context->UpdateSubresource(coverage_.texture.Get(), 0, nullptr, coverage_values_.data(),
                static_cast<UINT>(panel_width) * 4, 0);
            coverage_view = coverage_.view.Get();
        }

        FrameConstants constants{};
        constants.width = w;
        constants.height = h;
        constants.left = left;
        constants.top = top;
        constants.panel_w = panel_width;
        constants.panel_h = panel_height;
        constants.radius = radius;
        constants.reach = input.halo_reach;
        constants.has_shadow = input.margins && (left || top);
        constants.background_ready = background_ready;
        constants.panel_opacity = static_cast<float>(input.panel_opacity);
        const int inset = radius + input.shadow_radius + 1;
        constants.interior_l = left + inset;
        constants.interior_t = top + inset;
        constants.interior_r = left + panel_width - inset;
        constants.interior_b = top + panel_height - inset;
        if (constants.has_shadow) {
            table_.build(input.shadow_radius);
            constants.tap_count = table_.count;
            if (uploaded_radius_ != table_.radius) {
                if (!taps_buffer_.upload(device, context, table_.taps.data(), 8, static_cast<UINT>(table_.count))
                    || !shade_buffer_.upload(device, context, table_.shade.data(), 4, static_cast<UINT>(table_.shade.size()))
                    || !stops_buffer_.upload(device, context, table_.stop.data(), 4, 256))
                    return false;
                uploaded_radius_ = table_.radius;
            }
            if (!shadow_.ensure(device, w, h, DXGI_FORMAT_R8_UINT, true)) return false;
        }
        context->UpdateSubresource(pipeline.constants.Get(), 0, nullptr, &constants, 0, 0);

        D3D11_VIEWPORT viewport{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        context->RSSetViewports(1, &viewport);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(pipeline.vertex.Get(), nullptr, 0);
        ID3D11Buffer* cb = pipeline.constants.Get();
        context->PSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* none[9]{};
        if (constants.has_shadow) {
            ID3D11RenderTargetView* shadow_target = shadow_.target.Get();
            context->OMSetRenderTargets(1, &shadow_target, nullptr);
            ID3D11ShaderResourceView* inputs[9] = {nullptr, ink_.view.Get(), nullptr, nullptr, nullptr, nullptr,
                taps_buffer_.view.Get(), shade_buffer_.view.Get(), stops_buffer_.view.Get()};
            context->PSSetShaderResources(0, 9, inputs);
            context->PSSetShader(pipeline.shadow.Get(), nullptr, 0);
            context->Draw(3, 0);
            context->PSSetShaderResources(0, 9, none);
        }
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11RenderTargetView> output;
        if (FAILED(device->CreateRenderTargetView(target, &desc, output.GetAddressOf()))) return false;
        ID3D11RenderTargetView* output_view = output.Get();
        context->OMSetRenderTargets(1, &output_view, nullptr);
        ID3D11ShaderResourceView* inputs[9] = {base_.view.Get(), ink_.view.Get(), coverage_view, columns_buffer_.view.Get(),
            settled_buffer_.view.Get(), constants.has_shadow ? shadow_.view.Get() : nullptr, nullptr, nullptr, nullptr};
        context->PSSetShaderResources(0, 9, inputs);
        context->PSSetShader(pipeline.composite.Get(), nullptr, 0);
        context->Draw(3, 0);
        context->PSSetShaderResources(0, 9, none);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        return true;
    }

    bool read_back(ID3D11Texture2D* source, std::vector<DWORD>& frame) {
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device_->device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()))) return false;
        device_->context->CopyResource(staging.Get(), source);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(device_->context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        frame.resize(static_cast<size_t>(width_) * height_);
        for (int y = 0; y < height_; ++y)
            std::memcpy(frame.data() + static_cast<size_t>(y) * width_,
                static_cast<const char*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                static_cast<size_t>(width_) * 4);
        device_->context->Unmap(staging.Get(), 0);
        return true;
    }

    // 倾斜的透视矩阵：面板绕自己的中心转（先绕 x 轴 tilt_x 度、再绕 y 轴 tilt_y 度），相机在面板前 1.5 倍面板宽处。
    // 算的是「合成图上的点 → 屏幕上的点」，交给着色器的是它的逆。
    static void inverse_tilt(const FrameInput& input, float h0[4], float h1[4], float h2[4]) {
        const double cx = input.left + input.panel_width / 2.0, cy = input.top + input.panel_height / 2.0;
        const double D = 1.5 * std::max({input.panel_width, input.panel_height, 1});
        const double a = input.stage.tilt_x * 3.14159265358979 / 180, b = input.stage.tilt_y * 3.14159265358979 / 180;
        const double ca = std::cos(a), sa = std::sin(a), cb = std::cos(b), sb = std::sin(b);
        // R = Ry(b) · Rx(a) 的前两列（面板上的点 z = 0）
        const double r00 = cb, r01 = sb * sa, r10 = 0, r11 = ca, r20 = -sb, r21 = cb * sa;
        // (u, v, 1) → (X, Y, W)，u = sx - cx, v = sy - cy
        const double m[3][3] = {{D * r00 + cx * r20, D * r01 + cx * r21, cx * D},
                                {D * r10 + cy * r20, D * r11 + cy * r21, cy * D},
                                {r20, r21, D}};
        // H = M · T(-cx, -cy)
        double h[3][3];
        for (int i = 0; i < 3; ++i) {
            h[i][0] = m[i][0];
            h[i][1] = m[i][1];
            h[i][2] = m[i][2] - m[i][0] * cx - m[i][1] * cy;
        }
        const double det = h[0][0] * (h[1][1] * h[2][2] - h[1][2] * h[2][1]) - h[0][1] * (h[1][0] * h[2][2] - h[1][2] * h[2][0])
            + h[0][2] * (h[1][0] * h[2][1] - h[1][1] * h[2][0]);
        double inv[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        if (std::abs(det) > 1e-12) {
            inv[0][0] = (h[1][1] * h[2][2] - h[1][2] * h[2][1]) / det;
            inv[0][1] = (h[0][2] * h[2][1] - h[0][1] * h[2][2]) / det;
            inv[0][2] = (h[0][1] * h[1][2] - h[0][2] * h[1][1]) / det;
            inv[1][0] = (h[1][2] * h[2][0] - h[1][0] * h[2][2]) / det;
            inv[1][1] = (h[0][0] * h[2][2] - h[0][2] * h[2][0]) / det;
            inv[1][2] = (h[0][2] * h[1][0] - h[0][0] * h[1][2]) / det;
            inv[2][0] = (h[1][0] * h[2][1] - h[1][1] * h[2][0]) / det;
            inv[2][1] = (h[0][1] * h[2][0] - h[0][0] * h[2][1]) / det;
            inv[2][2] = (h[0][0] * h[1][1] - h[0][1] * h[1][0]) / det;
        }
        // 归一化（第三行第三列为 1），float 精度更稳
        const double n = std::abs(inv[2][2]) > 1e-12 ? inv[2][2] : 1;
        for (int j = 0; j < 3; ++j) {
            h0[j] = static_cast<float>(inv[0][j] / n);
            h1[j] = static_cast<float>(inv[1][j] / n);
            h2[j] = static_cast<float>(inv[2][j] / n);
        }
        h0[3] = h1[3] = h2[3] = 0;
    }

    bool draw_pass(ID3D11PixelShader* shader, Pipeline& pipeline, ID3D11RenderTargetView* output, int w, int h,
        ID3D11ShaderResourceView* first, ID3D11ShaderResourceView* second) {
        ID3D11DeviceContext* context = device_->context.Get();
        context->OMSetRenderTargets(1, &output, nullptr);
        D3D11_VIEWPORT viewport{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        context->RSSetViewports(1, &viewport);
        context->VSSetShader(pipeline.vertex.Get(), nullptr, 0);
        ID3D11Buffer* cb = pipeline.stage_constants.Get();
        context->PSSetConstantBuffers(0, 1, &cb);
        ID3D11SamplerState* sampler = pipeline.sampler.Get();
        context->PSSetSamplers(0, 1, &sampler);
        ID3D11ShaderResourceView* views[2] = {first, second};
        context->PSSetShaderResources(0, 2, views);
        context->PSSetShader(shader, nullptr, 0);
        context->Draw(3, 0);
        ID3D11ShaderResourceView* none[2] = {};
        context->PSSetShaderResources(0, 2, none);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        return true;
    }

    bool run_stage(Pipeline& pipeline, const FrameInput& input, ID3D11Texture2D* final_target) {
        ID3D11Device* device = device_->device.Get();
        ID3D11DeviceContext* context = device_->context.Get();
        StageConstants constants{};
        inverse_tilt(input, constants.h0, constants.h1, constants.h2);
        constants.size[0] = static_cast<float>(width_);
        constants.size[1] = static_cast<float>(height_);
        constants.highlight = static_cast<float>(input.stage.highlight);
        constants.panel[0] = static_cast<float>(input.left);
        constants.panel[1] = static_cast<float>(input.top);
        constants.panel[2] = static_cast<float>(input.left + input.panel_width);
        constants.panel[3] = static_cast<float>(input.top + input.panel_height);
        constants.threshold = 0.55f;
        constants.spread = static_cast<float>(std::clamp(input.stage.spread, 0.5, 4.0));
        ID3D11ShaderResourceView* glow = nullptr;
        if (input.stage.bloom > 0) {
            const int half_w = std::max(1, (width_ + 1) / 2), half_h = std::max(1, (height_ + 1) / 2);
            if (!bloom_a_.ensure(device, half_w, half_h, DXGI_FORMAT_R16G16B16A16_FLOAT, true)
                || !bloom_b_.ensure(device, half_w, half_h, DXGI_FORMAT_R16G16B16A16_FLOAT, true))
                return false;
            // 亮部：texel 是全分辨率的
            constants.texel[0] = 1.0f / width_;
            constants.texel[1] = 1.0f / height_;
            context->UpdateSubresource(pipeline.stage_constants.Get(), 0, nullptr, &constants, 0, 0);
            draw_pass(pipeline.bright.Get(), pipeline, bloom_a_.target.Get(), half_w, half_h, staged_.view.Get(), nullptr);
            // 横、竖各模糊一遍：texel 是半分辨率的
            constants.texel[0] = 1.0f / half_w;
            constants.texel[1] = 1.0f / half_h;
            constants.direction[0] = 1;
            constants.direction[1] = 0;
            context->UpdateSubresource(pipeline.stage_constants.Get(), 0, nullptr, &constants, 0, 0);
            draw_pass(pipeline.blur.Get(), pipeline, bloom_b_.target.Get(), half_w, half_h, bloom_a_.view.Get(), nullptr);
            constants.direction[0] = 0;
            constants.direction[1] = 1;
            context->UpdateSubresource(pipeline.stage_constants.Get(), 0, nullptr, &constants, 0, 0);
            draw_pass(pipeline.blur.Get(), pipeline, bloom_a_.target.Get(), half_w, half_h, bloom_b_.view.Get(), nullptr);
            constants.bloom = static_cast<float>(std::clamp(input.stage.bloom, 0.0, 4.0));
            glow = bloom_a_.view.Get();
        }
        context->UpdateSubresource(pipeline.stage_constants.Get(), 0, nullptr, &constants, 0, 0);
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11RenderTargetView> output;
        if (FAILED(device->CreateRenderTargetView(final_target, &desc, output.GetAddressOf()))) return false;
        return draw_pass(pipeline.stage.Get(), pipeline, output.Get(), width_, height_, staged_.view.Get(), glow);
    }

    bool run_filters(Pipeline& pipeline, const FrameInput& input, ID3D11Texture2D* final_target) {
        ID3D11Device* device = device_->device.Get();
        ID3D11DeviceContext* context = device_->context.Get();
        GpuTexture* from = &post_a_;
        GpuTexture* to = &post_b_;
        const int view_w = std::min(input.panel_width, width_ - input.left);
        const int view_h = std::min(input.panel_height, height_ - input.top);
        for (size_t k = 0; k < input.filters.size(); ++k) {
            const auto& pass = input.filters[k];
            FilterConstants constants{};
            constants.kind = pass.kind == fx::FilterPass::scanlines ? 0 : pass.kind == fx::FilterPass::band ? 1 : 2;
            constants.view_l = input.left;
            constants.view_t = input.top;
            constants.view_w = view_w;
            constants.view_h = view_h;
            constants.unit = static_cast<int>(pass.unit);
            constants.every = static_cast<int>(pass.every);
            constants.keep = static_cast<int>(pass.keep);
            constants.center = static_cast<float>(pass.center);
            constants.reach = static_cast<float>(pass.reach);
            constants.amount = static_cast<float>(pass.amount);
            constants.edge = static_cast<float>(pass.edge);
            constants.tint[0] = pass.tint.r;
            constants.tint[1] = pass.tint.g;
            constants.tint[2] = pass.tint.b;
            constants.band_count = pass.band_count;
            for (int i = 0; i < pass.band_count; ++i) {
                constants.bands[i][0] = static_cast<int>(pass.bands[i].y0);
                constants.bands[i][1] = static_cast<int>(pass.bands[i].y1);
                constants.bands[i][2] = static_cast<int>(pass.bands[i].shift);
                constants.bands[i][3] = pass.bands[i].tint;
            }
            constants.split = static_cast<int>(pass.split);
            for (int i = 0; i < 3; ++i) {
                constants.tints[i][0] = pass.tints[i].r;
                constants.tints[i][1] = pass.tints[i].g;
                constants.tints[i][2] = pass.tints[i].b;
            }
            constants.tint_amount = static_cast<float>(pass.tint_amount);
            context->UpdateSubresource(pipeline.filter_constants.Get(), 0, nullptr, &constants, 0, 0);
            const bool last = k + 1 == input.filters.size();
            ComPtr<ID3D11RenderTargetView> output;
            if (last) {
                D3D11_RENDER_TARGET_VIEW_DESC desc{};
                desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
                if (FAILED(device->CreateRenderTargetView(final_target, &desc, output.GetAddressOf()))) return false;
            } else {
                output = to->target;
            }
            ID3D11RenderTargetView* view = output.Get();
            context->OMSetRenderTargets(1, &view, nullptr);
            D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
            context->RSSetViewports(1, &viewport);
            context->VSSetShader(pipeline.vertex.Get(), nullptr, 0);
            ID3D11Buffer* cb = pipeline.filter_constants.Get();
            context->PSSetConstantBuffers(0, 1, &cb);
            ID3D11ShaderResourceView* source = from->view.Get();
            context->PSSetShaderResources(0, 1, &source);
            context->PSSetShader(pipeline.filter.Get(), nullptr, 0);
            context->Draw(3, 0);
            ID3D11ShaderResourceView* none = nullptr;
            context->PSSetShaderResources(0, 1, &none);
            context->OMSetRenderTargets(0, nullptr, nullptr);
            std::swap(from, to);
        }
        return true;
    }

    // ── R5：mask 覆盖度在显卡上算 ──
    // 所有遮罩的 HLSL 拼成一个像素着色器（结果相乘），按源码缓存；数据（槽位、每列、每行的局部量）放一个大缓冲。
    bool render_mask(Pipeline& pipeline, const fx::MaskFrame& mask, int w, int h) {
        if (mask.passes.empty() || mask.passes.size() > 8) return false;
        ID3D11Device* device = device_->device.Get();
        ID3D11DeviceContext* context = device_->context.Get();
        std::string source = fx::hlsl_prelude();
        source += "cbuffer Mask : register(b0) { uint4 fx_info[8]; uint4 fx_off[8]; uint4 fx_size; float4 fx_scale; };\n"
                  "StructuredBuffer<float> fx_data : register(t0);\n"
                  "float4 vs_main(uint id : SV_VertexID) : SV_Position {\n"
                  "    float2 uv = float2((id << 1) & 2, id & 2);\n"
                  "    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);\n}\n";
        std::string product = "1.0";
        for (size_t i = 0; i < mask.passes.size(); ++i) {
            const auto& pass = mask.passes[i];
            const std::string n = std::to_string(i);
            source += "float mask_pass" + n + "(uint fx_c, uint fx_r, float in_u, float in_x, float in_v, float in_y) {\n"
                "    uint fx_seed = fx_info[" + n + "].x, fx_index = fx_info[" + n + "].y, fx_trigger = fx_info[" + n
                + "].z, fx_kc = fx_info[" + n + "].w;\n"
                "    uint fx_so = fx_off[" + n + "].x, fx_co = fx_off[" + n + "].y, fx_ro = fx_off[" + n + "].z, fx_kr = fx_off["
                + n + "].w;\n" + pass.body + "    return saturate(" + pass.result + ");\n}\n";
            product += " * mask_pass" + n + "(c, r, in_u, in_x, in_v, in_y)";
        }
        source += "float ps_mask(float4 pos : SV_Position) : SV_Target {\n"
                  "    uint c = (uint)pos.x, r = (uint)pos.y;\n"
                  "    float in_u = fx_size.x > 1 ? c / (float)(fx_size.x - 1) : 0.0;\n"
                  "    float in_x = c / fx_scale.x;\n"
                  "    float in_v = r / (float)max(1u, fx_size.y - 1);\n"
                  "    float in_y = r / fx_scale.x;\n"
                  "    return " + product + ";\n}\n";
        ID3D11PixelShader* shader = nullptr;
        const auto found = mask_shaders_.find(source);
        if (found != mask_shaders_.end()) {
            shader = found->second.Get();
        } else {
            ComPtr<ID3D11PixelShader> made;
            const auto code = compile_shader(source.data(), source.size(), "ps_mask", "ps_5_0");
            if (code) device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, made.GetAddressOf());
            if (mask_shaders_.size() > 32) mask_shaders_.clear();
            mask_shaders_[source] = made;   // 编不过也记下（空），不每帧重试
            shader = made.Get();
            if (!made) note("gpu: mask shader failed to compile");
        }
        if (!shader) return false;
        struct MaskConstants {
            std::uint32_t info[8][4], offsets[8][4], size[4];
            float scale[4];
        } constants{};
        mask_data_.clear();
        for (size_t i = 0; i < mask.passes.size(); ++i) {
            const auto& pass = mask.passes[i];
            constants.info[i][0] = pass.seed;
            constants.info[i][1] = pass.index;
            constants.info[i][2] = pass.trigger;
            constants.info[i][3] = pass.kc;
            constants.offsets[i][0] = static_cast<std::uint32_t>(mask_data_.size());
            mask_data_.insert(mask_data_.end(), pass.shared.begin(), pass.shared.end());
            constants.offsets[i][1] = static_cast<std::uint32_t>(mask_data_.size());
            mask_data_.insert(mask_data_.end(), pass.columns.begin(), pass.columns.end());
            constants.offsets[i][2] = static_cast<std::uint32_t>(mask_data_.size());
            mask_data_.insert(mask_data_.end(), pass.lines.begin(), pass.lines.end());
            constants.offsets[i][3] = pass.kr;
        }
        mask_data_.push_back(0);
        constants.size[0] = static_cast<std::uint32_t>(w);
        constants.size[1] = static_cast<std::uint32_t>(h);
        constants.scale[0] = static_cast<float>(mask.px_per_pt > 0 ? mask.px_per_pt : 1.0);
        if (!mask_constants_) {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = sizeof(MaskConstants);
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(device->CreateBuffer(&desc, nullptr, mask_constants_.GetAddressOf()))) return false;
        }
        context->UpdateSubresource(mask_constants_.Get(), 0, nullptr, &constants, 0, 0);
        if (!mask_buffer_.upload(device, context, mask_data_.data(), 4, static_cast<UINT>(mask_data_.size()))
            || !coverage_.ensure(device, w, h, DXGI_FORMAT_R32_FLOAT, true))
            return false;
        D3D11_VIEWPORT viewport{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        context->RSSetViewports(1, &viewport);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(pipeline.vertex.Get(), nullptr, 0);
        ID3D11RenderTargetView* target = coverage_.target.Get();
        context->OMSetRenderTargets(1, &target, nullptr);
        ID3D11Buffer* cb = mask_constants_.Get();
        context->PSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* data = mask_buffer_.view.Get();
        context->PSSetShaderResources(0, 1, &data);
        context->PSSetShader(shader, nullptr, 0);
        context->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        context->PSSetShaderResources(0, 1, &none);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        return true;
    }

    bool read_floats(ID3D11Texture2D* source, int w, int h, std::vector<float>& out) {
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device_->device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()))) return false;
        device_->context->CopyResource(staging.Get(), source);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(device_->context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        out.resize(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            std::memcpy(out.data() + static_cast<size_t>(y) * w,
                static_cast<const char*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(w) * 4);
        device_->context->Unmap(staging.Get(), 0);
        return true;
    }

    // CPU 合成要的输入：mask 交给了显卡时，先在显卡上算好覆盖度再读回来。
    FrameInput cpu_ready(const FrameInput& input) {
        FrameInput copy = input;
        if (!input.filters.empty() && !copy.post) {
            const auto passes = input.filters;
            copy.post = [passes](const fx::PixelView& view) { fx::apply_filters(passes, view); };
        }
        if (!input.mask || !input.mask->gpu) return copy;
        Pipeline* pipeline = pipeline_for(device_);
        std::vector<float> values;
        mask_copy_ = fx::MaskFrame{};
        mask_copy_.edge = input.mask->edge;
        mask_copy_.halo = input.mask->halo;
        if (pipeline && render_mask(*pipeline, *input.mask, input.panel_width, input.panel_height)
            && read_floats(coverage_.texture.Get(), input.panel_width, input.panel_height, values)) {
            mask_copy_.cover = true;
            mask_copy_.coverage.assign(values.begin(), values.end());
        }
        copy.mask = &mask_copy_;
        return copy;
    }

    // 对照测试：显卡算的覆盖度和 CPU 算的（宿主给的 mask_reference）比。
    void compare_mask(const FrameInput& input) {
        const auto* reference = input.mask_reference;
        if (!reference || !reference->cover) return;
        const FrameInput ready = cpu_ready(input);
        if (!ready.mask || ready.mask->coverage.size() != reference->coverage.size()) return;
        double worst = 0, total = 0, level = 0;
        size_t over = 0, partial = 0;
        for (size_t i = 0; i < reference->coverage.size(); ++i) {
            const double d = std::abs(ready.mask->coverage[i] - reference->coverage[i]);
            level += reference->coverage[i];
            partial += reference->coverage[i] > 0.001 && reference->coverage[i] < 0.999;
            worst = std::max(worst, d);
            total += d;
            over += d * 255 > 2;
        }
        char line[160];
        const double count = double(std::max<size_t>(1, reference->coverage.size()));
        std::snprintf(line, sizeof(line), "mask: %zu px (avg %.3f, partial %zu), max %.4f, mean %.6f, over-2/255 %zu",
            reference->coverage.size(), level / count, partial, worst, total / count, over);
        note(line);
    }

    // 两层从显卡读回 CPU 位图（post 滤镜、关闭飞散、对照测试还要用 CPU 合成）。
    bool layers_to_cpu() {
        std::vector<DWORD> pixels;
        if (!compositor_->begin(width_, height_, origin_)) return false;
        if (!read_back(base_.texture.Get(), pixels)) return false;
        std::copy(pixels.begin(), pixels.end(), compositor_->base_pixels());
        if (!read_back(ink_.texture.Get(), pixels)) return false;
        std::copy(pixels.begin(), pixels.end(), compositor_->ink_pixels());
        return true;
    }

    // OPENIME_RENDER_VERIFY：同一帧（同样的两层）再用 CPU 合成一遍，逐通道比，结果记进 OPENIME_RENDER_LOG。
    void compare_with_cpu(const FrameInput& input, const std::vector<DWORD>& frame) {
        if (direct_ && !layers_to_cpu()) return;
        if (input.mask && input.mask->gpu) compare_mask(input);
        const DWORD* cpu = compositor_->compose(cpu_ready(input));
        int worst = 0;
        size_t over = 0, differing = 0;
        for (size_t i = 0; i < frame.size(); ++i) {
            int most = 0;
            for (int shift = 0; shift < 32; shift += 8)
                most = std::max(most, std::abs(static_cast<int>((frame[i] >> shift) & 255)
                    - static_cast<int>((cpu[i] >> shift) & 255)));
            worst = std::max(worst, most);
            differing += most > 0;
            over += most > 2;
        }
        char line[160];
        std::snprintf(line, sizeof(line), "verify: %dx%d max %d, differing %zu, over-2 %zu (filters %zu, gpu mask %d)", width_,
            height_, worst, differing, over, input.filters.size(), input.mask && input.mask->gpu ? 1 : 0);
        note(line);
    }

    bool fail() {
        ++g_failures;
        note("gpu: frame failed");
        return false;
    }

    Device* device_;
    std::unique_ptr<CpuCompositor> compositor_;
    std::unique_ptr<D2dPainter> painter_;
    POINT origin_{};
    bool direct_ = false;
    ComPtr<IDXGISwapChain1> chain_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<IDCompositionEffectGroup> effect_;
    HWND window_ = nullptr;
    int width_ = 0, height_ = 0, chain_w_ = 0, chain_h_ = 0;
    BYTE opacity_ = 255;
    bool shown_once_ = false;
    GpuTexture base_, ink_, coverage_, shadow_;
    GpuBuffer columns_buffer_, settled_buffer_, taps_buffer_, shade_buffer_, stops_buffer_;
    ShadowTable table_;
    int uploaded_radius_ = -1;
    std::vector<GpuColumn> columns_;
    std::vector<float> coverage_values_;
    std::map<std::string, ComPtr<ID3D11PixelShader>> mask_shaders_;
    ComPtr<ID3D11Buffer> mask_constants_;
    GpuBuffer mask_buffer_;
    std::vector<float> mask_data_;
    fx::MaskFrame mask_copy_;
    GpuTexture post_a_, post_b_;
    GpuTexture staged_, bloom_a_, bloom_b_;   // R7：最后一遍的输入、泛光（半分辨率浮点）
};

}  // namespace

bool gpu_given_up() { return g_failures >= kGiveUpAfter; }

std::unique_ptr<Renderer> make_gpu_renderer() {
    if (forced_cpu()) return note("gpu: OPENIME_RENDER=cpu"), nullptr;
    if (remote_session()) return note("gpu: remote session, using cpu"), nullptr;
    if (gpu_given_up()) return note("gpu: device lost too often, using cpu"), nullptr;
    Device* device = shared_device();
    if (!device) return note("gpu: no hardware device, using cpu"), nullptr;
    note("gpu: renderer created");
    // 崩溃日志头部：显卡型号和用户态驱动版本（不含任何输入内容）。
    char described[192] = "gpu";
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(device->dxgi->GetAdapter(adapter.GetAddressOf())) && SUCCEEDED(adapter->GetDesc(&desc))) {
        char name[128]{};
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name) - 1, nullptr, nullptr);
        LARGE_INTEGER driver{};
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)))
            std::snprintf(described, sizeof(described), "gpu: %s, driver %u.%u.%u.%u, vendor %04x", name,
                HIWORD(driver.HighPart), LOWORD(driver.HighPart), HIWORD(driver.LowPart), LOWORD(driver.LowPart), desc.VendorId);
        else
            std::snprintf(described, sizeof(described), "gpu: %s, vendor %04x", name, desc.VendorId);
    }
    crash::note_renderer(described);
    return std::make_unique<GpuRenderer>(device);
}

}  // namespace openime::render
