// SPDX-License-Identifier: GPL-3.0-or-later
// IMK 输入法控制器：字母进 composition，候选走引擎（App/src/engine.cpp 原样编译），
// 候选面板用系统自带的 IMKCandidates，提交走 client 的 insertText。

#import "OpenIMEInputController.h"

#include "engine.h"

#include <string>
#include <vector>

static NSString* ns(const std::wstring& wide) {
    return [[NSString alloc] initWithBytes:wide.data()
                                    length:wide.size() * sizeof(wchar_t)
                                  encoding:NSUTF32LittleEndianStringEncoding];
}

@implementation OpenIMEInputController

- (id)initWithServer:(IMKServer*)server delegate:(id)delegate client:(id)inputClient {
    self = [super initWithServer:server delegate:delegate client:inputClient];
    if (self) {
        _code = @"";
        _candidateWords = @[];
        _candidateHints = @[];
        _panel = [[IMKCandidates alloc] initWithServer:server
                                            panelType:kIMKSingleColumnScrollingCandidatePanel];
        [_panel setAttributes:@{
            (NSString*)kIMKCandidatesFontSizeAttribute : @(18),
            (NSString*)kIMKCandidatesVerticalPanelAttribute : @YES,
        }];
    }
    return self;
}

- (void)dealloc {
    [_panel release];
    [super dealloc];
}

#pragma mark - 组合串

- (void)refreshCandidates {
    const std::string code(_code.UTF8String ? _code.UTF8String : "");
    NSMutableArray* words = [NSMutableArray array];
    NSMutableArray* hints = [NSMutableArray array];
    if (!code.empty()) {
        const std::vector<pinyin::Choice> rows = pinyin::candidates(code);
        for (const pinyin::Choice& row : rows) {
            [words addObject:ns(row.word)];
            [hints addObject:ns(row.hint)];
        }
    }
    [_candidateWords release];
    _candidateWords = [words copy];
    [_candidateHints release];
    _candidateHints = [hints copy];
}

- (void)updateComposition:(id)client {
    if (_code.length == 0) {
        [client setMarkedText:@""
                selectionRange:NSMakeRange(0, 0)
              replacementRange:NSMakeRange(NSNotFound, 0)];
        [_panel hide];
        return;
    }
    NSString* shown = [_code stringByAppendingString:@"  "];
    [client setMarkedText:shown
            selectionRange:NSMakeRange(shown.length, 0)
          replacementRange:NSMakeRange(NSNotFound, 0)];
    [self refreshCandidates];
    [_panel setCandidateData:_candidateWords];
    [_panel show:kIMKLocateCaretPosition];
}

- (void)clearComposition:(id)client {
    [_code release];
    _code = @"";
    [_panel hide];
    [client setMarkedText:@""
            selectionRange:NSMakeRange(0, 0)
          replacementRange:NSMakeRange(NSNotFound, 0)];
}

- (void)commitIndex:(NSUInteger)index client:(id)client {
    if (index >= _candidateWords.count) {
        [self clearComposition:client];
        return;
    }
    NSString* word = _candidateWords[index];
    const std::wstring wide((const wchar_t*)word.UTF8String);   // 占位，下面用 UTF-16 走正经路径
    (void)wide;

    [client insertText:word replacementRange:NSMakeRange(NSNotFound, 0)];
    // 上屏后记一次上文搭配（engine 内部维护 bigram）
    std::wstring logged;
    for (NSUInteger i = 0; i < word.length; ++i) logged.push_back((wchar_t)[word characterAtIndex:i]);
    pinyin::note_commit(logged);
    [self clearComposition:client];
}

#pragma mark - 事件

- (BOOL)handleEvent:(NSEvent*)event client:(id)client {
    if (event.type != NSEventTypeKeyDown) return NO;

    const NSUInteger flags = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    if (flags & (NSEventModifierFlagCommand | NSEventModifierFlagOption | NSEventModifierFlagControl)) return NO;

    NSString* chars = event.charactersIgnoringModifiers;
    if (chars.length != 1) return NO;
    const unichar ch = [chars characterAtIndex:0];

    // 字母：进入组合
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) {
        if (_code.length == 0 && (flags & NSEventModifierFlagShift)) return NO;   // Shift+字母交给系统
        NSString* lower = [[chars lowercaseString] copy];
        NSString* merged = [_code stringByAppendingString:lower];
        [_code release];
        _code = merged;
        [lower release];
        [self updateComposition:client];
        return YES;
    }

    // 数字：选第 n 个
    if (ch >= '1' && ch <= '9' && _code.length > 0) {
        [self commitIndex:(NSUInteger)(ch - '1') client:client];
        return YES;
    }

    // 空格：选第一个
    if (ch == ' ' && _code.length > 0) {
        [self commitIndex:0 client:client];
        return YES;
    }

    if (ch == 0x1B) {   // Esc
        if (_code.length > 0) { [self clearComposition:client]; return YES; }
        return NO;
    }

    if (ch == 0x7F || ch == 0x08) {   // 退格
        if (_code.length > 0) {
            NSString* shorter = [_code substringToIndex:_code.length - 1];
            [_code release];
            _code = [shorter copy];
            [self updateComposition:client];
            return YES;
        }
        return NO;
    }

    if (ch == 0x0D || ch == 0x03) {   // 回车：把拼音原样上屏
        if (_code.length > 0) {
            [client insertText:_code replacementRange:NSMakeRange(NSNotFound, 0)];
            [self clearComposition:client];
            return YES;
        }
        return NO;
    }

    return NO;
}

- (void)activateServer:(id)client {
    [super activateServer:client];
    [self clearComposition:client];
}

- (void)deactivateServer:(id)client {
    [self clearComposition:client];
    [super deactivateServer:client];
}

@end
