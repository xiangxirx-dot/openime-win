// SPDX-License-Identifier: GPL-3.0-or-later
// GPU 渲染器（GPU 渲染器设计 §4、§8）：D3D11 设备 + DirectComposition 交换链交给屏幕，不再用分层窗口。
// R2：两层仍由 CPU 画、CPU 合成，整帧上传成交换链的后台缓冲；R3 起合成挪到着色器里。
// 系统 DLL 全部按需加载（和 gpu_stars 一样）：输入法装进每个宿主进程，不给它们多挂硬依赖。
#include "render.h"
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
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

class GpuRenderer final : public Renderer {
public:
    explicit GpuRenderer(Device* device) : device_(device), compositor_(make_cpu_compositor()) {}

    bool begin(int w, int h, POINT origin) override {
        width_ = w;
        height_ = h;
        return compositor_->begin(w, h, origin);
    }
    HDC base_dc() override { return compositor_->base_dc(); }
    HDC ink_dc() override { return compositor_->ink_dc(); }
    DWORD* ink_pixels() override { return compositor_->ink_pixels(); }
    void reset_cache() override { compositor_->reset_cache(); }
    bool gpu() const override { return true; }
    DWORD window_style() const override {
        // 不是分层窗口：画面由 DirectComposition 给，窗口自己没有重定向位图。鼠标靠 WM_NCHITTEST（面板外回 HTTRANSPARENT）。
        return WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP;
    }

    bool present(HWND window, POINT position, const FrameInput& input) override {
        return show(window, position, compositor_->compose(input));
    }
    bool present_glow(HWND window, POINT position) override { return show(window, position, compositor_->compose_glow()); }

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

    bool fail() {
        ++g_failures;
        note("gpu: frame failed");
        return false;
    }

    Device* device_;
    std::unique_ptr<CpuCompositor> compositor_;
    ComPtr<IDXGISwapChain1> chain_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<IDCompositionEffectGroup> effect_;
    HWND window_ = nullptr;
    int width_ = 0, height_ = 0, chain_w_ = 0, chain_h_ = 0;
    BYTE opacity_ = 255;
    bool shown_once_ = false;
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
