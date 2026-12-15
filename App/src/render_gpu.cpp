// SPDX-License-Identifier: GPL-3.0-or-later
// GPU 渲染器（GPU 渲染器设计 §4、§8）：D3D11 设备 + DirectComposition 交换链交给屏幕，不再用分层窗口。
// R2：两层仍由 CPU 画、CPU 合成，整帧上传成交换链的后台缓冲；R3 起合成挪到着色器里。
// 系统 DLL 全部按需加载（和 gpu_stars 一样）：输入法装进每个宿主进程，不给它们多挂硬依赖。
#include "render.h"
#include "render_d2d.h"
#include <d3d11.h>
#include <d3dcommon.h>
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

ComPtr<ID3DBlob> compile_shader(const char* source, size_t length, const char* entry, const char* target) {
    const CompileFn compile = shader_compiler();
    if (!compile) return nullptr;
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(compile(source, length, "openime", nullptr, nullptr, entry, target, 0, 0, code.GetAddressOf(),
            errors.GetAddressOf()))) {
        if (errors) note(static_cast<const char*>(errors->GetBufferPointer()));
        return nullptr;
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
struct Pipeline {
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> shadow, composite;
    ComPtr<ID3D11Buffer> constants;
    bool ready = false, failed = false;
    bool build(ID3D11Device* device) {
        if (ready || failed) return ready;
        failed = true;
        const size_t length = sizeof(kCompositeHlsl) - 1;
        auto vs = compile_shader(kCompositeHlsl, length, "vs_main", "vs_5_0");
        auto ps_shadow = compile_shader(kCompositeHlsl, length, "ps_shadow", "ps_5_0");
        auto ps_composite = compile_shader(kCompositeHlsl, length, "ps_composite", "ps_5_0");
        if (!vs || !ps_shadow || !ps_composite) return false;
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
        // post 层滤镜还是 CPU 上的程序（R5 翻译成着色器）：有它时整帧在 CPU 上合成，再上传。
        Pipeline* pipeline = input.post ? nullptr : pipeline_for(device_);
        if (!pipeline) {
            if (direct_ && !layers_to_cpu()) return fail();
            return show(window, position, compositor_->compose(input));
        }
        if (!size_chain(width_, height_) || !bind(window)) return fail();
        ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(chain_->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf())))) return fail();
        if (!compose_on_gpu(*pipeline, input, buffer.Get(), !direct_)) return fail();
        const bool dump = env_set("OPENIME_DUMP_FRAME"), verify = env_set("OPENIME_RENDER_VERIFY");
        if (dump || verify) {
            std::vector<DWORD> frame;
            if (read_back(buffer.Get(), frame)) {
                if (verify) compare_with_cpu(input, frame);
                if (dump) dump_frame(frame.data(), width_, height_);
            }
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
        if (!background_ready && panel_width > 0 && panel_height > 0) {
            if (!coverage_.ensure(device, panel_width, panel_height, DXGI_FORMAT_R32_FLOAT, false)) return false;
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
        const DWORD* cpu = compositor_->compose(input);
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
        std::snprintf(line, sizeof(line), "verify: %dx%d max %d, differing %zu, over-2 %zu", width_, height_, worst,
            differing, over);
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
    return std::make_unique<GpuRenderer>(device);
}

}  // namespace openime::render
