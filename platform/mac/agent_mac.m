// What the agent commands need from macOS: the list of windows on screen, a capture of one
// window on its own, and display captures that leave named apps out of the picture.
#import <AppKit/AppKit.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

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

// The never-list entry that names this app, or nil. An app counts under the name it shows, which macOS
// translates ("Passwords" is "Contraseñas" in Spanish), and also under its file's name, its name in
// English and its bundle identifier. Upper and lower case are the same.
static NSString *never_entry(NSString *shown, pid_t pid) {
    if (!g_excluded.count) return nil;
    NSMutableArray<NSString *> *names = [NSMutableArray array];
    if (shown.length) [names addObject:shown];
    NSRunningApplication *a = pid > 0 ? [NSRunningApplication runningApplicationWithProcessIdentifier:pid] : nil;
    if (a.localizedName.length) [names addObject:a.localizedName];
    if (a.bundleIdentifier.length) [names addObject:a.bundleIdentifier];
    if (a.bundleURL) {
        [names addObject:a.bundleURL.lastPathComponent.stringByDeletingPathExtension];
        NSString *plain = [NSBundle bundleWithURL:a.bundleURL].infoDictionary[@"CFBundleName"];
        if ([plain isKindOfClass:NSString.class] && plain.length) [names addObject:plain];
    }
    for (NSString *want in g_excluded)
        for (NSString *n in names)
            if ([want caseInsensitiveCompare:n] == NSOrderedSame) return want;
    return nil;
}

int redeye_agent_command(void);
NSBundle *redeye_app(void);
int redeye_borrowed(void);   // request_mac.m: no picture for a command that would use the app's permission

int redeye_grab_has_exclusions(void) { return g_excluded.count > 0; }

// The corner previews hold earlier shots, so they are never in a new one, whoever takes it: a command
// with options and an agent's request run outside the app that shows them.
// The history and the mark-up editor show earlier shots too: an agent gets none of Redeye's windows.
static BOOL is_preview(NSString *title, pid_t pid) {
    BOOL agent = redeye_agent_command();
    if (!agent && ![title isEqualToString:@"Redeye Preview"]) return NO;
    NSRunningApplication *a = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    NSString *owner = a.bundleIdentifier, *mine = redeye_app().bundleIdentifier;
    if (owner) return [owner hasPrefix:@"org.arenzana.redeye"] || (mine ? [owner isEqualToString:mine] : !agent);
    return !agent || [a.executableURL.lastPathComponent isEqualToString:@"redeye"];   // the command has no identifier
}

// The windows on screen that no picture may show: previews, and those of the apps on the never list.
NSSet<NSNumber *> *redeye_kept_out(void) {
    NSMutableSet<NSNumber *> *ids = [NSMutableSet set];
    NSArray *all = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
    for (NSDictionary *i in all) {
        pid_t pid = [i[(id)kCGWindowOwnerPID] intValue];
        if (is_preview(i[(id)kCGWindowName], pid) || never_entry(i[(id)kCGWindowOwnerName], pid)) [ids addObject:i[(id)kCGWindowNumber]];
    }
    return ids;
}

// 1 when a preview is on screen inside this rect (points).
int redeye_preview_in(int64_t x, int64_t y, int64_t w, int64_t h) {
    @autoreleasepool {
        CGRect want = CGRectMake((CGFloat)x, (CGFloat)y, (CGFloat)w, (CGFloat)h), r;
        NSArray *all = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
        for (NSDictionary *i in all) {
            if (!is_preview(i[(id)kCGWindowName], [i[(id)kCGWindowOwnerPID] intValue])) continue;
            if (CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)i[(id)kCGWindowBounds], &r) && CGRectIntersectsRect(r, want)) return 1;
        }
        return 0;
    }
}

static SCShareableContent *shareable(void) API_AVAILABLE(macos(14.0)) {
    if (redeye_borrowed()) return nil;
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
    __block id got = nil;   // owned by the block, so that an answer after the time is up is let go
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [SCScreenshotManager captureImageWithFilter:filter configuration:cfg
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
    memset(buf, 0, pw * ph * 4);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(buf, pw, ph, 8, pw * 4, cs,
                                             kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGContextDrawImage(ctx, CGRectMake(0, 0, pw, ph), img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    *out_w = (uint32_t)pw; *out_h = (uint32_t)ph;
    return 0;
}

// While scrolling capture runs, its frame and its bar stay out of the picture. The filter is kept,
// because looking up everything on screen again for each frame would be slow.
static int g_without_self;
static SCContentFilter *g_self_filter;
static CGRect g_self_display;
void redeye_grab_without_self(int on) { g_without_self = on; g_self_filter = nil; }
int redeye_grab_is_without_self(void) { return g_without_self; }

// A rect of a display, in points, with the excluded apps' windows left out. Same codes as
// redeye_grab; 5 means the rect is not on a display.
int32_t redeye_grab_filtered(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                             uint32_t *out_w, uint32_t *out_h) {
    if (@available(macOS 14.0, *)) {
        @autoreleasepool {
            CGRect want = CGRectMake((CGFloat)x, (CGFloat)y, (CGFloat)w, (CGFloat)h);
            SCContentFilter *filter = g_without_self ? g_self_filter : nil;
            CGRect on = g_self_display;
            if (!filter) {
                SCShareableContent *c = shareable();
                if (!c) return 2;
                SCDisplay *display = nil;
                for (SCDisplay *d in c.displays)
                    if (CGRectContainsPoint(d.frame, CGPointMake(CGRectGetMidX(want), CGRectGetMidY(want)))) display = d;
                if (!display) return 5;
                on = display.frame;
                if (g_without_self) {
                    NSMutableArray<SCWindow *> *own = [NSMutableArray array];
                    for (SCWindow *win in c.windows)
                        if (win.owningApplication.processID == getpid() || is_preview(win.title, win.owningApplication.processID)) [own addObject:win];
                    filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:own];
                    g_self_filter = filter;
                    g_self_display = on;
                } else {
                    NSMutableArray<SCRunningApplication *> *out = [NSMutableArray array];
                    for (SCRunningApplication *a in c.applications)
                        if (never_entry(a.applicationName, a.processID)) [out addObject:a];
                    // A copy of Redeye with previews is left out too, except for its other windows.
                    NSMutableArray<SCWindow *> *keep = [NSMutableArray array];
                    NSMutableSet<NSNumber *> *showing = [NSMutableSet set];
                    for (SCWindow *win in c.windows) {
                        SCRunningApplication *a = win.owningApplication;
                        if (!a || [out containsObject:a] || !is_preview(win.title, a.processID)) continue;
                        [showing addObject:@(a.processID)];
                    }
                    for (SCWindow *win in c.windows)
                        if ([showing containsObject:@(win.owningApplication.processID)] && !is_preview(win.title, win.owningApplication.processID)) [keep addObject:win];
                    for (SCRunningApplication *a in c.applications)
                        if ([showing containsObject:@(a.processID)]) [out addObject:a];
                    filter = [[SCContentFilter alloc] initWithDisplay:display excludingApplications:out exceptingWindows:keep];
                }
            }
            CGFloat k = filter.pointPixelScale > 0 ? filter.pointPixelScale : 1;
            SCStreamConfiguration *cfg = [SCStreamConfiguration new];
            cfg.showsCursor = NO;
            cfg.sourceRect = CGRectOffset(want, -on.origin.x, -on.origin.y);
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
int64_t redeye_window_list(uint8_t *out, size_t cap, int32_t titles) {
    if (redeye_borrowed()) return 0;
    (void)titles;   // the core leaves them out when they are not for the agent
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
            // An app on the never list goes by its name there, so that the core recognizes it.
            NSString *owner = never_entry(w[(id)kCGWindowOwnerName], [w[(id)kCGWindowOwnerPID] intValue]) ?: w[(id)kCGWindowOwnerName];
            [text appendFormat:@"%u\t%@\t%@\t%ld\t%ld\t%ld\t%ld\n", [w[(id)kCGWindowNumber] unsignedIntValue],
                clean(owner), clean(w[(id)kCGWindowName]),
                (long)r.origin.x, (long)r.origin.y, (long)r.size.width, (long)r.size.height];
        }
        NSData *d = [text dataUsingEncoding:NSUTF8StringEncoding];
        if (d.length > cap) return -1;
        memcpy(out, d.bytes, d.length);
        return (int64_t)d.length;
    }
}
