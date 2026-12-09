// SPDX-License-Identifier: GPL-3.0-or-later
// 云端 Mac 探针：不开窗口、不需要录屏权限，直接把一条示意候选栏画进位图存成 PNG。
// 用来确认 CI 上的 macOS 机器能编 Cocoa 代码、能出中文字形、能把图片回传。
//   clang++ -fobjc-arc -framework Cocoa Mac/tools/probe_shot.mm -o probe_shot && ./probe_shot out.png

#import <Cocoa/Cocoa.h>

int main(int argc, const char** argv) {
    @autoreleasepool {
        NSString* out = argc > 1 ? @(argv[1]) : @"probe.png";
        const CGFloat width = 560, height = 132, scale = 2;

        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:NULL
                          pixelsWide:(NSInteger)(width * scale)
                          pixelsHigh:(NSInteger)(height * scale)
                       bitsPerSample:8
                     samplesPerPixel:4
                            hasAlpha:YES
                            isPlanar:NO
                      colorSpaceName:NSDeviceRGBColorSpace
                         bytesPerRow:0
                        bitsPerPixel:0];
        rep.size = NSMakeSize(width, height);

        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];

        // 底板 + 圆角面板 + 选中块：薄荷皮肤的配色，只为看清字形与抗锯齿
        [[NSColor colorWithSRGBRed:0.20 green:0.22 blue:0.25 alpha:1] setFill];
        NSRectFill(NSMakeRect(0, 0, width, height));
        [[NSColor colorWithSRGBRed:0.97 green:0.99 blue:0.98 alpha:1] setFill];
        [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(12, 12, width - 24, height - 24) xRadius:14 yRadius:14] fill];
        [[NSColor colorWithSRGBRed:0.85 green:0.95 blue:0.90 alpha:1] setFill];
        [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(28, 26, 118, 44) xRadius:10 yRadius:10] fill];

        NSDictionary* code = @{
            NSFontAttributeName : [NSFont systemFontOfSize:18],
            NSForegroundColorAttributeName : [NSColor colorWithSRGBRed:0.25 green:0.30 blue:0.38 alpha:1],
        };
        [@"nihao" drawAtPoint:NSMakePoint(32, 82) withAttributes:code];

        NSDictionary* word = @{
            NSFontAttributeName : [NSFont systemFontOfSize:24],
            NSForegroundColorAttributeName : [NSColor colorWithSRGBRed:0.07 green:0.10 blue:0.16 alpha:1],
        };
        [@"1 你好    2 拟好    3 泥    4 尼    ‹ ›" drawAtPoint:NSMakePoint(40, 32) withAttributes:word];

        [NSGraphicsContext restoreGraphicsState];

        NSData* png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (![png writeToFile:out atomically:YES]) {
            fprintf(stderr, "write failed: %s\n", out.UTF8String);
            return 1;
        }
        printf("saved %s (%ldx%ld)\n", out.UTF8String, (long)rep.pixelsWide, (long)rep.pixelsHigh);
    }
    return 0;
}
