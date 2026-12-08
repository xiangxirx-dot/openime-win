// SPDX-License-Identifier: GPL-3.0-or-later

#import <Cocoa/Cocoa.h>
#import <InputMethodKit/InputMethodKit.h>

#import "OpenIMEInputController.h"

int main(int argc, const char** argv) {
    @autoreleasepool {
        NSBundle* bundle = [NSBundle mainBundle];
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
