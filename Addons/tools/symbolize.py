# SPDX-License-Identifier: GPL-3.0-or-later
"""把 crash.log 里的「LocalPinyin.dll+0x…」还原成函数名和源码行号。

用法：
    python Addons/tools/symbolize.py crash.log [--dll App/build/LocalPinyin.dll]

需要和出事那次构建同一份 LocalPinyin.dll + LocalPinyin.pdb（放在同一目录）。
日志里的「build 时间戳-映像大小」必须和 DLL 对得上，对不上的条目会标出来、不硬套，
否则查出来的行号是错的，比没有更误导人。发版时记得把 pdb 和 dll 一起留档。
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import os
import re
import struct
import sys

FAKE_BASE = 0x10000000


class SYMBOL_INFOW(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wt.ULONG), ("TypeIndex", wt.ULONG), ("Reserved", ctypes.c_uint64 * 2),
        ("Index", wt.ULONG), ("Size", wt.ULONG), ("ModBase", ctypes.c_uint64), ("Flags", wt.ULONG),
        ("Value", ctypes.c_uint64), ("Address", ctypes.c_uint64), ("Register", wt.ULONG),
        ("Scope", wt.ULONG), ("Tag", wt.ULONG), ("NameLen", wt.ULONG), ("MaxNameLen", wt.ULONG),
        ("Name", wt.WCHAR * 1024),
    ]


class IMAGEHLP_LINEW64(ctypes.Structure):
    _fields_ = [("SizeOfStruct", wt.DWORD), ("Key", ctypes.c_void_p), ("LineNumber", wt.DWORD),
                ("FileName", wt.LPWSTR), ("Address", ctypes.c_uint64)]


def pe_identity(path):
    """(TimeDateStamp, SizeOfImage)，和日志里的 build 字段同一口径。"""
    with open(path, "rb") as f:
        data = f.read(4096)
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    stamp = struct.unpack_from("<I", data, pe + 8)[0]
    size = struct.unpack_from("<I", data, pe + 24 + 56)[0]
    return stamp, size


class Symbols:
    def __init__(self, dll):
        self.api = ctypes.WinDLL("dbghelp.dll")
        self.process = ctypes.c_void_p(0x0BADF00D)  # 不附着真进程，随便一个句柄当键
        self.api.SymSetOptions(0x2 | 0x10 | 0x200)  # UNDNAME | LOAD_LINES | FAIL_CRITICAL_ERRORS
        folder = os.path.dirname(os.path.abspath(dll))
        if not self.api.SymInitializeW(self.process, ctypes.c_wchar_p(folder), False):
            raise OSError("SymInitialize failed")
        self.api.SymLoadModuleExW.restype = ctypes.c_uint64
        base = self.api.SymLoadModuleExW(self.process, None, ctypes.c_wchar_p(os.path.abspath(dll)), None,
                                         ctypes.c_uint64(FAKE_BASE), 0, None, 0)
        if not base:
            raise OSError("SymLoadModuleEx failed: %d" % ctypes.GetLastError())

    def lookup(self, offset):
        address = ctypes.c_uint64(FAKE_BASE + offset)
        info = SYMBOL_INFOW()
        info.SizeOfStruct = 88  # sizeof(SYMBOL_INFOW)，Name[1] 那个 C 定义
        info.MaxNameLen = 1024
        displacement = ctypes.c_uint64(0)
        name = "?"
        if self.api.SymFromAddrW(self.process, address, ctypes.byref(displacement), ctypes.byref(info)):
            name = "%s+0x%x" % (info.Name, displacement.value)
        line = IMAGEHLP_LINEW64()
        line.SizeOfStruct = ctypes.sizeof(IMAGEHLP_LINEW64)
        line_displacement = wt.DWORD(0)
        where = ""
        if self.api.SymGetLineFromAddrW64(self.process, address, ctypes.byref(line_displacement), ctypes.byref(line)):
            where = "  %s:%d" % (os.path.basename(line.FileName), line.LineNumber)
        return name + where


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("log")
    here = os.path.dirname(os.path.abspath(__file__))
    parser.add_argument("--dll", default=os.path.join(here, "..", "..", "App", "build", "LocalPinyin.dll"))
    args = parser.parse_args()
    if sys.platform != "win32":
        sys.exit("needs Windows (dbghelp.dll)")

    stamp, size = pe_identity(args.dll)
    identity = "%08x-%x" % (stamp, size)
    symbols = Symbols(args.dll)
    current = None  # 当前这条记录的 build 是否和 DLL 对得上
    with open(args.log, encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = raw.rstrip("\r\n")
            build = re.search(r"build ([0-9a-f]+-[0-9a-f]+)", line)
            if build:
                current = build.group(1) == identity
                if not current:
                    line += "    [!] 不是这份 DLL（%s），下面的偏移不还原" % identity
            hit = re.search(r"LocalPinyin\.dll\+0x([0-9a-f]+)", line)
            if hit and current:
                line += "    " + symbols.lookup(int(hit.group(1), 16))
            print(line)


if __name__ == "__main__":
    main()
