# SPDX-License-Identifier: MIT
"""Python skin authoring for OpenIME Pinyin."""

from dataclasses import asdict, dataclass, field
import base64
import binascii
import json
import os
from pathlib import Path
import re
import tempfile
import struct

__all__ = ["Layer", "Palette", "Skin", "active_path", "restore_default"]

_OPTIONAL_COLORS = ("hover_background", "hover_text")
_LIMITS = {"corner_radius": (0, 28), "padding": (8, 24), "candidate_gap": (3, 16), "max_width": (280, 960)}


@dataclass(frozen=True)
class Palette:
    background: str = "#FFFFFF"
    border: str = "#D8E0EB"
    text: str = "#1B2838"
    muted_text: str = "#4F6479"
    selected_text: str = "#135197"
    selected_background: str = "#E4F0FF"
    badge_background: str = "#F0F4F9"
    badge_text: str = "#475F78"
    # 鼠标悬停的候选（比选中弱一档）。留空 = 交给输入法按底色和选中色自动推。
    hover_background: str = ""
    hover_text: str = ""

    def __post_init__(self):
        for key, value in asdict(self).items():
            if key in _OPTIONAL_COLORS and value == "":
                continue
            if not isinstance(value, str) or not re.fullmatch(r"#[0-9a-fA-F]{6}", value):
                raise ValueError(f"{key}: expected #RRGGBB")


@dataclass(frozen=True)
class Layer:
    kind: str
    x: float
    y: float
    width: float
    height: float
    fill: str = "#FFFFFF"
    opacity: float = 1.0

    def __post_init__(self):
        if self.kind not in ("rect", "ellipse", "image"):
            raise ValueError("kind: expected rect, ellipse or image")
        for key, low, high in (("x", -1, 2), ("y", -1, 2), ("width", 0.0001, 2),
                               ("height", 0.0001, 2), ("opacity", 0, 1)):
            value = getattr(self, key)
            if type(value) not in (int, float) or not low <= value <= high:
                raise ValueError(f"{key}: expected a number from {low} to {high}")
        if not isinstance(self.fill, str) or not re.fullmatch(r"#[0-9a-fA-F]{6}", self.fill):
            raise ValueError("fill: expected #RRGGBB")

    def _encode(self):
        geometry = [round(value * 10000) for value in (self.x, self.y, self.width, self.height)]
        return ",".join(map(str, (self.kind, *geometry, round(self.opacity * 255), self.fill)))

    @classmethod
    def _decode(cls, value):
        try:
            kind, x, y, width, height, opacity, fill = value.split(",")
            return cls(kind, *(int(v) / 10000 for v in (x, y, width, height)), fill, int(opacity) / 255)
        except (AttributeError, ValueError) as exc:
            raise ValueError("Invalid layer") from exc

def _dark():
    return Palette("#1C222D", "#465568", "#E7EEF8", "#A0B2C8",
                   "#C0DDFF", "#2A4467", "#2F3A4B", "#CCDBEE")


def active_path():
    if os.name != "nt" or not os.environ.get("LOCALAPPDATA"):
        raise OSError("Applying skins requires Windows and LOCALAPPDATA")
    return Path(os.environ["LOCALAPPDATA"]) / "OpenIME" / "active.openime-skin"


def restore_default():
    active_path().unlink(missing_ok=True)


def _unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate field: {key}")
        result[key] = value
    return result


@dataclass(frozen=True)
class Skin:
    name: str
    light: Palette = field(default_factory=Palette)
    dark: Palette = field(default_factory=_dark)
    corner_radius: int = 12
    padding: int = 12
    candidate_gap: int = 6
    max_width: int = 640
    fade_ms: int = 0
    border_reveal_ms: int = 0
    sparkles: int = 0
    orbit: bool = False
    mist_motion: bool = False
    image_png: bytes = b""
    layers: tuple[Layer, ...] = ()

    def __post_init__(self):
        if not isinstance(self.name, str) or not self.name.strip() or len(self.name) > 80:
            raise ValueError("name: expected 1–80 characters")
        for key, (minimum, maximum) in _LIMITS.items():
            value = getattr(self, key)
            if type(value) is not int or not minimum <= value <= maximum:
                raise ValueError(f"{key}: expected an integer from {minimum} to {maximum}")
        if not isinstance(self.light, Palette) or not isinstance(self.dark, Palette):
            raise ValueError("light and dark must be Palette instances")

        if type(self.fade_ms) is not int or not 0 <= self.fade_ms <= 350:
            raise ValueError("fade_ms: expected 0–350 milliseconds")
        for key, cap in (("border_reveal_ms", 2500), ("sparkles", 64)):
            value = getattr(self, key)
            if type(value) is not int or not 0 <= value <= cap:
                raise ValueError(f"{key}: expected an integer from 0 to {cap}")
        if type(self.orbit) is not bool:
            raise ValueError("orbit: expected a boolean")
        if self.orbit and not (self.border_reveal_ms and self.sparkles):
            raise ValueError("orbit requires border_reveal_ms and sparkles")
        if type(self.mist_motion) is not bool or (self.mist_motion and not (self.orbit and self.image_png)):
            raise ValueError("mist_motion requires orbit and image_png")
        if not isinstance(self.image_png, bytes):
            raise ValueError("image_png: expected PNG bytes")
        if self.image_png:
            png = self.image_png
            valid_header = png.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR")
            if not 33 <= len(png) <= 131072 or not valid_header:
                raise ValueError("image_png: expected a PNG no larger than 128 KiB")
            width, height = struct.unpack_from(">II", png, 16)
            if not 1 <= width <= 512 or not 1 <= height <= 512:
                raise ValueError("image_png: dimensions must be at most 512 × 512")

        if not isinstance(self.layers, (tuple, list)) or len(self.layers) > 32:
            raise ValueError("layers: expected up to 32 layers")
        if any(not isinstance(layer, Layer) for layer in self.layers):
            raise ValueError("layers: expected Layer instances")
        if not self.image_png and any(layer.kind == "image" for layer in self.layers):
            raise ValueError("An image layer requires image_png")
        object.__setattr__(self, "layers", tuple(self.layers))

    def export(self, path):
        path = Path(path)
        data = {"version": 3, "name": self.name, "fade_ms": self.fade_ms,
                "layer_count": len(self.layers), "border_reveal_ms": self.border_reveal_ms,
                "sparkles": self.sparkles,
                "image_png": base64.b64encode(self.image_png).decode("ascii")}
        if self.orbit:
            data["orbit"] = 1
        if self.mist_motion:
            data["mist_motion"] = 1
        data.update({key: getattr(self, key) for key in _LIMITS})
        data.update({f"layer_{index}": layer._encode() for index, layer in enumerate(self.layers)})
        for mode in ("light", "dark"):
            data.update({f"{mode}_{key}": value for key, value in asdict(getattr(self, mode)).items()
                         if value or key not in _OPTIONAL_COLORS})
        payload = json.dumps(data, ensure_ascii=True, indent=2).encode("ascii") + b"\n"
        if len(payload) > 184000:
            raise ValueError("Skin file exceeds 184000 bytes")
        path.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temporary:
            temp_path = Path(temporary.name)
            try:
                temporary.write(payload)
            except BaseException:
                temporary.close()
                temp_path.unlink(missing_ok=True)
                raise
        try:
            os.replace(temp_path, path)
        finally:
            temp_path.unlink(missing_ok=True)
        return path

    @classmethod
    def load(cls, path):
        with Path(path).open("rb") as source:
            raw = source.read(184001)
        if len(raw) > 184000:
            raise ValueError("Skin file exceeds 184000 bytes")
        data = json.loads(raw.decode("utf-8"), object_pairs_hook=_unique)
        if not isinstance(data, dict) or type(data.get("version")) is not int or data.get("version") not in (1, 2, 3):
            raise ValueError("Unsupported skin format")
        version = data.pop("version")
        try:
            options = {key: data.pop(key) for key in ("name", *_LIMITS)}
            for mode in ("light", "dark"):
                colors = {key: data.pop(f"{mode}_{key}") for key in Palette.__dataclass_fields__
                          if key not in _OPTIONAL_COLORS}
                colors.update({key: data.pop(f"{mode}_{key}") for key in _OPTIONAL_COLORS if f"{mode}_{key}" in data})
                options[mode] = Palette(**colors)
            if version >= 2:
                options["fade_ms"] = data.pop("fade_ms")
                options["image_png"] = base64.b64decode(data.pop("image_png"), validate=True)
            if version == 3:
                options["border_reveal_ms"] = data.pop("border_reveal_ms", 0)
                options["sparkles"] = data.pop("sparkles", 0)
                orbit = data.pop("orbit", 0)
                if type(orbit) is not int or orbit not in (0, 1):
                    raise ValueError("Invalid orbit flag")
                options["orbit"] = bool(orbit)
                motion = data.pop("mist_motion", 0)
                if type(motion) is not int or motion not in (0, 1):
                    raise ValueError("Invalid mist_motion flag")
                options["mist_motion"] = bool(motion)
                count = data.pop("layer_count")
                if type(count) is not int or not 0 <= count <= 32:
                    raise ValueError("Invalid layer count")
                options["layers"] = [Layer._decode(data.pop(f"layer_{index}")) for index in range(count)]
        except (binascii.Error, TypeError) as exc:
            raise ValueError("Invalid image data") from exc
        except KeyError as exc:
            raise ValueError(f"Missing skin field: {exc.args[0]}") from exc
        if data:
            raise ValueError(f"Unknown skin fields: {', '.join(data)}")
        return cls(**options)

    def apply(self):
        return self.export(active_path())

    def preview(self, pinyin="shijian", candidates=("时间", "事件", "实践"), *, dark=False):
        from .manager import preview
        preview(self, pinyin, candidates, dark=dark)





