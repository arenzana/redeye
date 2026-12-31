// Scrolling capture on macOS: a thin frame around the area, which clicks and scrolling pass through,
// and a panel beside it that the core paints (src/scroll.blood). Both are left out of the frames
// taken meanwhile.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <QuartzCore/QuartzCore.h>
#include <string.h>
#include "../common/canvas_script.h"
NSColor *redeye_rgb(uint32_t hex);
NSString *redeye_T(const char *english);
void redeye_grab_without_self(int on);

@interface RedeyeFrameView : NSView
@end
@implementation RedeyeFrameView
- (void)drawRect:(NSRect)r {
    (void)r;
    NSBezierPath *p = [NSBezierPath bezierPathWithRect:NSInsetRect(self.bounds, 1, 1)];
    p.lineWidth = 2;
    [redeye_rgb(0xFF5A5F) setStroke];
    [p stroke];
}
@end

static NSPanel *g_frame, *g_side;
static NSView *g_view;
static double g_scale = 2;
static NSSize g_fixed;
static NSRect g_area, g_room;   // the area, and where on its display the panel may be
static RedeyeInput g_queue[64];
static int g_head, g_count;
static EventHotKeyRef g_esc;
static EventHandlerRef g_handler;

static void push(RedeyeInput in) {
    if (g_count && in.kind == IN_MOVE) {
        RedeyeInput *last = &g_queue[(g_head + g_count - 1) % 64];
        if (last->kind == IN_MOVE) { *last = in; return; }
    }
    if (g_count < 64) g_queue[(g_head + g_count++) % 64] = in;
}
static OSStatus on_esc(EventHandlerCallRef next, EventRef e, void *user) {
    (void)next; (void)e; (void)user;
    push((RedeyeInput){ .kind = IN_CLOSE });
    return noErr;
}

@interface RedeyeSideView : NSView
@end
@implementation RedeyeSideView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)send:(NSEvent *)e kind:(uint32_t)kind {
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    push((RedeyeInput){ .kind = kind, .x = p.x * g_scale, .y = p.y * g_scale });
}
- (void)mouseDown:(NSEvent *)e { [self send:e kind:IN_DOWN]; }
- (void)mouseDragged:(NSEvent *)e { [self send:e kind:IN_MOVE]; }
- (void)mouseUp:(NSEvent *)e { [self send:e kind:IN_UP]; }
- (void)mouseMoved:(NSEvent *)e { [self send:e kind:IN_MOVE]; }
- (void)mouseExited:(NSEvent *)e { (void)e; push((RedeyeInput){ .kind = IN_MOVE, .x = -1, .y = -1 }); }
@end

static NSPanel *panel(NSRect r) {
    NSPanel *p = [[NSPanel alloc] initWithContentRect:r styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                              backing:NSBackingStoreBuffered defer:NO];
    p.releasedWhenClosed = NO;
    p.opaque = NO;
    p.backgroundColor = NSColor.clearColor;
    p.level = NSStatusWindowLevel;
    p.hidesOnDeactivate = NO;
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
    return p;
}

// `x`..`h` is the area in points from the display's top left; see src/host.blood for the rest.
int32_t redeye_scroll_open(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t index,
                           uint32_t fw, uint32_t fh, uint32_t bw, uint32_t bh) {
    (void)bw; (void)bh;   // the panel may cover the area here, so the small bar is never needed
    g_head = g_count = 0;
    if (redeye_script_active()) { g_fixed = NSMakeSize(fw, fh); g_scale = 2; g_room = NSMakeRect(0, 0, 4000, 1000); return 1; }
    @autoreleasepool {
        CGDirectDisplayID ids[16];
        uint32_t n = 0;
        if (CGGetActiveDisplayList(16, ids, &n) != kCGErrorSuccess || index >= n) return 0;
        NSScreen *screen = nil;
        for (NSScreen *s in NSScreen.screens)
            if ([s.deviceDescription[@"NSScreenNumber"] unsignedIntValue] == ids[index]) screen = s;
        if (!screen) return 0;
        NSRect sf = screen.frame, vf = screen.visibleFrame;
        NSRect area = NSMakeRect(NSMinX(sf) + x, NSMaxY(sf) - y - h, w, h);
        g_frame = panel(NSInsetRect(area, -3, -3));
        g_frame.ignoresMouseEvents = YES;
        g_frame.contentView = [RedeyeFrameView new];

        // To the right of the area, else to its left, else over its right edge: it is not in the picture.
        const CGFloat gap = 14;
        g_area = area;
        g_room = NSInsetRect(vf, 8, 8);
        CGFloat ph = MIN((CGFloat)fh, g_room.size.height);
        CGFloat px = NSMaxX(area) + gap;
        if (px + fw + 8 > NSMaxX(vf)) px = NSMinX(area) - gap - fw;
        if (px < NSMinX(vf) + 8) px = MIN(NSMaxX(area), NSMaxX(vf)) - fw - 16;
        CGFloat py = MIN(MAX(NSMaxY(area) - ph, NSMinY(vf) + 8), NSMaxY(vf) - ph - 8);
        g_side = panel(NSMakeRect(px, py, fw, ph));
        g_side.hasShadow = YES;
        g_side.acceptsMouseMovedEvents = YES;
        RedeyeSideView *v = [[RedeyeSideView alloc] initWithFrame:NSMakeRect(0, 0, fw, ph)];
        CALayer *layer = [CALayer layer];
        layer.contentsGravity = kCAGravityTopLeft;
        layer.cornerRadius = 10;
        layer.masksToBounds = YES;
        layer.borderWidth = 1;
        layer.borderColor = redeye_rgb(0x3A3E46).CGColor;
        v.layer = layer;
        v.wantsLayer = YES;
        [v addTrackingArea:[[NSTrackingArea alloc] initWithRect:v.bounds
            options:NSTrackingInVisibleRect | NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways owner:v userInfo:nil]];
        g_side.contentView = v;
        g_view = v;
        g_scale = screen.backingScaleFactor;
        [g_frame orderFrontRegardless];
        [g_side orderFrontRegardless];

        // The app underneath keeps the keyboard, so Esc has to be a global key while this is open.
        EventTypeSpec spec = { kEventClassKeyboard, kEventHotKeyPressed };
        InstallApplicationEventHandler(&on_esc, 1, &spec, NULL, &g_handler);
        RegisterEventHotKey(kVK_Escape, 0, (EventHotKeyID){ 'RDsc', 2 }, GetApplicationEventTarget(), 0, &g_esc);
        redeye_grab_without_self(1);
        return 1;
    }
}

void redeye_scroll_size(uint32_t *w, uint32_t *h, double *scale) {
    @autoreleasepool {
        NSSize s = g_side ? g_view.bounds.size : g_fixed;
        *w = (uint32_t)(s.width * g_scale); *h = (uint32_t)(s.height * g_scale); *scale = g_scale;
    }
}

void redeye_scroll_grow(uint32_t h) {
    CGFloat ph = MIN((CGFloat)h, g_room.size.height);
    if (!g_side) { g_fixed.height = MAX(g_fixed.height, ph); return; }
    if (ph <= g_side.frame.size.height) return;
    @autoreleasepool {
        CGFloat py = MIN(MAX(NSMaxY(g_area) - ph, NSMinY(g_room)), NSMaxY(g_room) - ph);
        [g_side setFrame:NSMakeRect(g_side.frame.origin.x, py, g_side.frame.size.width, ph) display:NO];
    }
}

void redeye_scroll_present(const uint8_t *px, size_t len, uint32_t w, uint32_t h) {
    if ((size_t)w * h * 4 > len || !w || !h) return;
    redeye_script_picture(px, w, h);
    if (!g_side) return;
    @autoreleasepool {
        CFDataRef data = CFDataCreate(NULL, px, (CFIndex)w * h * 4);
        CGDataProviderRef prov = CGDataProviderCreateWithCFData(data);
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef im = CGImageCreate(w, h, 8, 32, (size_t)w * 4, cs, kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big,
                                      prov, NULL, false, kCGRenderingIntentDefault);
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        g_view.layer.contentsScale = g_scale;
        g_view.layer.contents = (__bridge id)im;
        [CATransaction commit];
        [CATransaction flush];
        CGImageRelease(im); CGColorSpaceRelease(cs); CGDataProviderRelease(prov); CFRelease(data);
    }
}

void redeye_scroll_event(RedeyeInput *ev, uint32_t wait_ms) {
    if (!g_side) { redeye_script_next(ev, g_scale); return; }
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:wait_ms / 1000.0];
    while (!g_count) {
        @autoreleasepool {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
    }
    memset(ev, 0, sizeof *ev);
    if (!g_count) return;
    *ev = g_queue[g_head];
    g_head = (g_head + 1) % 64;
    g_count--;
}

void redeye_scroll_hide(void) {}   // nothing of ours is in the frames

void redeye_scroll_close(void) {
    @autoreleasepool {
        redeye_grab_without_self(0);
        if (g_esc) UnregisterEventHotKey(g_esc);
        if (g_handler) RemoveEventHandler(g_handler);
        g_esc = NULL; g_handler = NULL;
        [g_frame orderOut:nil]; [g_side orderOut:nil];
        g_frame = nil; g_side = nil; g_view = nil;
    }
}

// Always possible here, but one at a time: two would each wait for the same Esc.
int redeye_only_one(const char *what);
int32_t redeye_tell(const uint8_t *text, size_t n);
int32_t redeye_scroll_ready(void) {
    static int held = -2;
    if (held >= 0) return 0;
    held = redeye_only_one("scroll");
    if (held != -1) return 0;
    static const char why[] = "Scrolling capture is already running";
    if (!redeye_tell((const uint8_t *)why, sizeof why - 1)) fprintf(stderr, "redeye: %s\n", redeye_T(@(why).UTF8String).UTF8String);
    return 1;
}
