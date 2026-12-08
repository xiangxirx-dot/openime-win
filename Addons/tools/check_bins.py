# -*- coding: utf-8 -*-
"""检查预置的 Rime 部署产物（`resources/rime/runtime/rime-data/build/`）是否与词典同步。

背景：安装包会把 `build/*.bin` 预置进安装目录，让首次启动省掉 8 秒编译。
但这些 .bin 是部署产物，不进版本库，很容易在改了词典之后忘记重编——装出来的包就会
「词典里有 21 万词、引擎的表还是 6.5 万词的」，新词打不出来，且没有任何报错。

用法：
    python Addons/tools/check_bins.py            # 只检查，过期则退出码 2
    python Addons/tools/check_bins.py --write     # 产物确认无误后写入指纹
    python Addons/tools/check_bins.py --refresh   # 重新部署并刷新产物
"""

import argparse
import hashlib
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
RIME_DATA = ROOT / "resources" / "rime" / "runtime" / "rime-data"
BUILD = RIME_DATA / "build"
STAMP = BUILD / ".source-hash"
BINS = ("pinyin_simp.table.bin", "pinyin_simp.prism.bin", "pinyin_simp.reverse.bin")
COPIED = (*BINS, "default.yaml", "local_pinyin.schema.yaml")


def fingerprint():
    """词典、方案与默认配置的联合指纹；任何一处改动都要求重编产物。"""
    digest = hashlib.sha256()
    for name in ("pinyin_simp.dict.yaml", "openime_extra.dict.yaml",
                 "local_pinyin.schema.yaml", "default.yaml"):
        path = RIME_DATA / name
        digest.update(name.encode("utf-8"))
        digest.update(path.read_bytes() if path.is_file() else b"<missing>")
    return digest.hexdigest()


def write_stamp():
    BUILD.mkdir(parents=True, exist_ok=True)
    STAMP.write_text(fingerprint(), encoding="ascii")
    print(f"stamp written: {fingerprint()[:12]}")


def state():
    """返回 (ok, 说明)。完全没有产物不算错——首次启动会自己编译。"""
    if not BUILD.is_dir() or not any((BUILD / n).is_file() for n in BINS):
        return True, "no prebuilt bins: first start will compile them (about 8 s)"
    if not all((BUILD / n).is_file() for n in BINS):
        return False, "prebuilt bins incomplete (table/prism/reverse)"
    if (BUILD / ".source-hash").is_file():
        if STAMP.read_text(encoding="ascii").strip() != fingerprint():
            return False, "prebuilt bins are stale: the dictionary changed but was not redeployed"
        return True, "prebuilt bins match the dictionary"
    return False, "prebuilt bins have no stamp: unknown origin, redeploy them"


def refresh():
    """在临时副本里跑一次部署，把产物搬回来。

    为什么不直接在用户目录里重编：那里的 `build/*.bin` 被正在运行的宿主（浏览器、
    编辑器）映射着，连改名都会被拒绝。这里改用 App\build 的一份临时拷贝，靠它目录下
    的 `rime-user.txt` 把 Rime 的用户目录指到 temp，产出与真实运行完全相同，但一个
    字节都不碰用户正在用的那份。
    """
    app_build = ROOT / "App" / "build"
    smoke = app_build / "smoke.exe"
    if not smoke.is_file():
        raise SystemExit(f"missing {smoke}; run App\\build.cmd once first")

    with tempfile.TemporaryDirectory(prefix="openime-refresh-") as scratch_name:
        scratch = pathlib.Path(scratch_name)
        shutil.copytree(app_build, scratch / "app",
                        ignore=shutil.ignore_patterns("reload", "installer", "*.pdb"))
        app = scratch / "app"
        # 清掉预置产物，逼 Rime 真的从头编译一次
        prebuilt = app / "rime-data" / "build"
        if prebuilt.exists():
            shutil.rmtree(prebuilt, ignore_errors=True)
        prebuilt.mkdir(parents=True, exist_ok=True)
        user = scratch / "user"
        (app / "rime-user.txt").write_text(str(user) + "\n", encoding="utf-8")

        result = subprocess.run([str(app / "smoke.exe"), "--dump", "nihao"], cwd=app,
                                capture_output=True, errors="replace")
        produced = user / "build"
        missing = [n for n in BINS if not (produced / n).is_file()]
        if missing:
            print((result.stdout or "")[-600:])
            print((result.stderr or "")[-600:], file=sys.stderr)
            print(f"deploy produced no bins: missing {missing}", file=sys.stderr)
            return 1

        BUILD.mkdir(parents=True, exist_ok=True)
        for name in COPIED:
            shutil.copy2(produced / name, BUILD / name)
        write_stamp()
        print(f"prebuilt bins rebuilt; table.bin {(BUILD / 'pinyin_simp.table.bin').stat().st_size:,} bytes")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description="检查/重建 Rime 预置产物")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--write", action="store_true", help="把当前词典指纹写进产物目录")
    group.add_argument("--refresh", action="store_true", help="重新部署并刷新产物")
    group.add_argument("--quiet", action="store_true", help="只在出错时输出")
    args = parser.parse_args(argv)

    if args.refresh:
        return refresh()
    if args.write:
        write_stamp()
        return 0

    ok, note = state()
    if not args.quiet or not ok:
        print(note)
    if ok:
        return 0
    print("fix: python Addons\\tools\\check_bins.py --refresh", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
