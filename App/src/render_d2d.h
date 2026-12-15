// SPDX-License-Identifier: GPL-3.0-or-later
// GPU 渲染器的绘制部分（GPU 渲染器设计 §6、R4）：Direct2D 1.1 + DirectWrite 直接画在两张显卡纹理上。
// 只给 render_gpu.cpp 用。
#pragma once
#include "render.h"
#include <d3d11.h>
#include <memory>

namespace openime::render {

class D2dPainter {
public:
    virtual ~D2dPainter() = default;
    // 开始一帧：两层清空，平移到面板原点。base、ink 必须是可渲染的 B8G8R8A8 纹理。
    virtual bool begin(ID3D11Texture2D* base, ID3D11Texture2D* ink, POINT origin) = 0;
    // 交账（EndDraw）；false = 设备丢失或出错。
    virtual bool end() = 0;
    virtual Surface* surface(int layer) = 0;
    // 皮肤换了：贴图缓存作废。
    virtual void reset_cache() = 0;
};

// 建不起来（缺 D2D 1.1 / DirectWrite）返回空。
std::unique_ptr<D2dPainter> make_d2d_painter(IDXGIDevice* device);

}  // namespace openime::render
