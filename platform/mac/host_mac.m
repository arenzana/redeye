// macOS host layer for Redeye: everything the Blood core needs from the system, as plain C functions.
// Capture goes through ScreenCaptureKit; the older CGWindowListCreateImage calls no longer compile
// for a macOS 15+ deployment target.
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include "../common/canvas_script.h"
int redeye_may_record(void);
int redeye_borrowed(void);
#include <stdint.h>
#include <time.h>

typedef struct { uint32_t year, month, day, hour, minute, second; } RedeyeStamp;

// 1 when this process may record the screen. Never prompts.
// 2 while the screen is locked and the request comes from an agent (one that set a never list).
int redeye_agent_run = 0;
static int screen_locked(void) {
    CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    if (!d) return 0;
    CFTypeRef v = CFDictionaryGetValue(d, CFSTR("CGSSessionScreenIsLocked"));
    int locked = v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue(v);
    CFRelease(d);
    return locked;
}
int32_t redeye_permission(void) {
    if (redeye_agent_run && screen_locked()) return 2;
    return redeye_may_record() ? 1 : 0;
}

// Asks for the grant and returns its current state. CGRequestScreenCaptureAccess alone does not
// always add the app to the list in System Settings, so also make a real ScreenCaptureKit
// request: that is what registers the app there and shows the system prompt.
int32_t redeye_request_permission(void) {
    if (redeye_may_record()) return 1;
    bool ok = CGRequestScreenCaptureAccess();
    [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:YES
                                                 completionHandler:^(SCShareableContent *c, NSError *e) { (void)c; (void)e; }];
    return ok ? 1 : 0;
}

int32_t redeye_display_count(void) {
    uint32_t n = 0;
    CGGetActiveDisplayList(0, NULL, &n);
    return (int32_t)n;
}

// Bounds in points (global, top-left origin) and backing scale of display `index`. 0 on success.
int32_t redeye_display_info(uint32_t index, int64_t *x, int64_t *y, int64_t *w, int64_t *h, double *scale) {
    @autoreleasepool {
        CGDirectDisplayID ids[16];
        uint32_t n = 0;
        if (CGGetActiveDisplayList(16, ids, &n) != kCGErrorSuccess || index >= n) return 1;
        CGRect b = CGDisplayBounds(ids[index]);
        *x = (int64_t)b.origin.x; *y = (int64_t)b.origin.y;
        *w = (int64_t)b.size.width; *h = (int64_t)b.size.height;
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(ids[index]);
        *scale = 1.0;
        if (mode) {
            size_t pw = CGDisplayModeGetPixelWidth(mode);
            if (b.size.width > 0) *scale = (double)pw / b.size.width;
            CGDisplayModeRelease(mode);
        }
        return 0;
    }
}

int redeye_grab_has_exclusions(void);
int redeye_grab_is_without_self(void);
int redeye_preview_in(int64_t x, int64_t y, int64_t w, int64_t h);
int32_t redeye_grab_filtered(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                             uint32_t *out_w, uint32_t *out_h);

static int32_t grab_once(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                    uint32_t *out_w, uint32_t *out_h) {
    @autoreleasepool {
        // Apps on the never-capture list, and previews of earlier shots, are left out of the picture itself.
        if (redeye_grab_has_exclusions() || redeye_grab_is_without_self() || redeye_preview_in(x, y, w, h)) return redeye_grab_filtered(buf, len, x, y, w, h, out_w, out_h);
        if (@available(macOS 15.2, *)) {
            __block id got = nil;   // owned by the block, so that an answer after the time is up is let go
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            [SCScreenshotManager captureImageInRect:CGRectMake((CGFloat)x, (CGFloat)y, (CGFloat)w, (CGFloat)h)
                                  completionHandler:^(CGImageRef im, NSError *err) {
                (void)err;
                if (im) got = CFBridgingRelease(CGImageRetain(im));
                dispatch_semaphore_signal(done);
            }];
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) != 0) return 2;
            CGImageRef img = (__bridge CGImageRef)got;
            if (!img) return 3;
            size_t pw = CGImageGetWidth(img), ph = CGImageGetHeight(img);
            if (pw * ph * 4 > len) return 4;
            CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CGContextRef ctx = CGBitmapContextCreate(buf, pw, ph, 8, pw * 4, cs,
                                                     kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
            CGContextDrawImage(ctx, CGRectMake(0, 0, pw, ph), img);
            CGContextRelease(ctx);
            CGColorSpaceRelease(cs);
            *out_w = (uint32_t)pw; *out_h = (uint32_t)ph;
            return 0;
        }
        return 1;
    }
}

NSSet<NSNumber *> *redeye_kept_out(void);

// Captures a rect given in points into straight RGBA, top row first, and reports the pixel size.
// 0 ok, 1 unsupported system, 2 timed out, 3 capture failed (usually no permission), 4 buffer too small,
// 8 a window that must stay out kept appearing.
int32_t redeye_grab(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                    uint32_t *out_w, uint32_t *out_h) {
    if (redeye_borrowed()) return 2;
    if (redeye_grab_is_without_self()) return grab_once(buf, len, x, y, w, h, out_w, out_h);
    @autoreleasepool {
        // What stays out is looked up before the picture is taken: when a preview or an app on the never list
        // turns up in between, the picture is taken again.
        for (int i = 0; i < 4; i++) {
            NSSet<NSNumber *> *before = redeye_kept_out();
            int32_t rc = grab_once(buf, len, x, y, w, h, out_w, out_h);
            if (rc != 0) return rc;
            if ([redeye_kept_out() isSubsetOfSet:before]) return 0;
        }
        memset(buf, 0, len);
        return 8;
    }
}

// Puts PNG bytes on the general pasteboard. 0 on success.
int32_t redeye_copy_png(const uint8_t *png, size_t len) {
    if (redeye_script_active()) return 0;   // a scripted run leaves the clipboard alone
    @autoreleasepool {
        NSPasteboard *pb = NSPasteboard.generalPasteboard;
        [pb clearContents];
        NSData *data = [NSData dataWithBytes:png length:len];
        return [pb setData:data forType:NSPasteboardTypePNG] ? 0 : 1;
    }
}

// Creates a directory and its parents. `path` is UTF-8, not NUL-terminated. 0 on success.
int32_t redeye_ensure_dir(const uint8_t *path, size_t len) {
    @autoreleasepool {
        NSString *p = [[NSString alloc] initWithBytes:path length:len encoding:NSUTF8StringEncoding];
        if (!p) return 1;
        return [NSFileManager.defaultManager createDirectoryAtPath:p withIntermediateDirectories:YES
                                                        attributes:nil error:NULL] ? 0 : 1;
    }
}

void redeye_local_time(RedeyeStamp *out) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    out->year = (uint32_t)(tm.tm_year + 1900); out->month = (uint32_t)(tm.tm_mon + 1);
    out->day = (uint32_t)tm.tm_mday; out->hour = (uint32_t)tm.tm_hour;
    out->minute = (uint32_t)tm.tm_min; out->second = (uint32_t)tm.tm_sec;
}
