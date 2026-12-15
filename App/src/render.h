// SPDX-License-Identifier: GPL-3.0-or-later
// 渲染器接口（GPU 渲染器设计 §3）：候选框把一帧要画的东西交给 Renderer，Renderer 负责合成并交给屏幕。
// R1 只有 CpuRenderer（原来 CandidatePopup::present 里的那套，逐像素不变）；R2 起加 GpuRenderer。
// 底板层、光层现在还是用 GDI 画在 Renderer 给的两张位图上；R4 起改成 Canvas 命令。
#pragma once
#include <windows.h>
#include "fx/fx_paint.h"
#include <functional>
#include <memory>
#include <vector>

class StarRenderer;

namespace openime::render {

// 把 [0, count) 切成 parts 段，借系统线程池并行做（调用线程也领一段），全部做完才返回。
int parallel_lanes();
void parallel_for(int count, int parts, const std::function<void(int, int)>& body);
// side 交给线程池，here 在调用线程上做，两件都做完才返回。
void run_beside(const std::function<void()>& side, const std::function<void()>& here);

// 一张 32 位 DIB（预乘 BGRA），GDI 可以往上画，也可以直接改像素。
struct FrameSurface {
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ original{};
    DWORD* pixels{};
    int width{}, height{};
    FrameSurface() = default;
    FrameSurface(const FrameSurface&) = delete;
    FrameSurface& operator=(const FrameSurface&) = delete;
    ~FrameSurface();
    bool ensure(int w, int h);
};

// 画面接口（R4）：候选框的面板绘制（底色、圆角、文字、图片、箭头、效果积木）都经过它。
// CPU 版包着 GDI 的 HDC（候选框里实现，逐像素和原来一样）；GPU 版是 Direct2D + DirectWrite，直接画在显卡纹理上。
// 坐标都是面板坐标（左上角是面板原点），GDI 版靠视口原点、D2D 版靠平移变换。
struct CanvasAssets {
    const std::vector<HBITMAP>* images = nullptr;
    const std::vector<SIZE>* sizes = nullptr;
    StarRenderer* stars = nullptr;
    RECT frame{};
};
class Surface {
public:
    virtual ~Surface() = default;
    virtual HDC gdi() { return nullptr; }               // 只有 GDI 能画的老路径（没装效果时的图层列表）用
    virtual HGDIOBJ select_font(HGDIOBJ font) = 0;      // 返回原来的字体
    virtual void fill(const RECT& rect, COLORREF color) = 0;
    virtual void round_box(const RECT& rect, int diameter, COLORREF color) = 0;
    virtual void text(const wchar_t* text, RECT rect, COLORREF color, UINT flags) = 0;   // DrawTextW 的语义
    virtual long text_width(const std::wstring& text) = 0;
    virtual void image(HBITMAP bitmap, SIZE size, const RECT& dst, BYTE alpha) = 0;   // 预乘 BGRA 位图整张缩放贴上
    virtual void chevron(const POINT* points, int width, COLORREF color) = 0;          // 三点折线，圆头圆角
    virtual bool push_round_clip(const RECT& rect, int diameter) = 0;
    virtual void pop_clip() = 0;
    virtual std::unique_ptr<fx::Canvas> canvas(const CanvasAssets& assets) = 0;      // 效果积木的画布
};

// 候选在面板里的横向范围：合成时这些列上的候选行保留 1 级透明度，鼠标点得到。
struct HitBand { long left, right, top, bottom; };

// 一帧的合成参数（坐标都是像素，面板左上角在帧里的 (left, top)）。
struct FrameInput {
    int left = 0, top = 0;
    bool margins = false;          // 面板四周留了特效边：要画粒子投影
    int shadow_radius = 2;
    int radius = 0;                // 面板圆角半径
    int halo_reach = 1;            // 描边光晕伸出面板多少像素
    int panel_width = 0, panel_height = 0;
    double panel_opacity = 1;
    const fx::MaskFrame* mask = nullptr;   // mask 积木：底板显现与描边光晕；空 = 铺满、无光晕
    // 对照测试（OPENIME_RENDER_VERIFY）：mask 交给显卡算时，同一帧在 CPU 上算的结果，用来比较覆盖度。
    const fx::MaskFrame* mask_reference = nullptr;
    double resize_time = 0, resize_duration = 1;   // 面板变宽的进度（毫秒）
    long resize_from = 0;
    std::vector<HitBand> hits;
    std::function<void(const fx::PixelView&)> post;   // post 层滤镜；空 = 没有
    // GPU 渲染器：post 层滤镜不给 CPU 程序，给每帧求好的参数（着色器照着跑；退回 CPU 时用 fx::apply_filters）。
    std::vector<fx::FilterPass> filters;
    // 3D 模拟（R7，只有 GPU 渲染器用，CPU 渲染器忽略）：合成完以后整张图最后过一遍——
    // 面板绕 x / y 轴倾斜（度，透视变换）、高光扫过面板（0–1 是位置，< 0 不画）、泛光（强度，0 不做）。
    struct Stage {
        double tilt_x = 0, tilt_y = 0;
        double highlight = -1;
        double bloom = 0, spread = 1;
        bool active() const { return tilt_x != 0 || tilt_y != 0 || highlight >= 0 || bloom > 0; }
    } stage;
};

class Renderer {
public:
    virtual ~Renderer() = default;
    // 准备一帧：w × h 像素，两层清好（光层清空），GDI 原点挪到面板左上角。
    virtual bool begin(int w, int h, POINT panel_origin) = 0;
    virtual HDC base_dc() = 0;     // 底板层
    virtual HDC ink_dc() = 0;      // 光层（文字、描边、光点）
    virtual DWORD* ink_pixels() = 0;
    // 合成两层（亮度即透明度的发光墨、投影、光晕、变宽、圆角）、跑 post 滤镜，交给窗口。
    virtual bool present(HWND window, POINT position, const FrameInput& input) = 0;
    // 关闭飞散：只有光层，亮度当透明度。
    virtual bool present_glow(HWND window, POINT position) = 0;
    // 皮肤换了：缓存（投影）按新圆角重建。
    virtual void reset_cache() = 0;
    // 窗口整体透明度（淡入、window 积木）：CPU 版是分层窗口的 SetLayeredWindowAttributes，GPU 版是合成层的不透明度。
    virtual void set_opacity(HWND window, BYTE alpha) = 0;
    // 候选窗该用什么扩展样式建（分层窗口 / DirectComposition 窗口）。
    virtual DWORD window_style() const = 0;
    virtual bool gpu() const { return false; }
    // GPU 渲染器：两层的 D2D 画面（0 底板、1 光层），begin() 之后、present() 之前有效。CPU 渲染器返回空，
    // 调用方用 base_dc() / ink_dc() 包一层 GDI 画面。
    virtual Surface* layer_surface(int) { return nullptr; }
};

// CPU 合成器：只合成、不交给窗口（GPU 渲染器 R2 / R3 过渡期拿它合成，再上传成纹理）。
class CpuCompositor {
public:
    virtual ~CpuCompositor() = default;
    virtual bool begin(int w, int h, POINT panel_origin) = 0;
    virtual HDC base_dc() = 0;
    virtual HDC ink_dc() = 0;
    virtual DWORD* ink_pixels() = 0;
    virtual void reset_cache() = 0;
    // 合成完的整帧（预乘 BGRA，w × h，按行存）。
    virtual const DWORD* compose(const FrameInput& input) = 0;
    virtual const DWORD* compose_glow() = 0;
    virtual DWORD* base_pixels() = 0;   // 合成前：底板层；合成后：整帧
    virtual int width() const = 0;
    virtual int height() const = 0;
};

// OPENIME_DUMP_FRAME=路径：把交给屏幕的那一帧（预乘 BGRA）原样写成 BMP，给对照测试用。
void dump_frame(const DWORD* pixels, int w, int h);

std::unique_ptr<CpuCompositor> make_cpu_compositor();
std::unique_ptr<Renderer> make_cpu_renderer();
// 显卡（D3D11 + DirectComposition）渲染器；建不起来（没有硬件显卡、远程桌面、OPENIME_RENDER=cpu）返回空。
std::unique_ptr<Renderer> make_gpu_renderer();
// 本进程的显卡渲染器是不是已经坏过太多次（设备丢失），该一直用 CPU 了。
bool gpu_given_up();

}  // namespace openime::render
