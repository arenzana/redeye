// The canvas on macOS: a window that shows whatever picture the core paints and reports input to it.
// The mark-up editor uses it as a normal window, the history bar as a panel at the top of the screen.
// What the input means is decided in src/markup.blood and src/history.blood.
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#import <ImageIO/ImageIO.h>
#import <AppKit/AppKit.h>
#import <CoreText/CoreText.h>
#import <QuartzCore/QuartzCore.h>
#include <string.h>
#include "../common/canvas_script.h"
NSString *redeye_T(const char *english);
void redeye_thumb_hide(int32_t on);
const char *redeye_tr(const char *english);
NSData *redeye_thumb_data(void);

enum { CANVAS_WINDOW = 1, CANVAS_BAR = 2 };
enum { K_ESC = 1, K_ENTER = 3, K_BACK = 4, K_DEL = 5, K_LEFT = 6, K_RIGHT = 7, K_UP = 8, K_DOWN = 9 };

static NSWindow *g_win;
static NSView *g_view;
static double g_scale = 2;
static NSSize g_fixed;                 // the size when a script runs and there is no window
static RedeyeInput g_queue[128];
static int g_head, g_count;
static NSEvent *g_press;               // the last mouse event, which a drag out has to start from
static int g_dragging, g_dropped;

static void push(RedeyeInput in) {
    // Only the newest position matters, so a slow repaint never falls behind the pointer.
    if (g_count && (in.kind == IN_MOVE || in.kind == IN_DRAG || in.kind == IN_SIZE)) {
        RedeyeInput *last = &g_queue[(g_head + g_count - 1) % 128];
        if (last->kind == in.kind) { *last = in; return; }
    }
    if (g_count == 128) return;
    g_queue[(g_head + g_count++) % 128] = in;
}
static void push_kind(uint32_t kind) { push((RedeyeInput){ .kind = kind }); }

@interface RedeyeCanvasPanel : NSPanel
@end
@implementation RedeyeCanvasPanel
- (BOOL)canBecomeKeyWindow { return YES; }
@end

@interface RedeyeCanvasView : NSView <NSTextInputClient, NSDraggingSource, NSWindowDelegate>
@property(copy) NSString *marked;
@end
@implementation RedeyeCanvasView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }

- (void)mouse:(NSEvent *)e kind:(uint32_t)kind {
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    g_press = e;
    push((RedeyeInput){ .kind = kind, .x = p.x * g_scale, .y = p.y * g_scale });
}
- (void)mouseDown:(NSEvent *)e { [self mouse:e kind:IN_DOWN]; }
- (void)mouseDragged:(NSEvent *)e { [self mouse:e kind:IN_DRAG]; }
- (void)mouseUp:(NSEvent *)e { [self mouse:e kind:IN_UP]; }
- (void)mouseMoved:(NSEvent *)e { [self mouse:e kind:IN_MOVE]; }
- (void)scrollWheel:(NSEvent *)e {
    // A mouse wheel only turns one way; let it move the bar sideways too.
    double d = fabs(e.scrollingDeltaX) > fabs(e.scrollingDeltaY) ? e.scrollingDeltaX : e.scrollingDeltaY;
    if (!e.hasPreciseScrollingDeltas) d *= 40;
    if (d != 0) push((RedeyeInput){ .kind = IN_WHEEL, .x = -d * g_scale });
}

- (void)keyDown:(NSEvent *)e {
    if (self.marked.length) { [self interpretKeyEvents:@[e]]; return; }
    uint32_t mods = 0;
    if (e.modifierFlags & NSEventModifierFlagCommand) mods |= 1;
    if (e.modifierFlags & NSEventModifierFlagShift) mods |= 2;
    if (e.modifierFlags & NSEventModifierFlagOption) mods |= 4;
    uint32_t key = 0;
    switch (e.keyCode) {
        case 53: key = K_ESC; break;
        case 36: case 76: key = K_ENTER; break;
        case 51: key = K_BACK; break;
        case 117: key = K_DEL; break;
        case 123: key = K_LEFT; break;
        case 124: key = K_RIGHT; break;
        case 125: key = K_DOWN; break;
        case 126: key = K_UP; break;
    }
    if (key) { push((RedeyeInput){ .kind = IN_KEY, .key = key, .mods = mods }); return; }
    if (mods & 1) {
        NSString *c = e.charactersIgnoringModifiers.lowercaseString;
        if (c.length) push((RedeyeInput){ .kind = IN_KEY, .mods = mods, .ch = [c characterAtIndex:0] });
        return;
    }
    [self interpretKeyEvents:@[e]];
}
// Cmd+W and Cmd+Q would otherwise do nothing: this process has no menu bar.
- (BOOL)performKeyEquivalent:(NSEvent *)e {
    if (!(e.modifierFlags & NSEventModifierFlagCommand)) return NO;
    NSString *c = e.charactersIgnoringModifiers.lowercaseString;
    if ([c isEqualToString:@"w"] || [c isEqualToString:@"q"]) push_kind(IN_CLOSE);
    else [self keyDown:e];
    return YES;
}

// Typed text, after dead keys and input methods.
- (void)insertText:(id)s replacementRange:(NSRange)r {
    (void)r;
    self.marked = nil;
    NSString *t = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
    NSData *d = [t dataUsingEncoding:NSUTF32LittleEndianStringEncoding];
    const uint32_t *u = d.bytes;
    for (NSUInteger i = 0; i < d.length / 4; i++)
        if (u[i] >= 32 && u[i] != 127) push((RedeyeInput){ .kind = IN_TEXT, .ch = u[i] });
}
- (void)doCommandBySelector:(SEL)s { (void)s; }
- (void)setMarkedText:(id)s selectedRange:(NSRange)a replacementRange:(NSRange)b {
    (void)a; (void)b;
    self.marked = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
}
- (void)unmarkText { self.marked = nil; }
- (NSRange)selectedRange { return NSMakeRange(0, 0); }
- (NSRange)markedRange { return self.marked.length ? NSMakeRange(0, self.marked.length) : NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return self.marked.length > 0; }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a { (void)r; (void)a; return nil; }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return 0; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r; (void)a;
    NSPoint p = NSEvent.mouseLocation;
    return NSMakeRect(p.x, p.y, 1, 20);
}

- (BOOL)windowShouldClose:(NSWindow *)w { (void)w; push_kind(IN_CLOSE); return NO; }
- (void)windowDidResize:(NSNotification *)n { (void)n; push_kind(IN_SIZE); }
- (void)windowDidChangeBackingProperties:(NSNotification *)n { (void)n; push_kind(IN_SIZE); }
- (void)windowDidResignKey:(NSNotification *)n {
    (void)n;
    if ([g_win isKindOfClass:RedeyeCanvasPanel.class] && !g_dragging) push_kind(IN_CLOSE);
}

- (NSDragOperation)draggingSession:(NSDraggingSession *)s sourceOperationMaskForDraggingContext:(NSDraggingContext)c {
    (void)s; (void)c; return NSDragOperationCopy;
}
- (void)draggingSession:(NSDraggingSession *)s endedAtPoint:(NSPoint)p operation:(NSDragOperation)op {
    (void)s; (void)p;
    g_dropped = op != NSDragOperationNone;
    g_dragging = 0;
}
@end

// Opens the window. `w` and `h` are points; a bar is as wide as the display. 0 ok, 2 wrong thread.
int32_t redeye_canvas_open(uint32_t kind, const uint8_t *title, size_t n, uint32_t w, uint32_t h) {
    if (!NSThread.isMainThread) return 2;
    @autoreleasepool {
        g_head = g_count = 0;
        if (redeye_script_active()) {
            g_fixed = NSMakeSize(w ? w : 1280, h);
            return 0;
        }
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:kind == CANVAS_WINDOW ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        NSScreen *screen = NSScreen.mainScreen;
        for (NSScreen *s in NSScreen.screens) if (NSMouseInRect(NSEvent.mouseLocation, s.frame, NO)) screen = s;
        NSRect vf = screen.visibleFrame;
        if (kind == CANVAS_BAR) {
            NSRect r = NSMakeRect(NSMinX(vf), NSMaxY(vf) - h, vf.size.width, h);
            // A panel that takes the keyboard without bringing Redeye forward, so the app underneath
            // is still in front when the bar closes.
            g_win = [[RedeyeCanvasPanel alloc] initWithContentRect:r
                        styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                          backing:NSBackingStoreBuffered defer:NO];
            g_win.level = NSStatusWindowLevel;
            ((NSPanel *)g_win).hidesOnDeactivate = NO;
            g_win.hasShadow = YES;
            g_win.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
        } else {
            CGFloat ww = MIN((CGFloat)w, vf.size.width - 40), wh = MIN((CGFloat)h, vf.size.height - 60);
            g_win = [[NSWindow alloc] initWithContentRect:NSMakeRect(NSMidX(vf) - ww / 2, NSMidY(vf) - wh / 2, ww, wh)
                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                          backing:NSBackingStoreBuffered defer:NO];
            g_win.contentMinSize = NSMakeSize(MIN(900, ww), MIN(420, wh));
            g_win.title = [[NSString alloc] initWithBytes:title length:n encoding:NSUTF8StringEncoding] ?: @"Redeye";
        }
        g_win.releasedWhenClosed = NO;
        g_win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        g_win.backgroundColor = [NSColor colorWithSRGBRed:0x10 / 255.0 green:0x11 / 255.0 blue:0x14 / 255.0 alpha:1];
        g_win.acceptsMouseMovedEvents = YES;
        [g_win disableCursorRects];
        RedeyeCanvasView *v = [[RedeyeCanvasView alloc] initWithFrame:g_win.contentLayoutRect];
        CALayer *layer = [CALayer layer];
        layer.contentsGravity = kCAGravityTopLeft;
        layer.geometryFlipped = NO;
        v.layer = layer;
        v.wantsLayer = YES;
        g_view = v;
        g_win.contentView = v;
        g_win.delegate = v;
        [g_win makeFirstResponder:v];
        if (kind == CANVAS_WINDOW) [NSApp activateIgnoringOtherApps:YES];
        [g_win makeKeyAndOrderFront:nil];
        [g_win orderFrontRegardless];
    }
    return 0;
}

// The picture the window needs, in pixels, and the pixels per point.
void redeye_canvas_size(uint32_t *w, uint32_t *h, double *scale) {
    @autoreleasepool {
        NSSize s = g_win ? g_view.bounds.size : g_fixed;
        g_scale = g_win ? g_win.backingScaleFactor : 2;
        *w = (uint32_t)(s.width * g_scale);
        *h = (uint32_t)(s.height * g_scale);
        *scale = g_scale;
    }
}

void redeye_canvas_event(RedeyeInput *ev, uint32_t wait_ms) {
    if (!g_win) { redeye_script_next(ev, g_scale); return; }
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:wait_ms / 1000.0];
    while (!g_count) {
        @autoreleasepool {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
    }
    // Take in whatever else is waiting, so a burst of movement is one repaint.
    for (int i = 0; i < 32; i++) {
        @autoreleasepool {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:NSDate.distantPast inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
    }
    memset(ev, 0, sizeof *ev);
    if (!g_count) return;
    *ev = g_queue[g_head];
    g_head = (g_head + 1) % 128;
    g_count--;
}

void redeye_canvas_present(const uint8_t *px, size_t len, uint32_t w, uint32_t h) {
    if ((size_t)w * h * 4 > len || !w || !h) return;
    redeye_script_picture(px, w, h);
    if (!g_win) return;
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

// Draws one line of text into an 8-bit coverage mask. 0 ok, 1 it does not fit.
int32_t redeye_canvas_text(const uint8_t *text, size_t n, double size, uint32_t face,
                           uint8_t *mask, size_t cap, uint32_t *w, uint32_t *h) {
    @autoreleasepool {
        NSString *s = [[NSString alloc] initWithBytes:text length:n encoding:NSUTF8StringEncoding];
        if (!s) return 1;
        NSFont *f = face == 2 ? [NSFont monospacedSystemFontOfSize:size weight:NSFontWeightRegular]
                              : [NSFont systemFontOfSize:size weight:face == 1 ? NSFontWeightSemibold : NSFontWeightRegular];
        NSAttributedString *a = [[NSAttributedString alloc] initWithString:s
            attributes:@{ NSFontAttributeName: f, (id)kCTForegroundColorFromContextAttributeName: @YES }];
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)a);
        CGFloat up = 0, down = 0, lead = 0;
        double wide = CTLineGetTypographicBounds(line, &up, &down, &lead);
        size_t pw = (size_t)ceil(wide) + 2, ph = (size_t)(ceil(up) + ceil(down));
        if (!pw || !ph || pw * ph > cap) { CFRelease(line); return 1; }
        memset(mask, 0, pw * ph);
        CGContextRef ctx = CGBitmapContextCreate(mask, pw, ph, 8, pw, NULL, kCGImageAlphaOnly);
        CGContextSetGrayFillColor(ctx, 1, 1);
        CGContextSetTextPosition(ctx, 1, ceil(down));
        CTLineDraw(line, ctx);
        CGContextRelease(ctx);
        CFRelease(line);
        *w = (uint32_t)pw; *h = (uint32_t)ph;
        return 0;
    }
}

void redeye_canvas_cursor(uint32_t shape) {
    @autoreleasepool {
        if (!g_win) return;
        NSCursor *c = shape == 1 ? NSCursor.crosshairCursor : shape == 2 ? NSCursor.IBeamCursor
                    : shape == 3 ? NSCursor.pointingHandCursor : NSCursor.arrowCursor;
        [c set];
    }
}

int32_t redeye_canvas_main_key(void) { return 1; }

// Drags a file out of the window. Returns when the drag is over: 1 dropped somewhere, 0 not.
int32_t redeye_canvas_drag(const uint8_t *path, size_t n) {
    if (!g_win || !g_press) return 0;
    @autoreleasepool {
        NSString *p = [[NSString alloc] initWithBytes:path length:n encoding:NSUTF8StringEncoding];
        NSImage *im = p ? [[NSImage alloc] initWithContentsOfFile:p] : nil;
        if (!im) return 0;
        CGFloat k = MIN(MIN(200 / im.size.width, 120 / im.size.height), 1);
        NSSize s = NSMakeSize(im.size.width * k, im.size.height * k);
        NSPoint at = [g_view convertPoint:g_press.locationInWindow fromView:nil];
        NSDraggingItem *item = [[NSDraggingItem alloc] initWithPasteboardWriter:[NSURL fileURLWithPath:p]];
        [item setDraggingFrame:NSMakeRect(at.x - s.width / 2, at.y - s.height / 2, s.width, s.height) contents:im];
        g_dragging = 1; g_dropped = 0;
        [g_view beginDraggingSessionWithItems:@[item] event:g_press source:(id<NSDraggingSource>)g_view];
    }
    while (g_dragging) {
        @autoreleasepool {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.25]
                                               inMode:NSDefaultRunLoopMode dequeue:YES];
            if (e) [NSApp sendEvent:e];
        }
    }
    g_count = 0;
    return g_dropped;
}

void redeye_canvas_close(void) {
    @autoreleasepool {
        if (!g_win) return;
        g_win.delegate = nil;
        [g_win orderOut:nil];
        g_win = nil; g_view = nil; g_press = nil;
        [NSCursor.arrowCursor set];
        NSDate *until = [NSDate dateWithTimeIntervalSinceNow:0.05];
        NSEvent *e;
        while ((e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:e];
    }
}

// Copies `d` when it fits; always returns its length.
static int64_t give(NSData *d, uint8_t *out, size_t cap) {
    if (d.length && d.length <= cap) memcpy(out, d.bytes, d.length);
    return (int64_t)d.length;
}

int64_t redeye_translate(const uint8_t *text, size_t n, uint8_t *out, size_t cap) {
    @autoreleasepool {
        char buf[1024];
        if (n >= sizeof buf) return 0;
        memcpy(buf, text, n); buf[n] = 0;
        const char *t = redeye_tr(buf);
        size_t len = strlen(t);
        if (len > cap) return 0;
        memcpy(out, t, len);
        return (int64_t)len;
    }
}

// The picture on the clipboard as PNG: image data, or a copied image file.
int64_t redeye_paste_png(uint8_t *out, size_t cap) {
    static NSData *kept;
    static NSInteger from = -1;
    @autoreleasepool {
        NSPasteboard *pb = NSPasteboard.generalPasteboard;
        if (pb.changeCount != from) {
            from = pb.changeCount;
            kept = [pb dataForType:NSPasteboardTypePNG];
            if (!kept) {
                NSData *raw = nil;
                NSURL *u = [NSURL URLFromPasteboard:pb];
                // Any program can put a file there: only a real file of a sensible size is read.
                struct stat st;
                if (u.isFileURL && stat(u.fileSystemRepresentation, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= 256 << 20) raw = [NSData dataWithContentsOfURL:u];
                if (!raw) raw = [pb dataForType:NSPasteboardTypeTIFF];
                CGImageSourceRef src = raw ? CGImageSourceCreateWithData((__bridge CFDataRef)raw, NULL) : NULL;
                NSDictionary *is = src ? CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL)) : nil;
                if (src) CFRelease(src);
                if ([is[(id)kCGImagePropertyPixelWidth] doubleValue] * [is[(id)kCGImagePropertyPixelHeight] doubleValue] > 4e8) raw = nil;
                NSBitmapImageRep *rep = raw ? [NSBitmapImageRep imageRepWithData:raw] : nil;
                kept = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            }
        }
        return give(kept, out, cap);
    }
}

int64_t redeye_thumb_png(uint8_t *out, size_t cap) { return give(redeye_thumb_data(), out, cap); }

NSBundle *redeye_app(void);
NSArray<NSNumber *> *redeye_handoff_waiters(void);
void redeye_handoff_answer(int pid, int code);

// Starts another copy of this program. The arguments are separated by newlines. 0 when it started.
int32_t redeye_spawn(const uint8_t *args, size_t n) {
    @autoreleasepool {
        NSString *s = [[NSString alloc] initWithBytes:args length:n encoding:NSUTF8StringEncoding];
        // Only the app updates itself; every other copy is one of this program.
        NSString *exe = [s hasPrefix:@"update"] ? redeye_app().executablePath : NSBundle.mainBundle.executablePath;
        if (!s || !exe) return 1;
        NSTask *t = [NSTask new];
        t.executableURL = [NSURL fileURLWithPath:exe];
        t.arguments = [s componentsSeparatedByString:@"\n"];
        t.standardInput = NSFileHandle.fileHandleWithNullDevice;
        // It may outlive this command, and a script that reads our output would wait for it.
        t.standardOutput = t.standardError = NSFileHandle.fileHandleWithNullDevice;
        // Nobody reads what this copy prints, so it hands its messages back (redeye_tell).
        NSMutableDictionary *env = [NSProcessInfo.processInfo.environment mutableCopy];
        env[@"REDEYE_FROM_APP"] = @"1";
        t.environment = env;
        // The previews would be in the picture of a scrolling capture: away until it ends.
        __block NSArray<NSNumber *> *waiting = nil;
        if ([[t.arguments firstObject] isEqualToString:@"scroll"]) {
            redeye_thumb_hide(1);
            waiting = redeye_handoff_waiters();
            t.terminationHandler = ^(NSTask *done) {
                int code = done.terminationReason == NSTaskTerminationReasonExit ? done.terminationStatus : 1;
                dispatch_async(dispatch_get_main_queue(), ^{
                    redeye_thumb_hide(0);
                    for (NSNumber *n in waiting) redeye_handoff_answer(n.intValue, code);
                });
            };
        }
        if ([t launchAndReturnError:nil]) return 0;
        if ([t.arguments.firstObject isEqualToString:@"scroll"]) redeye_thumb_hide(0);
        for (NSNumber *n in waiting) redeye_handoff_answer(n.intValue, 1);
        return 1;
    }
}

// ---- Handing a command to the app that is already running.

// One name per home folder, so a test with its own home never reaches the real app.
int redeye_may_record(void);
static CFStringRef port_name(void) {
    const char *home = getenv("HOME");
    return (CFStringRef)CFBridgingRetain([NSString stringWithFormat:@"org.arenzana.redeye.app.%lx", (unsigned long)@(home ?: "").hash]);
}

void redeye_post_action(uint32_t action, int32_t only_if_idle);
enum { ACT_AREA = 1, ACT_SCROLL = 24, ACT_SHOW = 26, ACT_ASK_SCREEN = 27, MSG_TELL = 100 };
void redeye_menu_flash(const uint8_t *text, size_t len);
int redeye_handoff_take(uint32_t action, int pid);

// Tells the command with this process id how its action ended (0 done, 1 failed, 3 cancelled).
void redeye_handoff_answer(int pid, int code) {
    @autoreleasepool {
        CFMessagePortRef p = CFMessagePortCreateRemote(NULL, (__bridge CFStringRef)[NSString stringWithFormat:@"org.arenzana.redeye.done.%d", pid]);
        if (!p) return;   // it is gone
        CFMessagePortSendRequest(p, code, NULL, 1, 0, NULL, NULL);
        CFRelease(p);
    }
}

static int g_ended = -1;
static CFDataRef on_ended(CFMessagePortRef port, SInt32 id, CFDataRef data, void *info) {
    (void)port; (void)data; (void)info;
    g_ended = id;
    return NULL;
}

// Only what leaves the choice with the person, or shows them something. A whole-screen capture is not
// accepted: it would let a program without the screen recording grant borrow Redeye's.
static CFDataRef on_message(CFMessagePortRef port, SInt32 id, CFDataRef data, void *info) {
    (void)port; (void)info;
    if (id == ACT_AREA || id == ACT_SCROLL || id == ACT_ASK_SCREEN || id == ACT_SHOW) {
        int pid = 0;
        if (data && CFDataGetLength(data) == sizeof pid) memcpy(&pid, CFDataGetBytePtr(data), sizeof pid);
        if (pid <= 0) { redeye_post_action((uint32_t)id, 0); return NULL; }   // a command that does not wait
        uint8_t took = (uint8_t)redeye_handoff_take((uint32_t)id, pid);
        return CFDataCreate(NULL, &took, 1);
    }
    else if (id == MSG_TELL && data && CFDataGetLength(data) > 0 && CFDataGetLength(data) < 400)
        redeye_menu_flash(CFDataGetBytePtr(data), (size_t)CFDataGetLength(data));
    return NULL;
}

void redeye_handoff_listen(void) {
    CFStringRef name = port_name();
    CFMessagePortRef p = CFMessagePortCreateLocal(NULL, name, on_message, NULL, NULL);
    CFRelease(name);
    if (!p) return;
    CFRunLoopSourceRef src = CFMessagePortCreateRunLoopSource(NULL, p, 0);
    CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes);
    CFRelease(src);
}

static CFMessagePortRef app_port(void) {
    CFStringRef name = port_name();
    CFMessagePortRef p = CFMessagePortCreateRemote(NULL, name);
    CFRelease(name);
    return p;
}

// Opens the app and waits until it listens. macOS judges a command by the program that started it,
// so one started by a launcher without the screen recording grant can only work through the app.
static CFMessagePortRef start_app(void) {
    NSBundle *b = redeye_app();
    if (!b) return NULL;
    // The app uses the account's own home folder; with another one here the two would not meet.
    struct passwd *me = getpwuid(getuid());
    const char *home = getenv("HOME");
    if (!me || !me->pw_dir || !home || strcmp(home, me->pw_dir)) return NULL;
    NSWorkspaceOpenConfiguration *c = [NSWorkspaceOpenConfiguration configuration];
    c.activates = NO;
    c.addsToRecentItems = NO;
    c.createsNewApplicationInstance = YES;   // this command is itself a running copy of the app
    c.arguments = @[@"app"];
    // Nothing else goes along: the app records by its own permission, so its settings are the person's.
    c.environment = @{ @"REDEYE_QUIET_START": @"1" };
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block BOOL ok = NO;
    [NSWorkspace.sharedWorkspace openApplicationAtURL:b.bundleURL configuration:c
                                    completionHandler:^(NSRunningApplication *a, NSError *e) { ok = a && !e; dispatch_semaphore_signal(done); }];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) != 0 || !ok) return NULL;
    for (int i = 0; i < 100; i++) {
        CFMessagePortRef p = app_port();
        if (p) return p;
        usleep(50000);
    }
    return NULL;
}

int32_t redeye_app_running(void) {
    CFMessagePortRef p = app_port();
    if (!p) return 0;
    CFRelease(p);
    return 1;
}

// 1 when the running app took the action, 0 when there is none (or it does not take this one).
int32_t redeye_handoff(uint32_t action) {
    if (action != ACT_AREA && action != ACT_SCROLL && action != ACT_ASK_SCREEN && action != ACT_SHOW) return 0;
    @autoreleasepool {
        CFMessagePortRef p = app_port();
        if (!p && action != ACT_SHOW && !redeye_may_record()) p = start_app();
        if (!p) return 0;
        if (action == ACT_SHOW) {
            SInt32 rc = CFMessagePortSendRequest(p, (SInt32)action, NULL, 2, 0, NULL, NULL);
            CFRelease(p);
            return rc == kCFMessagePortSuccess ? 1 : 0;
        }
        // Where the app says how it ended; there before it is asked.
        int me = getpid();
        CFMessagePortRef ear = CFMessagePortCreateLocal(NULL, (__bridge CFStringRef)[NSString stringWithFormat:@"org.arenzana.redeye.done.%d", me], on_ended, NULL, NULL);
        CFRunLoopSourceRef src = ear ? CFMessagePortCreateRunLoopSource(NULL, ear, 0) : NULL;
        if (src) { CFRunLoopAddSource(CFRunLoopGetCurrent(), src, kCFRunLoopDefaultMode); CFRelease(src); }
        CFDataRef said = NULL;
        SInt32 rc = CFMessagePortSendRequest(p, (SInt32)action, src ? (__bridge CFDataRef)[NSData dataWithBytes:&me length:sizeof me] : NULL,
                                             2, 2, kCFRunLoopDefaultMode, &said);
        int took = said && CFDataGetLength(said) == 1 ? CFDataGetBytePtr(said)[0] : -1;   // -1: an app of before 1.0.0 does not say
        if (said) CFRelease(said);
        int answer = rc != kCFMessagePortSuccess ? 0 : took < 0 ? 1 : took == 0 ? 5 : -1;
        while (answer < 0) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, true);
            if (g_ended >= 0) answer = g_ended == 0 ? 1 : g_ended == 3 ? 3 : 4;
            else if (!CFMessagePortIsValid(p)) answer = 4;   // the app is gone
        }
        CFRelease(p);
        if (ear) { CFMessagePortInvalidate(ear); CFRelease(ear); }
        return answer;
    }
}

// Shows a message to the person when this copy was started by the app, whose output nobody sees.
// 1 when it was shown, 0 when printing it is enough.
int32_t redeye_tell(const uint8_t *text, size_t n) {
    if (!getenv("REDEYE_FROM_APP") || !n) return 0;
    @autoreleasepool {
        CFMessagePortRef p = app_port();
        if (!p) return 0;
        if (n > 399) for (n = 399; n > 0 && (text[n] & 0xC0) == 0x80;) n--;   // never inside a character
        NSData *d = [NSData dataWithBytes:text length:n];
        SInt32 rc = CFMessagePortSendRequest(p, MSG_TELL, (__bridge CFDataRef)d, 2, 0, NULL, NULL);
        CFRelease(p);
        return rc == kCFMessagePortSuccess ? 1 : 0;
    }
}
