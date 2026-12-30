// The preview that appears in the bottom-left corner after a capture on macOS: the shot, with
// Save, Mark Up and Close. It can be dragged into another app as a file. It never takes focus,
// and it stays until it is closed, used, dragged out, or replaced by the next shot.
#import <AppKit/AppKit.h>
NSString *redeye_T(const char *english);
#define T(s) redeye_T(s)

#include <stdint.h>

void redeye_post_action(uint32_t action, int32_t only_if_idle);
NSColor *redeye_rgb(uint32_t hex);
NSBitmapImageRep *redeye_snapshot_rep(NSView *v);
NSButton *redeye_ui_button(id target, SEL action, BOOL main);

enum { ACT_OPEN = 6, ACT_THUMB_SAVE = 16 };

static NSPanel *g_panel;
static NSImage *g_image;
static NSURL *g_file;      // the shot as a temporary PNG, for dragging out and for Mark Up
static NSData *g_png;

void redeye_thumb_close(void);
static int g_answer = -1;   // the confirm step: -1 waiting, 1 share, 0 cancel

@interface RedeyeThumbView : NSView <NSDraggingSource>
@property NSPoint downAt;
@end
@implementation RedeyeThumbView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (NSRect)imageRect { return NSMakeRect(12, 12, self.bounds.size.width - 24, self.bounds.size.height - 24 - 44); }
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    NSBezierPath *card = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 0.5, 0.5) xRadius:12 yRadius:12];
    [redeye_rgb(0x17191C) setFill]; [card fill];
    [redeye_rgb(0x3A3E46) setStroke]; [card stroke];
    NSRect box = [self imageRect];
    NSBezierPath *well = [NSBezierPath bezierPathWithRoundedRect:box xRadius:6 yRadius:6];
    [redeye_rgb(0x101114) setFill]; [well fill];
    if (!g_image) return;
    NSSize s = g_image.size;
    CGFloat k = MIN(box.size.width / s.width, box.size.height / s.height);
    k = MIN(k, 1.0);
    NSRect r = NSMakeRect(NSMidX(box) - s.width * k / 2, NSMidY(box) - s.height * k / 2, s.width * k, s.height * k);
    [NSGraphicsContext saveGraphicsState];
    [well addClip];
    [g_image drawInRect:r fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0
         respectFlipped:YES hints:@{ NSImageHintInterpolation: @(NSImageInterpolationHigh) }];
    [NSGraphicsContext restoreGraphicsState];
}
- (void)mouseDown:(NSEvent *)e { self.downAt = [self convertPoint:e.locationInWindow fromView:nil]; }
// Drag the preview out to drop the shot into another app as a file.
- (void)mouseDragged:(NSEvent *)e {
    if (!g_file) return;
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    if (hypot(p.x - self.downAt.x, p.y - self.downAt.y) < 4) return;
    NSDraggingItem *item = [[NSDraggingItem alloc] initWithPasteboardWriter:g_file];
    [item setDraggingFrame:[self imageRect] contents:g_image];
    [self beginDraggingSessionWithItems:@[item] event:e source:self];
}
- (NSDragOperation)draggingSession:(NSDraggingSession *)s sourceOperationMaskForDraggingContext:(NSDraggingContext)c {
    (void)s; (void)c; return NSDragOperationCopy;
}
- (void)draggingSession:(NSDraggingSession *)s endedAtPoint:(NSPoint)p operation:(NSDragOperation)op {
    (void)s; (void)p;
    if (op != NSDragOperationNone) redeye_thumb_close();
}
@end

@interface RedeyeThumbTarget : NSObject
@end
@implementation RedeyeThumbTarget
- (void)save:(id)s { (void)s; redeye_post_action(ACT_THUMB_SAVE, 0); }
- (void)reveal:(id)s { (void)s; redeye_post_action(ACT_OPEN, 0); redeye_thumb_close(); }
// Mark Up: until Redeye has its own editor, open the shot in Preview, which has one.
- (void)markup:(id)s {
    (void)s;
    if (g_file) {
        NSURL *preview = [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"com.apple.Preview"];
        if (preview) [NSWorkspace.sharedWorkspace openURLs:@[g_file] withApplicationAtURL:preview
                                             configuration:[NSWorkspaceOpenConfiguration configuration] completionHandler:nil];
        else [NSWorkspace.sharedWorkspace openURL:g_file];
    }
    redeye_thumb_close();
}
- (void)close:(id)s { (void)s; redeye_thumb_close(); }
- (void)share:(id)s { (void)s; g_answer = 1; }
- (void)refuse:(id)s { (void)s; g_answer = 0; }
@end
static RedeyeThumbTarget *g_target;

static NSButton *place(NSView *root, NSString *title, SEL action, BOOL main, CGFloat x, CGFloat y, BOOL right) {
    NSButton *b = redeye_ui_button(g_target, action, main);
    b.translatesAutoresizingMaskIntoConstraints = YES;
    b.title = title;
    CGFloat w = b.intrinsicContentSize.width - 12;
    b.frame = NSMakeRect(right ? x - w : x, y, w, 28);
    [root addSubview:b];
    return b;
}

// The width the window needs for its buttons in the current language, never under 272.
static CGFloat width_for(NSArray<NSString *> *titles) {
    CGFloat total = 24 + 8 * (CGFloat)(titles.count - 1) + 12;
    for (NSString *t in titles) {
        NSButton *b = redeye_ui_button(nil, NULL, NO);
        b.title = t;
        total += b.intrinsicContentSize.width - 12;
    }
    return MAX(272, ceil(total));
}

// Shows the preview for a new shot (replacing any earlier one). `saved` says a file was already
// written, so the first button offers the folder instead of saving again.
void redeye_thumb_show(const uint8_t *png, size_t len, int32_t saved) {
    if (!NSThread.isMainThread) return;
    @autoreleasepool {
        redeye_thumb_close();
        g_png = [NSData dataWithBytes:png length:len];
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:g_png];
        if (!rep) return;
        g_image = [[NSImage alloc] initWithSize:NSMakeSize(rep.pixelsWide, rep.pixelsHigh)];
        [g_image addRepresentation:rep];

        NSString *dir = [NSTemporaryDirectory() stringByAppendingPathComponent:@"Redeye"];
        [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
        NSDateFormatter *f = [NSDateFormatter new];
        f.dateFormat = @"yyyy-MM-dd 'at' HH.mm.ss";
        g_file = [NSURL fileURLWithPath:[dir stringByAppendingPathComponent:
                    [NSString stringWithFormat:@"Shot %@.png", [f stringFromDate:NSDate.date]]]];
        [g_png writeToURL:g_file atomically:YES];

        const CGFloat H = 216, W = width_for(@[saved ? T("Show in Folder") : T("Save"), T("Mark Up"), T("Close")]);
        g_panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, W, H)
                       styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                         backing:NSBackingStoreBuffered defer:NO];
        g_panel.releasedWhenClosed = NO;
        g_panel.opaque = NO;
        g_panel.backgroundColor = NSColor.clearColor;
        g_panel.hasShadow = YES;
        g_panel.level = NSStatusWindowLevel;
        g_panel.hidesOnDeactivate = NO;
        g_panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
        g_panel.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        if (!g_target) g_target = [RedeyeThumbTarget new];
        RedeyeThumbView *root = [[RedeyeThumbView alloc] initWithFrame:NSMakeRect(0, 0, W, H)];
        g_panel.contentView = root;
        CGFloat y = H - 12 - 28;
        NSButton *first = saved ? place(root, T("Show in Folder"), @selector(reveal:), YES, 12, y, NO)
                                : place(root, T("Save"), @selector(save:), YES, 12, y, NO);
        place(root, T("Mark Up"), @selector(markup:), NO, NSMaxX(first.frame) + 8, y, NO);
        NSButton *x = place(root, T("Close"), @selector(close:), NO, W - 12, y, YES);
        x.toolTip = T("Close the preview. The shot stays on the clipboard.");

        // Bottom-left of the screen the pointer is on.
        NSScreen *screen = NSScreen.mainScreen;
        for (NSScreen *s in NSScreen.screens) if (NSMouseInRect(NSEvent.mouseLocation, s.frame, NO)) screen = s;
        NSRect vf = screen.visibleFrame;
        [g_panel setFrameOrigin:NSMakePoint(NSMinX(vf) + 20, NSMinY(vf) + 20)];

        const char *shot = getenv("REDEYE_THUMB_SNAPSHOT");
        if (shot) {
            [root layoutSubtreeIfNeeded];
            NSBitmapImageRep *r = redeye_snapshot_rep(root);
            [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(shot) atomically:YES];
        }
        if (!getenv("REDEYE_ONBOARD_HIDDEN")) {
            [g_panel orderFrontRegardless];
        }
    }
}

// Writes the previewed shot to `path`. 0 on success.
int32_t redeye_thumb_save(const uint8_t *path, size_t len) {
    @autoreleasepool {
        if (!g_png) return 1;
        NSString *p = [[NSString alloc] initWithBytes:path length:len encoding:NSUTF8StringEncoding];
        return p && [g_png writeToFile:p atomically:YES] ? 0 : 1;
    }
}

void redeye_thumb_close(void) {
    [g_panel orderOut:nil];
    g_panel = nil;
    g_image = nil;
    // The temporary file stays until the next shot or quit: a drop target may still be reading it.
}

int redeye_request_active(void);
int redeye_request_was_seen(void);
CGFloat redeye_request_card_width(void);
CGFloat redeye_request_card_height(void);
void redeye_request_draw_in(NSRect box);
void redeye_request_footer(NSString *text);

@interface RedeyeCardView : NSView
@end
@implementation RedeyeCardView
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirty { (void)dirty; redeye_request_draw_in(self.bounds); }
@end
static NSPanel *g_card;

// The last step of an agent request: the picked shot in the corner with two choices and nothing
// else. Blocks until the person chooses. 1 = share with the agent, 0 = cancel.
int32_t redeye_thumb_confirm(const uint8_t *png, size_t len) {
    if (!NSThread.isMainThread) return 0;
    @autoreleasepool {
        redeye_thumb_close();
        [NSApplication sharedApplication];
        g_png = [NSData dataWithBytes:png length:len];
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:g_png];
        if (!rep) return 0;
        g_image = [[NSImage alloc] initWithSize:NSMakeSize(rep.pixelsWide, rep.pixelsHigh)];
        [g_image addRepresentation:rep];
        g_file = nil;   // nothing to drag out: the only ways on are the two buttons

        const CGFloat H = 216, W = width_for(@[T("Share with Agent"), T("Cancel")]);
        g_panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, W, H)
                       styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                         backing:NSBackingStoreBuffered defer:NO];
        g_panel.releasedWhenClosed = NO;
        g_panel.opaque = NO;
        g_panel.backgroundColor = NSColor.clearColor;
        g_panel.hasShadow = YES;
        g_panel.level = NSStatusWindowLevel;
        g_panel.hidesOnDeactivate = NO;
        g_panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
        g_panel.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        if (!g_target) g_target = [RedeyeThumbTarget new];
        RedeyeThumbView *root = [[RedeyeThumbView alloc] initWithFrame:NSMakeRect(0, 0, W, H)];
        g_panel.contentView = root;
        CGFloat y = H - 12 - 28;
        place(root, T("Share with Agent"), @selector(share:), YES, 12, y, NO);
        place(root, T("Cancel"), @selector(refuse:), NO, W - 12, y, YES);

        NSScreen *screen = NSScreen.mainScreen;
        for (NSScreen *sc in NSScreen.screens) if (NSMouseInRect(NSEvent.mouseLocation, sc.frame, NO)) screen = sc;
        NSRect vf = screen.visibleFrame;
        [g_panel setFrameOrigin:NSMakePoint(NSMinX(vf) + 20, NSMinY(vf) + 20)];

        // No picker came first (a window was asked for by name): put the request card above
        // the preview, so who is asking and why is on screen with the two choices.
        RedeyeCardView *cardView = nil;
        if (redeye_request_active() && !redeye_request_was_seen()) {
            redeye_request_footer(T("Nothing is shared until you choose below."));
            CGFloat cw = redeye_request_card_width(), ch = redeye_request_card_height();
            g_card = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, cw, ch)
                          styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                            backing:NSBackingStoreBuffered defer:NO];
            g_card.releasedWhenClosed = NO;
            g_card.opaque = NO;
            g_card.backgroundColor = NSColor.clearColor;
            g_card.hasShadow = YES;
            g_card.level = NSStatusWindowLevel;
            g_card.hidesOnDeactivate = NO;
            g_card.ignoresMouseEvents = YES;
            g_card.collectionBehavior = g_panel.collectionBehavior;
            cardView = [[RedeyeCardView alloc] initWithFrame:NSMakeRect(0, 0, cw, ch)];
            g_card.contentView = cardView;
            [g_card setFrameOrigin:NSMakePoint(NSMinX(vf) + 20, NSMinY(vf) + 20 + H + 10)];
        }

        const char *shot = getenv("REDEYE_THUMB_SNAPSHOT");
        if (shot) {
            [root layoutSubtreeIfNeeded];
            NSBitmapImageRep *r = redeye_snapshot_rep(root);
            [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(shot) atomically:YES];
            if (cardView) {
                NSBitmapImageRep *cr = redeye_snapshot_rep(cardView);
                [[cr representationUsingType:NSBitmapImageFileTypePNG properties:@{}]
                    writeToFile:[@(shot) stringByAppendingString:@".card.png"] atomically:YES];
            }
        }
        if (getenv("REDEYE_ONBOARD_HIDDEN")) { redeye_thumb_close(); g_card = nil; return 0; }
        [g_card orderFrontRegardless];

        g_answer = -1;
        [g_panel orderFrontRegardless];
        while (g_answer < 0) {
            @autoreleasepool {
                NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.25]
                                                   inMode:NSDefaultRunLoopMode dequeue:YES];
                if (e) [NSApp sendEvent:e];
            }
        }
        int answer = g_answer;
        [g_card orderOut:nil];
        g_card = nil;
        redeye_thumb_close();
        NSEvent *e;
        while ((e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]
                                          inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:e];
        return answer;
    }
}
