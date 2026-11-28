# OpenIME Skin

给 OpenIME 拼音编写和管理候选框皮肤。需要 Python 3.10 或以上版本，图形预览需要 Tk。

```python
from openime_skin import Palette, Skin

skin = Skin(
    name="薄荷",
    light=Palette(
        background="#F8FCFA",
        text="#1A2B23",
        selected_background="#D6F2E4",
        selected_text="#075C3F",
    ),
    corner_radius=12,
    candidate_gap=8,
)
skin.export("薄荷.openime-skin")
skin.preview(pinyin="shijian", candidates=["时间", "事件", "实践"])
```

运行 `openime-skin` 打开管理器，可导入、预览、应用和恢复默认皮肤。命令行也支持
`openime-skin apply 薄荷.openime-skin` 和 `openime-skin reset`。应用后下次弹出候选框时生效。

预览采用 Tk，Windows 候选框采用当前系统字体，实际字号和间距可能略有差异。
皮肤文件只包含样式数据，应用皮肤时无需运行作者的 Python 脚本。

## 图片和动画

`Skin(..., image_png=Path("徽标.png").read_bytes(), fade_ms=140)` 把一张透明或不透明的
PNG 嵌入皮肤包，并在候选窗口首次弹出时淡入。图片显示在拼音行右侧。PNG 原图最多
512 × 512 像素及 128 KiB。使用 `fade_ms=0` 关闭动画，最大值为 350 毫秒。
旧版纯色皮肤仍可导入。输入法遵循 Windows 动画与高对比度设置。

## 相对坐标图层

```python
from pathlib import Path
from openime_skin import Layer, Skin

skin = Skin(
    name="轨道",
    image_png=Path("图标.png").read_bytes(),
    fade_ms=160,
    layers=[
        Layer("rect", 0, 0, 1, 0.07, "#4F46E5", 0.65),
        Layer("ellipse", 0.60, -0.42, 0.65, 1.35, "#A5B4FC", 0.30),
        Layer("image", 0.86, 0.10, 0.10, 0.50),
    ],
)
skin.export("轨道.openime-skin")
```

原点是候选框左上角，宽高用候选框宽高的比例表示。负坐标可用来做出框后裁切效果。
图层按列表顺序从底到顶绘制在文字下方。每套皮肤可包含 32 层。多个图片层可重复
使用同一张嵌入 PNG。Windows 预览窗口与实际渲染的图层边缘裁切和透明度可能略不同。

`border_reveal_ms` 设置边框沿轮廓绘制的时长（0–2500 毫秒），`sparkles` 设置动态星光数
（0–64）。两者由原生候选框播放，Tk 预览显示静态皮肤。若希望文字和背景立即显示，
将 `fade_ms` 设为 0。

启用 `orbit=True` 后，原生候选框会在出场动画后持续播放星星环绕和紫色边框粒子。
它需要同时启用 `border_reveal_ms` 和 `sparkles`。候选框关闭时停止，系统关闭动画时不播放。

`mist_motion=True` 可让 PNG 图层以两层不同速度缓慢漂移。配合 `orbit=True`
和全幅 PNG 图层使用。Tk 预览显示静态画面，纹理动画由 OpenIME 的候选框播放。
