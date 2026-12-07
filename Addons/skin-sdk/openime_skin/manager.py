# SPDX-License-Identifier: MIT
"""Preview and manage skins from the command line or a small Windows window."""

import argparse
import base64
import math
import tkinter as tk
from tkinter import filedialog, font, messagebox, ttk

from . import Skin, active_path, restore_default


def _rounded(canvas, x1, y1, x2, y2, radius, **style):
    radius = min(radius, (x2 - x1) / 2, (y2 - y1) / 2)
    if radius <= 0:
        canvas.create_rectangle(x1, y1, x2, y2, **style)
        return
    canvas.create_polygon(x1 + radius, y1, x2 - radius, y1, x2, y1, x2, y1 + radius,
                          x2, y2 - radius, x2, y2, x2 - radius, y2, x1 + radius, y2,
                          x1, y2, x1, y2 - radius, x1, y1 + radius, x1, y1,
                          smooth=True, **style)


def _blend(fill, background, opacity):
    channels = [round(int(fill[i:i + 2], 16) * opacity
                      + int(background[i:i + 2], 16) * (1 - opacity)) for i in (1, 3, 5)]
    return "#" + "".join(f"{channel:02x}" for channel in channels)


def _layers(canvas, skin, palette, width, height):
    canvas.layer_images = []
    source = None
    for layer in skin.layers:
        if not layer.opacity:
            continue
        x, y = round(layer.x * width), round(layer.y * height)
        w, h = max(1, round(layer.width * width)), max(1, round(layer.height * height))
        if layer.kind == "image":
            try:
                if source is None:
                    source = tk.PhotoImage(master=canvas, data=base64.b64encode(skin.image_png), format="png")
                xzoom, yzoom = max(1, round(8 * w / source.width())), max(1, round(8 * h / source.height()))
                image = tk.PhotoImage(master=canvas)
                canvas.tk.call(str(image), "copy", str(source), "-zoom", xzoom, yzoom, "-subsample", 8, 8)
                canvas.layer_images.append(image)
                canvas.create_image(x, y, image=image, anchor="nw")
            except tk.TclError:
                pass
        else:
            draw = canvas.create_rectangle if layer.kind == "rect" else canvas.create_oval
            draw(x, y, x + w, y + h, fill=_blend(layer.fill, palette.background, layer.opacity), outline="")

def _draw(canvas, skin, pinyin, candidates, dark):
    palette = skin.dark if dark else skin.light
    face = font.nametofont("TkDefaultFont")
    dpi = canvas.winfo_fpixels("1i") / 96
    pad = round(skin.padding * dpi)
    gap = round(skin.candidate_gap * dpi)
    badge = round(19 * dpi)
    inset = round(6 * dpi)
    line = face.metrics("linespace")
    maximum = min(round(skin.max_width * dpi), canvas.winfo_screenwidth() - 36)
    y = pad + line + 2 * gap
    height = y + max(line, badge) + 2 * inset + pad
    canvas.configure(width=maximum, height=height)
    canvas.delete("all")
    _rounded(canvas, 1, 1, maximum - 1, height - 1, round(skin.corner_radius * dpi),
             fill=palette.background, outline=palette.border)
    _layers(canvas, skin, palette, maximum, height)
    canvas.skin_image = None
    if skin.image_png and not skin.layers:
        try:
            image = tk.PhotoImage(master=canvas, data=base64.b64encode(skin.image_png), format="png")
            step = max(1, math.ceil(max(image.width(), image.height()) / min(line, round(24 * dpi))))
            canvas.skin_image = image.subsample(step, step)
            canvas.create_image(maximum - pad, pad + line / 2, image=canvas.skin_image, anchor="e")
        except tk.TclError:
            pass
    canvas.create_text(pad, pad, text=pinyin, fill=palette.muted_text, anchor="nw", font=face,
                       width=max(1, maximum - 2 * pad - (round(32 * dpi) if canvas.skin_image else 0)))
    canvas.create_line(pad, y - gap, maximum - pad, y - gap, fill=palette.border)
    x = pad
    for index, original in enumerate(candidates, 1):
        word = original
        max_text = maximum - 2 * pad - badge - 3 * inset - 2
        if face.measure(word) > max_text:
            while word and face.measure(word + "…") > max_text:
                word = word[:-1]
            word += "…"
        width = face.measure(word) + badge + 3 * inset + 2
        if index > 9 or x + width > maximum - pad:
            break
        bottom = y + max(line, badge) + 2 * inset
        middle = (y + bottom) / 2
        if index == 1:
            _rounded(canvas, x, y, x + width, bottom, inset,
                     fill=palette.selected_background, outline="")
        else:
            _rounded(canvas, x + inset, middle - badge / 2, x + inset + badge,
                     middle + badge / 2, 4 * dpi, fill=palette.badge_background, outline="")
        canvas.create_text(x + inset + badge / 2, middle, text=str(index), font=face,
                           fill=palette.selected_text if index == 1 else palette.badge_text)
        canvas.create_text(x + 2 * inset + badge, middle, text=word, font=face, anchor="w",
                           fill=palette.selected_text if index == 1 else palette.text)
        x += width + gap


def preview(skin, pinyin, candidates, *, dark=False):
    root = tk.Tk()
    root.title(f"{skin.name} · OpenIME")
    canvas = tk.Canvas(root, highlightthickness=0)
    canvas.pack(padx=12, pady=12)
    _draw(canvas, skin, pinyin, tuple(candidates), dark)
    if skin.fade_ms:
        frames = max(1, math.ceil(skin.fade_ms / 15))
        def fade(frame):
            root.attributes("-alpha", 0.38 + 0.62 * frame / frames)
            if frame < frames:
                root.after(15, fade, frame + 1)
        fade(0)
    root.mainloop()


def manage():
    root = tk.Tk()
    root.title("OpenIME 皮肤管理")
    selected = Skin("默认")
    try:
        path = active_path()
        if path.exists():
            selected = Skin.load(path)
    except (OSError, ValueError):
        pass

    controls = ttk.Frame(root, padding=12)
    controls.pack(fill="x")
    dark = tk.BooleanVar()
    label = tk.StringVar()
    status = tk.StringVar()
    canvas = tk.Canvas(root, highlightthickness=0)
    canvas.pack(padx=12, pady=(0, 8))

    def redraw():
        label.set(selected.name)
        _draw(canvas, selected, "shijian", ["时间", "事件", "实践", "世间", "实际"], dark.get())

    def load():
        nonlocal selected
        path = filedialog.askopenfilename(filetypes=[("OpenIME 皮肤", "*.openime-skin")])
        if path:
            try:
                selected = Skin.load(path)
            except (OSError, ValueError) as exc:
                messagebox.showerror("无法导入皮肤", str(exc), parent=root)
                return
            status.set("已导入预览")
            redraw()

    def change(reset=False):
        nonlocal selected
        try:
            if reset:
                restore_default()
                selected = Skin("默认")
                redraw()
            else:
                selected.apply()
        except OSError as exc:
            messagebox.showerror("无法应用皮肤", str(exc), parent=root)
            return
        status.set("下次弹出候选框时生效")

    ttk.Label(controls, textvariable=label).pack(side="left", padx=(0, 12))
    for text, action in (("导入", load), ("应用", change), ("恢复默认", lambda: change(True))):
        ttk.Button(controls, text=text, command=action).pack(side="left", padx=(0, 6))
    ttk.Checkbutton(controls, text="深色预览", variable=dark, command=redraw).pack(side="right")
    ttk.Label(root, textvariable=status, padding=(12, 0, 12, 8)).pack(anchor="w")
    redraw()
    root.mainloop()


def main():
    parser = argparse.ArgumentParser(prog="openime-skin")
    commands = parser.add_subparsers(dest="command")
    for name in ("apply", "preview"):
        commands.add_parser(name).add_argument("file")
    commands.add_parser("reset")
    options = parser.parse_args()
    try:
        if options.command == "apply":
            print(Skin.load(options.file).apply())
        elif options.command == "preview":
            Skin.load(options.file).preview()
        elif options.command == "reset":
            restore_default()
        else:
            manage()
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()


