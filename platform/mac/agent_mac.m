// What the agent commands need from macOS: the list of windows on screen, a capture of one
// window on its own, and display captures that leave named apps out of the picture.
#import <AppKit/AppKit.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <stdint.h>
#include <string.h>

static NSArray<NSString *> *g_excluded;   // app names never to capture

// Names of apps to leave out of every later capture, one per line. Empty clears the list.
extern int redeye_agent_run;
void redeye_grab_exclude(const uint8_t *names, size_t n) {
    redeye_agent_run = 1;   // only agent requests set a never list
    @autoreleasepool {
        NSString *s = n ? [[NSString alloc] initWithBytes:names length:n encoding:NSUTF8StringEncoding] : nil;
        NSMutableArray *list = [NSMutableArray array];
        for (NSString *line in [s componentsSeparatedByString:@"\n"]) {
            NSString *t = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
            if (t.length) [list addObject:t];
        }
        g_excluded = list.count ? list : nil;
    }
}

int redeye_grab_has_exclusions(void) { return g_excluded.count > 0; }

static SCShareableContent *shareable(void) API_AVAILABLE(macos(14.0)) {
    __block SCShareableContent *found = nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:YES
                                                 completionHandler:^(SCShareableContent *c, NSError *e) {
        (void)e;
        found = c;
        dispatch_semaphore_signal(done);
    }];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) != 0) return nil;
    return found;
}

// 0 ok, 2 timed out, 3 capture failed, 4 buffer too small.
static int32_t shoot(SCContentFilter *filter, SCStreamConfiguration *cfg, uint8_t *buf, size_t len,
                     uint32_t *out_w, uint32_t *out_h) API_AVAILABLE(macos(14.0)) {
    __block CGImageRef img = NULL;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [SCScreenshotManager captureImageWithFilter:filter configuration:cfg
                              completionHandler:^(CGImageRef im, NSError *err) {
        (void)err;
        if (im) img = CGImageRetain(im);
        dispatch_semaphore_signal(done);
    }];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) != 0) return 2;
    if (!img) return 3;
    size_t pw = CGImageGetWidth(img), ph = CGImageGetHeight(img);
    if (pw * ph * 4 > len) { CGImageRelease(img); return 4; }
    memset(buf, 0, pw * ph * 4);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(buf, pw, ph, 8, pw * 4, cs,
                                             kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGContextDrawImage(ctx, CGRectMake(0, 0, pw, ph), img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    CGImageRelease(img);
    *out_w = (uint32_t)pw; *out_h = (uint32_t)ph;
    return 0;
}

// A rect of a display, in points, with the excluded apps' windows left out. Same codes as
// redeye_grab; 5 means the rect is not on a display.
int32_t redeye_grab_filtered(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                             uint32_t *out_w, uint32_t *out_h) {
    if (@available(macOS 14.0, *)) {
        @autoreleasepool {
            SCShareableContent *c = shareable();
            if (!c) return 2;
            CGRect want = CGRectMake((CGFloat)x, (CGFloat)y, (CGFloat)w, (CGFloat)h);
            SCDisplay *display = nil;
            for (SCDisplay *d in c.displays)
                if (CGRectContainsPoint(d.frame, CGPointMake(CGRectGetMidX(want), CGRectGetMidY(want)))) display = d;
            if (!display) return 5;
            NSMutableArray<SCRunningApplication *> *out = [NSMutableArray array];
            for (SCRunningApplication *a in c.applications)
                if ([g_excluded containsObject:a.applicationName]) [out addObject:a];
            SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:display
                                                         excludingApplications:out exceptingWindows:@[]];
            CGFloat k = filter.pointPixelScale > 0 ? filter.pointPixelScale : 1;
            SCStreamConfiguration *cfg = [SCStreamConfiguration new];
            cfg.showsCursor = NO;
            cfg.sourceRect = CGRectOffset(want, -display.frame.origin.x, -display.frame.origin.y);
            cfg.width = (size_t)(want.size.width * k);
            cfg.height = (size_t)(want.size.height * k);
            return shoot(filter, cfg, buf, len, out_w, out_h);
        }
    }
    return 1;
}

// One window by its id, on its own: nothing in front of it or behind it is in the picture.
// Same codes as redeye_grab; 5 means there is no such window.
int32_t redeye_grab_window(uint8_t *buf, size_t len, uint32_t window_id, uint32_t *out_w, uint32_t *out_h) {
    if (@available(macOS 14.0, *)) {
        @autoreleasepool {
            SCShareableContent *c = shareable();
            if (!c) return 2;
            SCWindow *win = nil;
            for (SCWindow *w in c.windows) if (w.windowID == window_id) win = w;
            if (!win) return 5;
            SCContentFilter *filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:win];
            CGFloat k = filter.pointPixelScale > 0 ? filter.pointPixelScale : 1;
            SCStreamConfiguration *cfg = [SCStreamConfiguration new];
            cfg.showsCursor = NO;
            cfg.ignoreShadowsSingleWindow = YES;
            cfg.width = (size_t)(win.frame.size.width * k);
            cfg.height = (size_t)(win.frame.size.height * k);
            return shoot(filter, cfg, buf, len, out_w, out_h);
        }
    }
    return 1;
}

static NSString *clean(NSString *s) {
    if (!s) return @"";
    NSMutableString *m = [s mutableCopy];
    for (NSString *bad in @[@"\t", @"\n", @"\r"]) [m replaceOccurrencesOfString:bad withString:@" " options:0 range:NSMakeRange(0, m.length)];
    return m;
}

// Ordinary windows on screen, front to back, one per line:
// id \t app \t title \t x \t y \t w \t h. Returns the length, or -1 when it does not fit.
int64_t redeye_window_list(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSArray *all = CFBridgingRelease(CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
        NSMutableString *text = [NSMutableString string];
        pid_t me = NSProcessInfo.processInfo.processIdentifier;
        for (NSDictionary *w in all) {
            if ([w[(id)kCGWindowLayer] intValue] != 0) continue;
            if ([w[(id)kCGWindowOwnerPID] intValue] == me) continue;
            CGRect r;
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(id)kCGWindowBounds], &r)) continue;
            if (r.size.width < 40 || r.size.height < 40) continue;
            [text appendFormat:@"%u\t%@\t%@\t%ld\t%ld\t%ld\t%ld\n", [w[(id)kCGWindowNumber] unsignedIntValue],
                clean(w[(id)kCGWindowOwnerName]), clean(w[(id)kCGWindowName]),
                (long)r.origin.x, (long)r.origin.y, (long)r.size.width, (long)r.size.height];
        }
        NSData *d = [text dataUsingEncoding:NSUTF8StringEncoding];
        if (d.length > cap) return -1;
        memcpy(out, d.bytes, d.length);
        return (int64_t)d.length;
    }
}
