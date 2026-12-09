// SPDX-License-Identifier: GPL-3.0-or-later
// macOS 皮肤预览：把每套 .openime-skin 用 Mac 渲染器画成 PNG，和 Windows 的
// Addons/tools/preview.exe（OPENIME_SHOT_STATIC=1）截图并排对照。
//
//   skin_preview <输出目录> <皮肤文件>...
//   OPENIME_SHOT_SCALE=2     每点多少像素（默认 2，对应 Windows 200% 缩放的截图）
//   OPENIME_SHOT_FOCUS=N     键盘聚焦第 N 个候选（从 1 数）
//   OPENIME_SHOT_HOVER=N     鼠标悬停第 N 个候选
//   OPENIME_FORCE_THEME=light|dark
//
// 底板颜色与 Windows 预览工具一致（RGB 18,15,24）；Windows 截的是窗口本身，所以默认不留边。
//   OPENIME_SHOT_MARGIN=像素   四周留多少底板

#import <AppKit/AppKit.h>

#include "candidate_skin.h"
#include "skin_render.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

// 和 Windows 对照截图用的同一组候选（Addons/tools/preview.exe gonggong ...）
const wchar_t* kWords[] = {L"公共交通", L"公共", L"公交", L"公共汽车", L"功", L"工", L"共",
    L"攻", L"宫", L"恭", L"公公", L"工工"};

int env_int(const char* name, int fallback) {
    const char* value = std::getenv(name);
    return value && *value ? std::atoi(value) : fallback;
}

bool save_png(CGImageRef image, NSString* path) {
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithCGImage:image];
    NSData* png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    return [png writeToFile:path atomically:YES];
}

}  // namespace

int main(int argc, const char** argv) {
    @autoreleasepool {
        if (argc < 3) {
            std::fprintf(stderr, "usage: skin_preview <out-dir> <skin>...\n");
            return 2;
        }
        NSString* out_dir = @(argv[1]);
        [[NSFileManager defaultManager] createDirectoryAtPath:out_dir withIntermediateDirectories:YES
                                                   attributes:nil error:nil];
        const char* scale_text = std::getenv("OPENIME_SHOT_SCALE");
        const double scale = scale_text && *scale_text ? std::atof(scale_text) : 2.0;
        const double margin = env_int("OPENIME_SHOT_MARGIN", 0);   // 像素

        int failures = 0;
        for (int i = 2; i < argc; ++i) {
            setenv("OPENIME_SKIN_FILE", argv[i], 1);
            std::string report;
            const CandidateSkin skin = load_candidate_skin(&report);

            openime::mac::PopupState state;
            state.code = "gonggong";
            for (const wchar_t* word : kWords) state.words.emplace_back(word);
            const int focus = env_int("OPENIME_SHOT_FOCUS", 1);
            const int hover = env_int("OPENIME_SHOT_HOVER", 0);
            state.focus = focus > 0 ? static_cast<size_t>(focus - 1) : 0;
            state.hover = hover > 0 ? static_cast<size_t>(hover - 1) : SIZE_MAX;

            const openime::mac::RenderedPopup popup = openime::mac::render_popup(skin, state, scale);
            NSString* name = [[@(argv[i]) lastPathComponent] stringByDeletingPathExtension];
            if (!popup.image) {
                std::fprintf(stderr, "%s: render failed\n", name.UTF8String);
                ++failures;
                continue;
            }
            const size_t w = CGImageGetWidth(popup.image), h = CGImageGetHeight(popup.image);
            const size_t sheet_w = w + 2 * static_cast<size_t>(margin), sheet_h = h + 2 * static_cast<size_t>(margin);
            CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CGContextRef sheet = CGBitmapContextCreate(nullptr, sheet_w, sheet_h, 8, sheet_w * 4, space,
                static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big));
            CGColorSpaceRelease(space);
            CGContextSetRGBFillColor(sheet, 18 / 255.0, 15 / 255.0, 24 / 255.0, 1);
            CGContextFillRect(sheet, CGRectMake(0, 0, sheet_w, sheet_h));
            CGContextDrawImage(sheet, CGRectMake(margin, margin, w, h), popup.image);
            CGImageRef composed = CGBitmapContextCreateImage(sheet);
            NSString* path = [out_dir stringByAppendingPathComponent:[name stringByAppendingPathExtension:@"png"]];
            const bool saved = save_png(composed, path);
            CGImageRelease(composed);
            CGContextRelease(sheet);
            CGImageRelease(popup.image);
            std::printf("%-12s %-15s %4.0fx%-4.0f pages=%zu  %s  [%s]\n", name.UTF8String,
                openime::mac::kind_name(popup.kind), popup.width, popup.height, popup.page_count,
                saved ? "saved" : "SAVE FAILED", report.c_str());
            if (!saved) ++failures;
        }
        return failures ? 1 : 0;
    }
}
