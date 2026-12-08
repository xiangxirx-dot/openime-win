// SPDX-License-Identifier: GPL-3.0-or-later

#import <InputMethodKit/InputMethodKit.h>
#import <Cocoa/Cocoa.h>

@interface OpenIMEInputController : IMKInputController {
  @private
    NSString* _code;            // 当前键入的拼音串
    NSArray* _candidateWords;    // 引擎给的候选（NSString）
    NSArray* _candidateHints;
    IMKCandidates* _panel;
    BOOL _asciiMode;             // 临时英文（右键菜单/Shift 切换用）
}
@end
