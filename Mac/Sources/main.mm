// SPDX-License-Identifier: GPL-3.0-or-later

#import <Cocoa/Cocoa.h>
#import <InputMethodKit/InputMethodKit.h>

#import "OpenIMEInputController.h"

// 系统拉起输入法进程时不带任何我们的环境变量，引擎和 rime 后端找路径全靠下面这三个：
// - OPENIME_RIME_DATA：包里的 Contents/Resources/rime-data（只读词库与方案）
// - OPENIME_RIME_USER：~/Library/Application Support/OpenIME/Rime（rime 的编译产物与用户数据）
// - OPENIME_MODULE_PATH：引擎按「模块所在目录」找 base-phrases.txt / rime-data，指到 Resources 下
// 已经设了的（调试时手动指定）不覆盖。
static void set_default_env(const char* key, NSString* value) {
    if (value.length == 0) return;
    setenv(key, value.fileSystemRepresentation, 0);
}

static void prepare_paths(NSBundle* bundle) {
    NSString* resources = bundle.resourcePath;
    set_default_env("OPENIME_RIME_DATA", [resources stringByAppendingPathComponent:@"rime-data"]);
    set_default_env("OPENIME_MODULE_PATH", [resources stringByAppendingPathComponent:@"OpenIME"]);

    NSArray<NSURL*>* support = [[NSFileManager defaultManager] URLsForDirectory:NSApplicationSupportDirectory
                                                                       inDomains:NSUserDomainMask];
    if (support.count > 0) {
        NSString* rime = [[support[0].path stringByAppendingPathComponent:@"OpenIME"]
            stringByAppendingPathComponent:@"Rime"];
        set_default_env("OPENIME_RIME_USER", rime);
    }
}

int main(int argc, const char** argv) {
    @autoreleasepool {
        NSBundle* bundle = [NSBundle mainBundle];
        prepare_paths(bundle);
        NSString* connection = [bundle objectForInfoDictionaryKey:@"InputMethodConnectionName"];
        if (connection.length == 0) connection = @"OpenIME_Connection";

        IMKServer* server = [[IMKServer alloc] initWithName:connection bundleIdentifier:[bundle bundleIdentifier]];
        if (!server) {
            NSLog(@"OpenIME: IMKServer 起不来（连接名 %@）", connection);
            return 1;
        }
        (void)server;

        NSApplication* app = [NSApplication sharedApplication];
        [app run];
    }
    return 0;
}
