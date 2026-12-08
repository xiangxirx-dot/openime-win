// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu_stars.h"

#include <dxgi1_6.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {
// 连续失败这么多次就不再试，整个进程留在软件路径（比如远程桌面、驱动坏了）。
constexpr int give_up_after = 3;

HMODULE load_system(const wchar_t* name) {
    return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}
}

GpuStars::~GpuStars() {
    drop();
    if (d3d11_) FreeLibrary(d3d11_);
    if (dxgi_) FreeLibrary(dxgi_);
}

bool GpuStars::enabled() {
    static const bool on = [] {
        char value[8]{};
        return GetEnvironmentVariableA("OPENIME_GPU", value, sizeof(value)) && value[0] == '1';
    }();
    return on;
}

bool GpuStars::warm_up() {
    return context_ || (failures_ < give_up_after && create());
}

void GpuStars::drop() {
    brushes_.reset();
    theme_ = ~0u;
    scratch_.Reset();
    sum_.Reset();
    readback_.Reset();
    width_ = height_ = 0;
    context_.Reset();
    device2d_.Reset();
    immediate_.Reset();
    factory_.Reset();
    device_.Reset();
}

bool GpuStars::create() {
    drop();
    if (!d3d11_) d3d11_ = load_system(L"d3d11.dll");
    if (!dxgi_) dxgi_ = load_system(L"dxgi.dll");
    if (!d3d11_) return false;
    using CreateDevice = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*,
        UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
    const auto create_device = reinterpret_cast<CreateDevice>(
        reinterpret_cast<void*>(GetProcAddress(d3d11_, "D3D11CreateDevice")));
    const auto create_factory = dxgi_ ? reinterpret_cast<CreateFactory>(
        reinterpret_cast<void*>(GetProcAddress(dxgi_, "CreateDXGIFactory1"))) : nullptr;
    if (!create_device) return false;

    // 挑省电的显卡：双显卡笔记本上就是核显。Windows 10 1803 以前没有这个接口，退回默认显卡。
    ComPtr<IDXGIAdapter1> adapter;
    if (create_factory) {
        ComPtr<IDXGIFactory6> factory;
        if (SUCCEEDED(create_factory(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(factory.GetAddressOf()))))
            factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
                __uuidof(IDXGIAdapter1), reinterpret_cast<void**>(adapter.GetAddressOf()));
    }
    if (adapter) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            // 软件模拟的「显卡」（Microsoft Basic Render Driver）不比我们自己的软件路径快，不用。
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) return false;
            wcsncpy_s(adapter_name_, desc.Description, _TRUNCATE);
        }
    }
    const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};
    HRESULT hr = create_device(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
        device_.GetAddressOf(), nullptr, nullptr);
    if (hr == E_INVALIDARG)   // Windows 7 的 11.0 运行时不认 11_1
        hr = create_device(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels + 1, ARRAYSIZE(levels) - 1, D3D11_SDK_VERSION,
            device_.GetAddressOf(), nullptr, nullptr);
    if (FAILED(hr)) return false;
    ComPtr<IDXGIDevice> dxgi_device;
    D2D1_FACTORY_OPTIONS options{};
    if (FAILED(device_.As(&dxgi_device))
        || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
               reinterpret_cast<void**>(factory_.GetAddressOf())))
        || FAILED(factory_->CreateDevice(dxgi_device.Get(), device2d_.GetAddressOf()))
        || FAILED(device2d_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context_.GetAddressOf()))) {
        drop();
        return false;
    }
    device_->GetImmediateContext(immediate_.GetAddressOf());
    context_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    context_->SetDpi(96, 96);
    return true;
}

bool GpuStars::size(int width, int height) {
    if (scratch_ && width == width_ && height == height_) return true;
    scratch_.Reset();
    sum_.Reset();
    readback_.Reset();
    // 和软件路径一样不要 alpha：星光是加在光层上的纯色光，光层的 alpha 由合成时的亮度决定。
    const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE);
    const auto target = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, 96, 96);
    const auto cpu = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format, 96, 96);
    const D2D1_SIZE_U extent{static_cast<UINT32>(width), static_cast<UINT32>(height)};
    if (FAILED(context_->CreateBitmap(extent, nullptr, 0, target, scratch_.GetAddressOf()))
        || FAILED(context_->CreateBitmap(extent, nullptr, 0, target, sum_.GetAddressOf()))
        || FAILED(context_->CreateBitmap(extent, nullptr, 0, cpu, readback_.GetAddressOf()))) {
        scratch_.Reset();
        sum_.Reset();
        readback_.Reset();
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

void GpuStars::fail() {
    ++failures_;
    broken_ = true;
    drop();   // 设备丢失（驱动更新、显卡重置）后下一帧重建
}

bool GpuStars::begin(int width, int height, const StarRenderer& theme) {
    touched_ = {};
    drawing_ = cleared_ = broken_ = false;
    if (width <= 0 || height <= 0 || failures_ >= give_up_after) return false;
    if (!context_ && !create()) {
        fail();
        return false;
    }
    if (theme_ != theme.theme_version() || !brushes_.ready()) {
        brushes_.reset();
        if (!theme.make_brushes(context_.Get(), brushes_)) {
            fail();
            return false;
        }
        theme_ = theme.theme_version();
    }
    if (!size(width, height)) {
        fail();
        return false;
    }
    drawing_ = true;
    return true;
}

void GpuStars::add(const StarRenderer::Batch& batch) {
    if (!drawing_ || broken_) return;
    const RECT area = StarRenderer::reach(batch.lights, batch.origin, width_, height_);
    if (IsRectEmpty(&area)) return;
    const auto box = D2D1::RectF(static_cast<float>(area.left), static_cast<float>(area.top),
        static_cast<float>(area.right), static_cast<float>(area.bottom));
    if (!cleared_) {
        context_->SetTarget(sum_.Get());
        context_->BeginDraw();
        context_->Clear(D2D1::ColorF(D2D1::ColorF::Black));
        if (FAILED(context_->EndDraw())) return fail();
        cleared_ = true;
    }
    // 这一批单独画在黑底上（软件路径每次 draw 也是先清黑再画），只动它覆盖的那块。
    context_->SetTarget(scratch_.Get());
    context_->BeginDraw();
    context_->SetTransform(D2D1::Matrix3x2F::Identity());
    context_->PushAxisAlignedClip(box, D2D1_ANTIALIAS_MODE_ALIASED);
    context_->Clear(D2D1::ColorF(D2D1::ColorF::Black));
    context_->SetTransform(D2D1::Matrix3x2F::Translation(
        static_cast<float>(batch.origin.x), static_cast<float>(batch.origin.y)));
    context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    StarRenderer::render(context_.Get(), brushes_, batch.frame, batch.origin, batch.lights);
    context_->SetTransform(D2D1::Matrix3x2F::Identity());
    context_->PopAxisAlignedClip();
    if (FAILED(context_->EndDraw())) return fail();
    // 再饱和相加进总和：和软件路径把每批光逐通道加到光层上（封顶 255）是同一个算法。
    context_->SetTarget(sum_.Get());
    context_->BeginDraw();
    context_->DrawImage(scratch_.Get(), D2D1::Point2F(box.left, box.top), box,
        D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_PLUS);
    if (FAILED(context_->EndDraw())) return fail();
    context_->SetTarget(nullptr);
    // D3D11 会把命令攒在驱动里，不刷就要等到 finish() 读回时才开始画——那就和 CPU 画文字重叠不起来了。
    immediate_->Flush();
    if (IsRectEmpty(&touched_)) touched_ = area;
    else UnionRect(&touched_, &touched_, &area);
}

bool GpuStars::finish(std::vector<DWORD>& light, RECT& touched) {
    touched = {};
    const bool drawing = std::exchange(drawing_, false);
    if (!drawing || broken_) return false;
    if (IsRectEmpty(&touched_)) {
        failures_ = 0;
        return true;
    }
    const D2D1_POINT_2U at{static_cast<UINT32>(touched_.left), static_cast<UINT32>(touched_.top)};
    const D2D1_RECT_U from{static_cast<UINT32>(touched_.left), static_cast<UINT32>(touched_.top),
        static_cast<UINT32>(touched_.right), static_cast<UINT32>(touched_.bottom)};
    D2D1_MAPPED_RECT mapped{};
    // Map 会等显卡把这一帧画完；画光层的文字时显卡已经在画，等的通常只是个尾巴。
    if (FAILED(readback_->CopyFromBitmap(&at, sum_.Get(), &from))
        || FAILED(readback_->Map(D2D1_MAP_OPTIONS_READ, &mapped))) {
        fail();
        return false;
    }
    light.resize(static_cast<size_t>(width_) * height_);
    for (LONG y = touched_.top; y < touched_.bottom; ++y) {
        const auto* row = reinterpret_cast<const DWORD*>(mapped.bits + static_cast<size_t>(y) * mapped.pitch);
        DWORD* out = light.data() + static_cast<size_t>(y) * width_;
        for (LONG x = touched_.left; x < touched_.right; ++x) out[x] = row[x] & 0xFFFFFF;
    }
    readback_->Unmap();
    touched = touched_;
    failures_ = 0;
    return true;
}
