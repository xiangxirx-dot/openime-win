// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "candidate_popup.h"
#include <d2d1_1.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <vector>

// 显卡画星光：Direct3D 11 设备上的 Direct2D。
//
// 软件路径每次 draw() 都要在 CPU 上光栅化一遍渐变圆、再逐像素加回光层，一帧要 3~5 ms，
// 而且只能在 UI 线程上做。显卡路径：画光层时 StarRenderer 每遇到一批星光就交给这里
// （add），显卡在后台画，CPU 接着画文字和描边；光层画完再 finish() 取回结果。
// 每批先画在干净的黑底上，再饱和相加进总和——和软件路径逐批加光的算法一样；
// 只读回星光覆盖的那块，交给原来的 CPU 合成接着做。
//
// 设备挑省电的那块显卡（笔记本上是核显），不为一个输入框唤醒独显。
// d3d11.dll / dxgi.dll 运行时才加载：输入法装进每个进程，没用到显卡的进程不该多载两个 DLL。
// 建不起设备、设备丢失、显存不够，render() 都返回 false，调用方回到软件路径重画这一帧。
class GpuStars {
public:
    ~GpuStars();
    // 原型阶段只在环境变量 OPENIME_GPU=1 时启用，默认不改变任何行为。
    static bool enabled();
    // 提前建好设备（输入法刚激活的空闲时刻），第一次弹出时不用再等。
    bool warm_up();
    // 一帧开始：备好设备、画布和画笔。返回 false 表示这一帧走软件路径。
    bool begin(int width, int height, const StarRenderer& theme);
    // 交一批星光给显卡（不等它画完）。
    void add(const StarRenderer::Batch& batch);
    // 取回这一帧的星光：light 是 width*height 的 0x00RRGGBB，只有 touched 范围内有效。
    // 返回 false 表示这一帧显卡没画成，调用方要按记下的批次走软件路径补画。
    bool finish(std::vector<DWORD>& light, RECT& touched);
    // 调试用：设备建在哪块显卡上。
    const wchar_t* adapter_name() const { return adapter_name_; }

private:
    bool create();
    void drop();
    void fail();
    bool size(int width, int height);
    HMODULE d3d11_{}, dxgi_{};
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
    Microsoft::WRL::ComPtr<ID2D1Device> device2d_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> scratch_, sum_, readback_;
    int width_{}, height_{};
    RECT touched_{};
    bool drawing_{}, cleared_{}, broken_{};
    StarRenderer::Brushes brushes_;
    unsigned theme_ = ~0u;
    int failures_{};
    wchar_t adapter_name_[128]{};
};
