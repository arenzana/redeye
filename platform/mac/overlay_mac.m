// The capture overlay on macOS: one borderless window over the display, showing the frame that was
// captured before it opened. It draws what the core tells it to and reports raw input; the rules
// (what a drag, a click or a key means) live in src/selection.blood.
#import <AppKit/AppKit.h>
NSString *redeye_T(const char *english);
#define T(s) redeye_T(s)

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct { uint32_t kind, key; double x, y; } RedeyeEvent;
enum { EV_NONE = 0, EV_DOWN = 1, EV_DRAG = 2, EV_UP = 3, EV_MOVE = 4, EV_KEY = 5 };
enum { KEY_ESCAPE = 1, KEY_SPACE = 2 };

int32_t redeye_ensure_dir(const uint8_t *path, size_t len);

static NSString *g_note;
// Shown at the top of the next overlay. Empty for an ordinary shot.
void redeye_overlay_note(const uint8_t *text, size_t n) {
    @autoreleasepool {
        g_note = n ? [[NSString alloc] initWithBytes:text length:n encoding:NSUTF8StringEncoding] : nil;
    }
}

static const CGFloat kLoupe = 132.0, kZoom = 8.0;

int redeye_request_active(void);
void redeye_request_draw(NSRect bounds, NSPoint pointer, BOOL loupe_right);
void redeye_request_mark_seen(void);

@interface RedeyeOverlayWindow : NSWindow
@end
@implementation RedeyeOverlayWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

@interface RedeyeOverlayView : NSView
@property(nonatomic) CGImageRef frame0;
@property(nonatomic) NSRect hole;      // selection or hovered window; empty for none
@property(nonatomic) NSPoint cursor;   // x < 0 hides the loupe
@property(nonatomic) NSInteger labelW;
@property(nonatomic) NSInteger labelH;
@end

@implementation RedeyeOverlayView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }

- (void)drawFrame:(CGContextRef)ctx {
    NSRect b = self.bounds;
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, 0, b.size.height);
    CGContextScaleCTM(ctx, 1, -1);
    CGContextDrawImage(ctx, CGRectMake(0, 0, b.size.width, b.size.height), self.frame0);
    CGContextRestoreGState(ctx);
}

- (void)drawChip:(NSString *)text at:(NSPoint)p {
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular],
        NSForegroundColorAttributeName: NSColor.whiteColor,
    };
    NSSize sz = [text sizeWithAttributes:attrs];
    NSRect box = NSMakeRect(p.x, p.y, sz.width + 18, sz.height + 10);
    NSRect b = self.bounds;
    if (NSMaxX(box) > NSMaxX(b) - 4) box.origin.x = NSMaxX(b) - 4 - box.size.width;
    if (box.origin.x < 4) box.origin.x = 4;
    if (box.origin.y < 4) box.origin.y = 4;
    if (NSMaxY(box) > NSMaxY(b) - 4) box.origin.y = NSMaxY(b) - 4 - box.size.height;
    [[NSColor colorWithSRGBRed:0.063 green:0.067 blue:0.078 alpha:1] setFill];
    [[NSBezierPath bezierPathWithRoundedRect:box xRadius:4 yRadius:4] fill];
    [text drawAtPoint:NSMakePoint(box.origin.x + 9, box.origin.y + 5) withAttributes:attrs];
}

- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    CGContextRef ctx = NSGraphicsContext.currentContext.CGContext;
    NSRect b = self.bounds;
    if (self.frame0) [self drawFrame:ctx];

    // Dim everything outside the selection.
    NSBezierPath *dim = [NSBezierPath bezierPathWithRect:b];
    BOOL hasHole = self.hole.size.width > 0 && self.hole.size.height > 0;
    if (hasHole) {
        [dim appendBezierPathWithRect:self.hole];
        dim.windingRule = NSWindingRuleEvenOdd;
    }
    [[NSColor colorWithSRGBRed:0.031 green:0.035 blue:0.043 alpha:(hasHole ? 0.6 : 0.3)] setFill];
    [dim fill];

    NSColor *red = [NSColor colorWithSRGBRed:1.0 green:0.353 blue:0.373 alpha:1];
    if (hasHole) {
        [red setStroke];
        NSBezierPath *edge = [NSBezierPath bezierPathWithRect:NSInsetRect(self.hole, -0.75, -0.75)];
        edge.lineWidth = 1.5;
        [edge stroke];
        NSString *size = [NSString stringWithFormat:@"%ld × %ld", (long)self.labelW, (long)self.labelH];
        [self drawChip:size at:NSMakePoint(self.hole.origin.x, self.hole.origin.y - 30)];
    }

    // Loupe: the frame around the cursor, eight times larger, unsmoothed.
    if (self.cursor.x >= 0 && self.frame0) {
        NSPoint c = self.cursor;
        CGFloat lx = c.x + 24, ly = c.y + 24;
        if (lx + kLoupe > NSMaxX(b) - 8) lx = c.x - 24 - kLoupe;
        if (ly + kLoupe + 34 > NSMaxY(b) - 8) ly = c.y - 24 - kLoupe - 34;
        NSRect circle = NSMakeRect(lx, ly, kLoupe, kLoupe);
        CGContextSaveGState(ctx);
        [[NSBezierPath bezierPathWithOvalInRect:circle] addClip];
        CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
        CGContextTranslateCTM(ctx, NSMidX(circle), NSMidY(circle));
        CGContextScaleCTM(ctx, kZoom, kZoom);
        CGContextTranslateCTM(ctx, -c.x, -c.y);
        [self drawFrame:ctx];
        CGContextRestoreGState(ctx);
        [NSColor.whiteColor setStroke];
        NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:circle];
        ring.lineWidth = 2;
        [ring stroke];
        [red setStroke];
        NSBezierPath *px = [NSBezierPath bezierPathWithRect:
            NSMakeRect(NSMidX(circle) - kZoom / 2, NSMidY(circle) - kZoom / 2, kZoom, kZoom)];
        px.lineWidth = 1.5;
        [px stroke];
        [self drawChip:[NSString stringWithFormat:@"%ld, %ld", (long)c.x, (long)c.y]
                    at:NSMakePoint(lx, ly + kLoupe + 8)];
    }

    // An agent asked for this shot: say who, what and why, next to the pointer.
    if (redeye_request_active() && self.window) {
        NSPoint m = [self convertPoint:self.window.mouseLocationOutsideOfEventStream fromView:nil];
        BOOL loupeRight = m.x + 24 + kLoupe <= NSMaxX(b) - 8;
        redeye_request_draw(b, m, loupeRight);
        redeye_request_mark_seen();
    }

    // What this pick is for, when it is not an ordinary shot.
    if (g_note.length) {
        NSDictionary *na = @{ NSFontAttributeName: [NSFont systemFontOfSize:15 weight:NSFontWeightSemibold],
                              NSForegroundColorAttributeName: NSColor.whiteColor };
        NSSize ns = [g_note sizeWithAttributes:na];
        NSRect box = NSMakeRect(NSMidX(b) - (ns.width + 56) / 2, 52, ns.width + 56, ns.height + 22);
        [[NSColor colorWithSRGBRed:0.063 green:0.067 blue:0.078 alpha:1] setFill];
        [[NSBezierPath bezierPathWithRoundedRect:box xRadius:9 yRadius:9] fill];
        [red setFill];
        NSRectFill(NSMakeRect(box.origin.x + 18, NSMidY(box) - 4, 8, 8));
        [g_note drawAtPoint:NSMakePoint(box.origin.x + 36, box.origin.y + 11) withAttributes:na];
    }

    // Key hints.
    NSString *hint = T("Drag an area     Click a window     Space  whole screen     Esc or right click  cancel");
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:13],
        NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.835 green:0.843 blue:0.863 alpha:1],
    };
    NSSize hs = [hint sizeWithAttributes:attrs];
    NSRect bar = NSMakeRect(NSMidX(b) - hs.width / 2 - 18, NSMaxY(b) - 28 - hs.height - 20, hs.width + 36, hs.height + 20);
    [[NSColor colorWithSRGBRed:0.063 green:0.067 blue:0.078 alpha:1] setFill];
    [[NSBezierPath bezierPathWithRoundedRect:bar xRadius:8 yRadius:8] fill];
    [hint drawAtPoint:NSMakePoint(bar.origin.x + 18, bar.origin.y + 10) withAttributes:attrs];
}
@end

static RedeyeOverlayWindow *g_window;
static RedeyeOverlayView *g_view;
static CGImageRef g_image;
static int g_script_step;

static NSScreen *screen_for(uint32_t index) {
    CGDirectDisplayID ids[16];
    uint32_t n = 0;
    if (CGGetActiveDisplayList(16, ids, &n) != kCGErrorSuccess || index >= n) return nil;
    for (NSScreen *s in NSScreen.screens) {
        NSNumber *num = s.deviceDescription[@"NSScreenNumber"];
        if (num && num.unsignedIntValue == ids[index]) return s;
    }
    return nil;
}

// Index (in the active display list) of the display under the mouse pointer.
uint32_t redeye_cursor_display(void) {
    @autoreleasepool {
        CGEventRef e = CGEventCreate(NULL);
        CGPoint p = CGEventGetLocation(e);
        CFRelease(e);
        CGDirectDisplayID ids[16];
        uint32_t n = 0;
        if (CGGetActiveDisplayList(16, ids, &n) != kCGErrorSuccess) return 0;
        for (uint32_t i = 0; i < n; i++) {
            if (CGRectContainsPoint(CGDisplayBounds(ids[i]), p)) return i;
        }
        return 0;
    }
}

// On-screen application windows, front to back, as x,y,w,h in points relative to display `index`.
// Returns how many windows were written (at most cap / 4).
int32_t redeye_windows(int64_t *out, size_t cap, uint32_t index) {
    @autoreleasepool {
        CGDirectDisplayID ids[16];
        uint32_t n = 0;
        if (CGGetActiveDisplayList(16, ids, &n) != kCGErrorSuccess || index >= n) return 0;
        CGRect db = CGDisplayBounds(ids[index]);
        CFArrayRef list = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
        if (!list) return 0;
        pid_t self_pid = getpid();
        int32_t count = 0;
        for (CFIndex i = 0; i < CFArrayGetCount(list) && (size_t)(count + 1) * 4 <= cap; i++) {
            NSDictionary *info = (__bridge NSDictionary *)CFArrayGetValueAtIndex(list, i);
            NSNumber *layer = info[(__bridge NSString *)kCGWindowLayer];
            NSNumber *pid = info[(__bridge NSString *)kCGWindowOwnerPID];
            NSNumber *alpha = info[(__bridge NSString *)kCGWindowAlpha];
            if (!layer || layer.intValue != 0 || !pid || pid.intValue == self_pid) continue;
            if (alpha && alpha.doubleValue <= 0.01) continue;
            CGRect r = CGRectZero;
            CFDictionaryRef bd = (__bridge CFDictionaryRef)info[(__bridge NSString *)kCGWindowBounds];
            if (!bd || !CGRectMakeWithDictionaryRepresentation(bd, &r)) continue;
            if (r.size.width < 40 || r.size.height < 40 || !CGRectIntersectsRect(r, db)) continue;
            out[count * 4 + 0] = (int64_t)(r.origin.x - db.origin.x);
            out[count * 4 + 1] = (int64_t)(r.origin.y - db.origin.y);
            out[count * 4 + 2] = (int64_t)r.size.width;
            out[count * 4 + 3] = (int64_t)r.size.height;
            count++;
        }
        CFRelease(list);
        return count;
    }
}

// One pick, and one scrolling capture, at a time in this home folder, whichever copy of Redeye it is
// in. The lock goes with the process, so a crash never leaves it behind. -1 when it is taken.
int redeye_only_one(const char *what) {
    const char *home = getenv("HOME");
    char path[1200];
    snprintf(path, sizeof path, "%s/.local/state/redeye", home ? home : "/tmp");
    redeye_ensure_dir((const uint8_t *)path, strlen(path));
    snprintf(path + strlen(path), sizeof path - strlen(path), "/%s.lock", what);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -2;   // no place for it: better to go on than to refuse
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
    int taken = errno == EWOULDBLOCK;
    close(fd);
    return taken ? -1 : -2;
}
static int g_only = -2;
static void unmap(void *info, const void *data, size_t size) { (void)info; munmap((void *)data, size); }
int redeye_overlay_is_open(void) { return g_window != nil; }

// Opens the overlay on display `index`, showing the given RGBA frame. 0 ok, 1 no such display,
// 2 not on the main thread, 3 bad frame, 4 another one is open.
int32_t redeye_overlay_open(const uint8_t *rgba, size_t len, uint32_t pw, uint32_t ph, uint32_t index) {
    if (!NSThread.isMainThread) return 2;
    if ((size_t)pw * ph * 4 > len || pw == 0 || ph == 0) return 3;
    @autoreleasepool {
        NSScreen *screen = screen_for(index);
        if (!screen) return 1;
        if (g_window) return 4;
        int only = redeye_only_one("pick");
        if (only == -1) return 4;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];

        // Mapped rather than allocated: a whole screen is tens of megabytes, and macOS keeps freed
        // blocks of that size in the process. Unmapped, they are gone at once.
        size_t size = (size_t)pw * ph * 4;
        void *copy = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (copy == MAP_FAILED) { if (only >= 0) close(only); return 3; }
        memcpy(copy, rgba, size);
        CGDataProviderRef prov = CGDataProviderCreateWithData(NULL, copy, size, unmap);
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        g_image = CGImageCreate(pw, ph, 8, 32, (size_t)pw * 4, cs,
                                kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big,
                                prov, NULL, false, kCGRenderingIntentDefault);
        CGColorSpaceRelease(cs); CGDataProviderRelease(prov);
        if (!g_image) { if (only >= 0) close(only); return 3; }
        g_only = only;

        g_window = [[RedeyeOverlayWindow alloc] initWithContentRect:screen.frame
                                                          styleMask:NSWindowStyleMaskBorderless
                                                            backing:NSBackingStoreBuffered defer:NO];
        g_window.releasedWhenClosed = NO;
        g_window.level = CGShieldingWindowLevel();
        g_window.opaque = YES;
        g_window.hasShadow = NO;
        g_window.acceptsMouseMovedEvents = YES;
        g_window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces
                                    | NSWindowCollectionBehaviorFullScreenAuxiliary;
        g_view = [[RedeyeOverlayView alloc] initWithFrame:NSMakeRect(0, 0, screen.frame.size.width, screen.frame.size.height)];
        g_view.frame0 = g_image;
        g_view.cursor = NSMakePoint(-1, -1);
        g_window.contentView = g_view;
        [g_window setFrame:screen.frame display:YES];
        [g_window makeKeyAndOrderFront:nil];
        [g_window makeFirstResponder:g_view];
        [NSApp activateIgnoringOtherApps:YES];
        [[NSCursor crosshairCursor] set];
        g_script_step = 0;
    }
    return 0;
}

static void pump(NSTimeInterval seconds) {
    @autoreleasepool {
        NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
        for (;;) {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until
                                               inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
    }
}

// REDEYE_SELFTEST=drag|click|esc|space replays fixed input so the overlay can be exercised unattended.
static int scripted(RedeyeEvent *ev) {
    const char *mode = getenv("REDEYE_SELFTEST");
    if (!mode) return 0;
    pump(0.15);
    int i = g_script_step++;
    memset(ev, 0, sizeof *ev);
    if (strcmp(mode, "drag") == 0) {
        static const RedeyeEvent seq[] = {
            {EV_MOVE, 0, 90, 90}, {EV_DOWN, 0, 100, 100}, {EV_DRAG, 0, 260, 180},
            {EV_DRAG, 0, 420, 300}, {EV_UP, 0, 420, 300},
        };
        *ev = seq[i < 5 ? i : 4];
    } else if (strcmp(mode, "click") == 0) {
        static const RedeyeEvent seq[] = { {EV_MOVE, 0, 300, 300}, {EV_DOWN, 0, 300, 300}, {EV_UP, 0, 300, 300}, {EV_KEY, KEY_ESCAPE, 0, 0} };
        *ev = seq[i < 3 ? i : 3];
    } else if (strcmp(mode, "space") == 0) {
        if (i == 0) { ev->kind = EV_MOVE; ev->x = 200; ev->y = 200; }
        else { ev->kind = EV_KEY; ev->key = KEY_SPACE; }
    } else {
        if (i == 0) { ev->kind = EV_MOVE; ev->x = 200; ev->y = 200; }
        else { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; }
    }
    return 1;
}

// Blocks until the next input the core cares about.
void redeye_overlay_event(RedeyeEvent *ev) {
    if (scripted(ev)) return;
    for (;;) {
        @autoreleasepool {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:NSDate.distantFuture
                                               inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) continue;
            NSEventType t = e.type;
            memset(ev, 0, sizeof *ev);
            if (t == NSEventTypeKeyDown) {
                if (e.keyCode == 53) { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; return; }
                if (e.keyCode == 49) { ev->kind = EV_KEY; ev->key = KEY_SPACE; return; }
                continue;   // swallow other keys: nothing behind the overlay should receive them
            }
            // A right click cancels too, so the overlay can always be left with the mouse alone.
            if (t == NSEventTypeRightMouseDown) { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; return; }
            if (t == NSEventTypeLeftMouseDown || t == NSEventTypeLeftMouseDragged ||
                t == NSEventTypeLeftMouseUp || t == NSEventTypeMouseMoved) {
                NSPoint p = [g_view convertPoint:e.locationInWindow fromView:nil];
                ev->x = p.x; ev->y = p.y;
                ev->kind = t == NSEventTypeLeftMouseDown ? EV_DOWN
                         : t == NSEventTypeLeftMouseDragged ? EV_DRAG
                         : t == NSEventTypeLeftMouseUp ? EV_UP : EV_MOVE;
                [[NSCursor crosshairCursor] set];
                return;
            }
            [NSApp sendEvent:e];
        }
    }
}

// Redraws with a selection (w of 0 for none), the pointer position (x < 0 hides the loupe) and the
// size in pixels to print beside the selection.
void redeye_overlay_show(int64_t x, int64_t y, int64_t w, int64_t h, double cx, double cy,
                         int64_t label_w, int64_t label_h) {
    @autoreleasepool {
        if (!g_view) return;
        g_view.hole = NSMakeRect((CGFloat)x, (CGFloat)y, (CGFloat)w, (CGFloat)h);
        g_view.cursor = NSMakePoint(cx, cy);
        g_view.labelW = (NSInteger)label_w;
        g_view.labelH = (NSInteger)label_h;
        [g_view setNeedsDisplay:YES];
        [g_view displayIfNeeded];
    }
}

void redeye_overlay_close(void) {
    if (!g_window) return;
    if (g_only >= 0) close(g_only);
    g_only = -2;
    @autoreleasepool {
        [g_window orderOut:nil];
        [g_window close];
        pump(0.05);
        g_view.frame0 = NULL;
        g_view = nil;
        g_window = nil;
        if (g_image) { CGImageRelease(g_image); g_image = NULL; }
    }
}
