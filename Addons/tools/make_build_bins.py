# SPDX-License-Identifier: GPL-3.0-or-later
"""把 Rime 的编译产物预置进安装包，消掉首启那 8 秒空窗。

做法：清掉用户目录里的 build/，让 smoke.exe 真编译一次 21 万词的词典，
再把产出的 *.bin 收进 App\\build\\rime-data\\build\\，installer 会把它打到
{app}\\rime-data\\build\\，而 rime_backend.cpp 的 prebuilt_data_dir 正好指这里。

发版前跑一次即可（词典变了就要重跑）：
    python Addons/tools/make_build_bins.py
"""

import pathlib
import shutil
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
BUILD = REPO / "App" / "build"
TARGET = BUILD / "rime-data" / "build"
USER_BUILD = pathlib.Path.home() / "AppData" / "Local" / "XiangLocalPinyin" / "Rime" / "build"


def main() -> int:
    if not (BUILD / "smoke.exe").exists():
        print("先跑一次 App\\build.cmd")
        return 1

    # 环境里已有预置 bins 时 librime 直接拿来用、不会重新编译，得先把它挪开，
    # 否则跑完这一步什么都不会生成。
    staged = BUILD / "rime-data" / "build"
    parked = BUILD / "rime-data" / "_build_parked"
    if staged.exists():
        if parked.exists():
            shutil.rmtree(parked)
        shutil.move(str(staged), str(parked))
        print("挪开已预置的 build:", staged)

    if USER_BUILD.exists():
        shutil.rmtree(USER_BUILD)
        print("清掉旧的用户目录 build:", USER_BUILD)

    print("让 smoke.exe 编译一次词典（约 8 秒）…")
    subprocess.run([str(BUILD / "smoke.exe"), "--dump", "nihao"], cwd=BUILD,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

    if not USER_BUILD.exists():
        print("没生成本地 build，编译可能失败了")
        return 1

    TARGET.mkdir(parents=True, exist_ok=True)
    copied = []
    for name in ("pinyin_simp.table.bin", "pinyin_simp.prism.bin", "pinyin_simp.reverse.bin",
                 "local_pinyin.schema.yaml"):
        source = USER_BUILD / name
        if not source.exists():
            print("缺文件:", name)
            return 1
        shutil.copy2(source, TARGET / name)
        copied.append((name, source.stat().st_size))

    for name, size in copied:
        print(f"  {name}  {size:,} B")
    if parked.exists():
        shutil.rmtree(parked)
    print("目标:", TARGET)
    return 0


sys.exit(main())
