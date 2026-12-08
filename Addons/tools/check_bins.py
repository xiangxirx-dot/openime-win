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
import time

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


def user_rime_dir():
    return pathlib.Path.home() / "AppData" / "Local" / "XiangLocalPinyin" / "Rime"


def refresh():
    smoke = ROOT / "App" / "build" / "smoke.exe"
    if not smoke.is_file():
        raise SystemExit(f"missing {smoke}; run App\\build.cmd once first")

    rime = user_rime_dir()
    user_build = rime / "build"
    stale = None
    if user_build.exists():
        target = user_build.with_name(f"build_stale_{time.strftime('%H%M%S')}")
        try:
            user_build.rename(target)
            stale = target
            print(f"renamed {user_build.name} -> {target.name}")
        except OSError as error:
            # 目录里有被正在运行的程序打开的文件，连改名都做不到；这种情况
            # 只能请用户先关掉那些程序，硬撑下去只会得到半套产物。
            print(f"cannot rename {user_build} ({error.strerror})", file=sys.stderr)
            print("a running program holds it (browser, editor or Explorer with OpenIME active)."
                  " close them and retry, or delete that folder so the next start redeploys.",
                  file=sys.stderr)
            return 3

    stamp = rime / "openime-deploy.stamp"
    stamp.unlink(missing_ok=True)

    result = subprocess.run([str(smoke), "--dump", "nihao"], cwd=ROOT / "App" / "build",
                            capture_output=True, errors="replace")
    missing = [n for n in BINS if not (user_build / n).is_file()]
    if missing:
        print((result.stdout or "")[-400:])
        print((result.stderr or "")[-400:], file=sys.stderr)
        print(f"still missing after deploy: {missing}", file=sys.stderr)
        return 1

    BUILD.mkdir(parents=True, exist_ok=True)
    for name in COPIED:
        shutil.copy2(user_build / name, BUILD / name)
    write_stamp()
    print(f"prebuilt bins rebuilt; table.bin {(BUILD / 'pinyin_simp.table.bin').stat().st_size:,} bytes")
    if stale is not None:
        shutil.rmtree(stale, ignore_errors=True)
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
