// Scrolling capture on macOS: a thin frame around the area and a small bar with Done and Cancel. The
// frame lets clicks and scrolling through. Both windows are left out of the frames taken meanwhile.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#include <stdint.h>
NSString *redeye_T(const char *english);
#define T(s) redeye_T(s)
NSColor *redeye_rgb(uint32_t hex);
NSBitmapImageRep *redeye_snapshot_rep(NSView *v);
NSButton *redeye_ui_button(id target, SEL action, BOOL main);
void redeye_grab_without_self(int on);
#include <stdlib.h>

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

@interface RedeyeScrollBar : NSView
@end
@implementation RedeyeScrollBar
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)drawRect:(NSRect)r {
    (void)r;
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 0.5, 0.5) xRadius:10 yRadius:10];
    [redeye_rgb(0x17191C) setFill]; [p fill];
    [redeye_rgb(0x3A3E46) setStroke]; [p stroke];
}
@end

static int g_state;
@interface RedeyeScrollTarget : NSObject
@end
@implementation RedeyeScrollTarget
- (void)done:(id)s { (void)s; g_state = 1; }
- (void)cancel:(id)s { (void)s; g_state = 2; }
@end

static NSPanel *g_frame, *g_bar;
static NSTextField *g_note;
static RedeyeScrollTarget *g_target;
static EventHotKeyRef g_esc;
static EventHandlerRef g_handler;

static OSStatus on_esc(EventHandlerCallRef next, EventRef e, void *user) { (void)next; (void)e; (void)user; g_state = 2; return noErr; }

static NSPanel *panel(NSRect r) {
    NSPanel *p = [[NSPanel alloc] initWithContentRect:r styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                              backing:NSBackingStoreBuffered defer:NO];
    p.releasedWhenClosed = NO;
    p.opaque = NO;
    p.backgroundColor = NSColor.clearColor;
    p.level = NSStatusWindowLevel;
    p.hidesOnDeactivate = NO;
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
    p.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    return p;
}

// `x`..`h` is the area in points from the display's top left. 0 ok, 1 no such display.
int32_t redeye_scroll_open(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t index) {
    @autoreleasepool {
        CGDirectDisplayID ids[16];
        uint32_t n = 0;
        if (CGGetActiveDisplayList(16, ids, &n) != kCGErrorSuccess || index >= n) return 1;
        NSScreen *screen = nil;
        for (NSScreen *s in NSScreen.screens)
            if ([s.deviceDescription[@"NSScreenNumber"] unsignedIntValue] == ids[index]) screen = s;
        if (!screen) return 1;
        g_state = 0;
        NSRect sf = screen.frame;
        NSRect area = NSMakeRect(NSMinX(sf) + x, NSMaxY(sf) - y - h, w, h);
        g_frame = panel(NSInsetRect(area, -3, -3));
        g_frame.ignoresMouseEvents = YES;
        g_frame.contentView = [RedeyeFrameView new];

        if (!g_target) g_target = [RedeyeScrollTarget new];
        RedeyeScrollBar *root = [RedeyeScrollBar new];
        NSButton *done = redeye_ui_button(g_target, @selector(done:), YES), *cancel = redeye_ui_button(g_target, @selector(cancel:), NO);
        done.title = T("Done"); cancel.title = T("Cancel");
        NSString *start = T("Scroll slowly through the area"), *lost = T("Too fast: scroll back a little");
        NSFont *font = [NSFont systemFontOfSize:13];
        CGFloat tw = ceil(MAX([start sizeWithAttributes:@{ NSFontAttributeName: font }].width,
                              [lost sizeWithAttributes:@{ NSFontAttributeName: font }].width)) + 8;
        CGFloat dw = done.intrinsicContentSize.width - 12, cw = cancel.intrinsicContentSize.width - 12, H = 48;
        CGFloat W = 16 + tw + 12 + dw + 8 + cw + 10;
        g_note = [NSTextField labelWithString:start];
        g_note.font = font;
        g_note.textColor = redeye_rgb(0xE6E8EC);
        g_note.frame = NSMakeRect(16, 15, tw, 18);
        done.translatesAutoresizingMaskIntoConstraints = cancel.translatesAutoresizingMaskIntoConstraints = YES;
        done.frame = NSMakeRect(16 + tw + 12, 10, dw, 28);
        cancel.frame = NSMakeRect(16 + tw + 12 + dw + 8, 10, cw, 28);
        [root addSubview:g_note]; [root addSubview:done]; [root addSubview:cancel];

        // Under the area, else above it, else over its bottom edge.
        NSRect vf = screen.visibleFrame;
        CGFloat by = NSMinY(area) - H - 12;
        if (by < NSMinY(vf)) by = NSMaxY(area) + 12;
        if (by + H > NSMaxY(vf)) by = NSMinY(vf) + 16;
        CGFloat bx = MIN(MAX(NSMidX(area) - W / 2, NSMinX(vf) + 8), NSMaxX(vf) - W - 8);
        g_bar = panel(NSMakeRect(bx, by, W, H));
        g_bar.hasShadow = YES;
        g_bar.contentView = root;

        const char *shot = getenv("REDEYE_SCROLL_SNAPSHOT");
        if (shot) {
            NSBitmapImageRep *rep = redeye_snapshot_rep(root);
            [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(shot) atomically:YES];
        }
        if (getenv("REDEYE_ONBOARD_HIDDEN")) { g_state = 2; return 0; }
        [g_frame orderFrontRegardless];
        [g_bar orderFrontRegardless];

        // The app underneath keeps the keyboard, so Esc has to be a global key while this is open.
        EventTypeSpec spec = { kEventClassKeyboard, kEventHotKeyPressed };
        InstallApplicationEventHandler(&on_esc, 1, &spec, NULL, &g_handler);
        RegisterEventHotKey(kVK_Escape, 0, (EventHotKeyID){ 'RDsc', 2 }, GetApplicationEventTarget(), 0, &g_esc);
        redeye_grab_without_self(1);
        return 0;
    }
}

void redeye_scroll_show(uint32_t height, int32_t lost) {
    g_note.stringValue = lost ? T("Too fast: scroll back a little") : [NSString stringWithFormat:@"%u px", height];
    g_note.textColor = redeye_rgb(lost ? 0xFF8A8E : 0xE6E8EC);
}

int32_t redeye_scroll_poll(uint32_t wait_ms) {
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:wait_ms / 1000.0];
    while (!g_state) {
        @autoreleasepool {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
    }
    return g_state;
}

void redeye_scroll_close(void) {
    redeye_grab_without_self(0);
    if (g_esc) UnregisterEventHotKey(g_esc);
    if (g_handler) RemoveEventHandler(g_handler);
    g_esc = NULL; g_handler = NULL;
    [g_frame orderOut:nil]; [g_bar orderOut:nil];
    g_frame = nil; g_bar = nil; g_note = nil;
}
