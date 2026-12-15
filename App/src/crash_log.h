// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <windows.h>

// 崩溃日志：%LOCALAPPDATA%\OpenIME\crash.log。
//
// 输入法 DLL 住在别人的进程里（记事本、浏览器、游戏……），所以这里只「看」不「管」：
// - 用向量化异常处理器旁听，只有故障地址落在本 DLL 里、或调用栈里有本 DLL 时才记一笔，
//   然后照常把异常交还给系统，宿主原本怎么崩还怎么崩，原本能接住的照样接住；
// - 不碰宿主的 SetUnhandledExceptionFilter，不弹窗、不写 dump；
// - 只记异常码、模块+偏移形式的调用栈、宿主 exe 名和系统版本，不记任何打出来的文字。
//
// 偏移配合同一次构建的 LocalPinyin.pdb 用 Addons\tools\symbolize.py 还原成函数名和行号。
namespace crash {

// DllMain(DLL_PROCESS_ATTACH) 里调用；只做登记，不碰文件。
void install(HMODULE module);
// DllMain(DLL_PROCESS_DETACH) 里调用：DLL 卸掉后处理器必须跟着摘掉，否则宿主下一次异常就会跳进空地址。
void uninstall();
// 候选框用的是哪个渲染器（GPU 时带显卡型号和驱动版本），写进日志头部。复制一份，不保留指针。
void note_renderer(const char* utf8);

}
