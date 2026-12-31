// The preview that appears in the bottom-left corner after a capture on macOS: the shot, with
// Save, Mark Up and Close. It can be dragged into another app as a file. It never takes focus,
// and it stays until it is closed, used or dragged out. More shots stack up above it.
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#import <AppKit/AppKit.h>
#import <ImageIO/ImageIO.h>
NSString *redeye_T(const char *english);
#define T(s) redeye_T(s)

#include <stdint.h>

void redeye_post_action(uint32_t action, int32_t only_if_idle);
NSColor *redeye_rgb(uint32_t hex);
NSBitmapImageRep *redeye_snapshot_rep(NSView *v);
NSButton *redeye_ui_button(id target, SEL action, BOOL main);

enum { ACT_THUMB_SAVE = 16, ACT_MARKUP = 25, ACT_CLEAR = 28 };

// One preview. The full picture is kept only as its PNG: decoded, a wide display is 29 MB.
@interface RedeyeThumb : NSObject
@property uint32_t number;
@property NSPanel *panel;
@property NSData *png;
@property NSImage *small;
@property NSURL *file;       // the shot as a temporary PNG, for dragging out
@property NSURL *saved;      // where the shot was written already, if it was
@property NSRect room;       // the visible part of the display it is on
@end

static NSMutableArray<RedeyeThumb *> *g_thumbs;   // oldest first
static uint32_t g_number, g_current;
static int g_hidden;
static const CGFloat kH = 216, kEdge = 20, kGap = 10, kIcon = 40;

static RedeyeThumb *current(void) {
    for (RedeyeThumb *t in g_thumbs) if (t.number == g_current) return t;
    return nil;
}
void redeye_thumb_current(uint32_t which) { if (which) g_current = which; }
int32_t redeye_thumb_count(void) { return (int32_t)g_thumbs.count; }

// The shot in the preview that was acted on, for the mark-up editor (canvas_mac.m).
NSData *redeye_thumb_data(void) { return current().png; }

// Bottom left, then upward, then in columns to the right. When a display is full the last place is
// shared, newest in front.
static void lay_out(void) {
    for (NSUInteger i = 0; i < g_thumbs.count; i++) {
        RedeyeThumb *t = g_thumbs[i];
        CGFloat x = NSMinX(t.room) + kEdge, y = NSMinY(t.room) + kEdge, wide = 0;
        for (NSUInteger j = 0; j < i; j++) {
            RedeyeThumb *o = g_thumbs[j];
            if (!NSEqualRects(o.room, t.room)) continue;
            wide = MAX(wide, o.panel.frame.size.width);
            y += kH + kGap;
            if (y + kH > NSMaxY(t.room)) {
                if (x + wide + kGap + t.panel.frame.size.width > NSMaxX(t.room)) { y -= kH + kGap; continue; }
                y = NSMinY(t.room) + kEdge; x += wide + kGap; wide = 0;
            }
        }
        [t.panel setFrameOrigin:NSMakePoint(x, y)];
        if (!g_hidden && !getenv("REDEYE_ONBOARD_HIDDEN")) [t.panel orderFrontRegardless];
    }
}

int redeye_settings_shown(void);
static int64_t clear_after(void) { return getenv("REDEYE_UPDATE_URL") ? 3 : 20; }

// Says in a while that the corner is clear, if it still is then. While Settings is open it waits on: an
// update starts Redeye again, which would close it.
void redeye_clear_later(void) {
    static int turn;
    int mine = ++turn;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, clear_after() * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (mine != turn || g_thumbs.count || g_hidden) return;
        if (redeye_settings_shown()) redeye_clear_later();
        else redeye_post_action(ACT_CLEAR, 1);
    });
}

static void drop(RedeyeThumb *t) {
    if (!t) return;
    @autoreleasepool {
        [t.panel orderOut:nil];
        t.panel.contentView = nil;
        t.panel = nil;
        // A drop target may still be reading the file.
        NSURL *file = t.file;
        if (file) dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            [NSFileManager.defaultManager removeItemAtURL:file error:nil];
        });
        [g_thumbs removeObject:t];
        lay_out();
        // The corner is clear: a good moment for an update, once it has stayed clear for a while.
        if (!g_thumbs.count) redeye_clear_later();
    }
}

void redeye_thumb_hide(int32_t on) {
    @autoreleasepool {
        // Counted: a second scrolling capture ends at once, while the first still runs.
        static int holds;
        holds = on ? holds + 1 : holds > 0 ? holds - 1 : 0;
        g_hidden = holds > 0;
        if (g_hidden) for (RedeyeThumb *t in g_thumbs) [t.panel orderOut:nil];
        else lay_out();
    }
}

// The picture at the size a preview shows, twice over for dense displays.
static NSImage *small_image(NSData *png) {
    CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)png, (__bridge CFDictionaryRef)@{ (id)kCGImageSourceShouldCache: @NO });
    if (!src) return nil;
    NSDictionary *o = @{ (id)kCGImageSourceCreateThumbnailFromImageAlways: @YES, (id)kCGImageSourceThumbnailMaxPixelSize: @800, (id)kCGImageSourceShouldCacheImmediately: @YES };
    CGImageRef im = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)o);
    NSDictionary *p = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL));
    CFRelease(src);
    if (!im) return nil;
    NSImage *n = [[NSImage alloc] initWithCGImage:im size:NSMakeSize([p[(id)kCGImagePropertyPixelWidth] doubleValue], [p[(id)kCGImagePropertyPixelHeight] doubleValue])];
    CGImageRelease(im);
    return n;
}

static int g_answer = -1;   // the confirm step: -1 waiting, 1 share, 0 cancel

@interface RedeyeThumbView : NSView <NSDraggingSource>
@property NSPoint downAt;
@property (weak) RedeyeThumb *thumb;
@property NSImage *image;
@end
@implementation RedeyeThumb
- (void)save:(id)s { (void)s; redeye_post_action(ACT_THUMB_SAVE | self.number << 8, 0); }
// The folder with the shot selected; just the folder when the file has been moved or deleted since.
- (void)reveal:(id)s {
    (void)s;
    if ([self.saved checkResourceIsReachableAndReturnError:nil]) [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[self.saved]];
    else [NSWorkspace.sharedWorkspace openURL:self.saved.URLByDeletingLastPathComponent];
    drop(self);
}
- (void)markup:(id)s { (void)s; redeye_post_action(ACT_MARKUP | self.number << 8, 0); }
- (void)close:(id)s { (void)s; drop(self); }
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
    if (!self.image) return;
    NSSize s = self.image.size;
    CGFloat k = MIN(box.size.width / s.width, box.size.height / s.height);
    k = MIN(k, 1.0);
    NSRect r = NSMakeRect(NSMidX(box) - s.width * k / 2, NSMidY(box) - s.height * k / 2, s.width * k, s.height * k);
    [NSGraphicsContext saveGraphicsState];
    [well addClip];
    [self.image drawInRect:r fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0
         respectFlipped:YES hints:@{ NSImageHintInterpolation: @(NSImageInterpolationHigh) }];
    [NSGraphicsContext restoreGraphicsState];
}
- (void)mouseDown:(NSEvent *)e { self.downAt = [self convertPoint:e.locationInWindow fromView:nil]; }
// Drag the preview out to drop the shot into another app as a file.
- (void)mouseDragged:(NSEvent *)e {
    if (!self.thumb.file) return;
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    if (hypot(p.x - self.downAt.x, p.y - self.downAt.y) < 4) return;
    NSDraggingItem *item = [[NSDraggingItem alloc] initWithPasteboardWriter:self.thumb.file];
    [item setDraggingFrame:[self imageRect] contents:self.image];
    [self beginDraggingSessionWithItems:@[item] event:e source:self];
}
- (NSDragOperation)draggingSession:(NSDraggingSession *)s sourceOperationMaskForDraggingContext:(NSDraggingContext)c {
    (void)s; (void)c; return NSDragOperationCopy;
}
- (void)draggingSession:(NSDraggingSession *)s endedAtPoint:(NSPoint)p operation:(NSDragOperation)op {
    (void)s; (void)p;
    if (op != NSDragOperationNone) drop(self.thumb);
}
@end

@interface RedeyeThumbTarget : NSObject
@end
@implementation RedeyeThumbTarget
- (void)share:(id)s { (void)s; g_answer = 1; }
- (void)refuse:(id)s { (void)s; g_answer = 0; }
@end
static RedeyeThumbTarget *g_target;

static NSButton *place(NSView *root, id target, NSString *title, SEL action, BOOL main, CGFloat x, CGFloat y, BOOL right) {
    NSButton *b = redeye_ui_button(target, action, main);
    b.translatesAutoresizingMaskIntoConstraints = YES;
    b.title = title;
    CGFloat w = b.intrinsicContentSize.width - 12;
    b.frame = NSMakeRect(right ? x - w : x, y, w, 28);
    [root addSubview:b];
    return b;
}

// A button that is only an icon. The words are its tooltip, and what VoiceOver reads.
static NSButton *place_icon(NSView *root, id target, NSString *symbol, NSString *words, SEL action, BOOL main, CGFloat x, CGFloat y) {
    NSButton *b = redeye_ui_button(target, action, main);
    b.translatesAutoresizingMaskIntoConstraints = YES;
    NSImageSymbolConfiguration *c = [[NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightMedium]
        configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithPaletteColors:@[NSColor.whiteColor]]];
    b.image = [[NSImage imageWithSystemSymbolName:symbol accessibilityDescription:words] imageWithSymbolConfiguration:c];
    b.toolTip = words;
    b.accessibilityLabel = words;
    b.frame = NSMakeRect(x, y, kIcon, 28);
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

static NSPanel *corner_panel(CGFloat w) {
    NSPanel *p = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, w, kH)
                      styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                        backing:NSBackingStoreBuffered defer:NO];
    p.releasedWhenClosed = NO;
    p.opaque = NO;
    p.backgroundColor = NSColor.clearColor;
    p.hasShadow = YES;
    p.level = NSStatusWindowLevel;
    p.hidesOnDeactivate = NO;
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
    p.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    return p;
}

// The visible part of the display the pointer is on.
static NSRect pointer_room(void) {
    NSScreen *screen = NSScreen.mainScreen;
    for (NSScreen *s in NSScreen.screens) if (NSMouseInRect(NSEvent.mouseLocation, s.frame, NO)) screen = s;
    return screen.visibleFrame;
}

// A display that is gone, or changed, takes no preview with it.
static void screens_changed(void) {
    for (RedeyeThumb *t in g_thumbs) {
        NSScreen *best = NSScreen.mainScreen;
        for (NSScreen *s in NSScreen.screens) if (NSPointInRect(NSMakePoint(NSMidX(t.panel.frame), NSMidY(t.panel.frame)), s.frame)) best = s;
        if (best) t.room = best.visibleFrame;
    }
    lay_out();
}

static NSURL *temp_folder(void) { return [NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:@"Redeye"] isDirectory:YES]; }

// Shows the preview for a new shot, above the ones already there. `file` is where it was already
// written, if it was: the first button then shows it in its folder instead of saving again.
void redeye_thumb_show(const uint8_t *png, size_t len, const uint8_t *file, size_t file_len) {
    if (!NSThread.isMainThread) return;
    @autoreleasepool {
        NSFileManager *fm = NSFileManager.defaultManager;
        // Each copy of Redeye has its own folder, so none takes away or writes over another's files.
        NSURL *dir = [temp_folder() URLByAppendingPathComponent:[NSString stringWithFormat:@"%d", getpid()] isDirectory:YES];
        if (!g_thumbs) {
            g_thumbs = [NSMutableArray array];
            // Left by a copy that did not get to clean up.
            // Not at once: after an update, a drop target may still be reading a file of the copy before.
            NSURL *all = temp_folder();
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
                for (NSURL *u in [fm contentsOfDirectoryAtURL:all includingPropertiesForKeys:nil options:0 error:nil]) {
                    NSString *n = u.lastPathComponent;
                    int pid = n.intValue;
                    BOOL old = [n hasPrefix:@"Shot "] && [u.pathExtension isEqualToString:@"png"];   // up to 0.3.2
                    BOOL gone = pid > 0 && [n isEqualToString:@(pid).stringValue] && kill(pid, 0) != 0 && errno == ESRCH;
                    if (old || gone) [fm removeItemAtURL:u error:nil];
                }
            });
            [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification object:nil
                queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { (void)n; screens_changed(); }];
        }
        RedeyeThumb *t = [RedeyeThumb new];
        t.png = [NSData dataWithBytes:png length:len];
        t.small = small_image(t.png);
        if (!t.small) return;
        NSString *at = file_len ? [[NSString alloc] initWithBytes:file length:file_len encoding:NSUTF8StringEncoding] : nil;
        if (at.length) t.saved = [NSURL fileURLWithPath:at isDirectory:NO];
        g_number = g_number % 0xFFFFFF + 1;
        t.number = g_number;
        [fm createDirectoryAtURL:dir withIntermediateDirectories:YES attributes:@{ NSFilePosixPermissions: @0700 } error:nil];
        NSDateFormatter *f = [NSDateFormatter new];
        f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
        f.dateFormat = @"yyyy-MM-dd 'at' HH.mm.ss";
        NSString *stem = [NSString stringWithFormat:@"Shot %@", [f stringFromDate:NSDate.date]], *name = stem;
        for (int i = 2; [fm fileExistsAtPath:[dir.path stringByAppendingPathComponent:[name stringByAppendingString:@".png"]]]; i++)
            name = [NSString stringWithFormat:@"%@ (%d)", stem, i];
        t.file = [dir URLByAppendingPathComponent:[name stringByAppendingString:@".png"]];
        if (![t.png writeToURL:t.file atomically:YES]) t.file = nil;

        const CGFloat W = 272;
        t.panel = corner_panel(W);
        t.panel.title = @"Redeye Preview";   // how a capture by any copy of Redeye knows to leave it out (agent_mac.m)
        t.room = pointer_room();
        RedeyeThumbView *root = [[RedeyeThumbView alloc] initWithFrame:NSMakeRect(0, 0, W, kH)];
        root.thumb = t;
        root.image = t.small;
        t.panel.contentView = root;
        CGFloat y = kH - 12 - 28;
        t.panel.allowsToolTipsWhenApplicationIsInactive = YES;   // Redeye never is the active app here
        if (t.saved) place_icon(root, t, @"folder", T("Show in Folder"), @selector(reveal:), YES, 12, y);
        else place_icon(root, t, @"square.and.arrow.down", T("Save"), @selector(save:), YES, 12, y);
        place_icon(root, t, @"pencil", T("Mark Up"), @selector(markup:), NO, 12 + kIcon + 8, y);
        place_icon(root, t, @"xmark", T("Close"), @selector(close:), NO, W - 12 - kIcon, y).toolTip =
            T("Close the preview. The shot stays on the clipboard.");
        [g_thumbs addObject:t];
        lay_out();

        const char *shot = getenv("REDEYE_THUMB_SNAPSHOT");
        if (shot) {
            [root layoutSubtreeIfNeeded];
            NSBitmapImageRep *r = redeye_snapshot_rep(root);
            [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(shot) atomically:YES];
        }
    }
}

// Writes the shot that was acted on to `path`. 0 on success.
int32_t redeye_thumb_save(const uint8_t *path, size_t len) {
    @autoreleasepool {
        NSData *png = current().png;
        if (!png) return 1;
        NSString *p = [[NSString alloc] initWithBytes:path length:len encoding:NSUTF8StringEncoding];
        return p && [png writeToFile:p atomically:YES] ? 0 : 1;
    }
}

void redeye_thumb_close(void) { drop(current()); }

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
// else. Blocks until the person chooses. 1 = share with the agent, 0 = cancel, -1 = could not ask.
int32_t redeye_thumb_confirm(const uint8_t *png, size_t len, int32_t demo) {
    if (!NSThread.isMainThread) return -1;
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSImage *image = small_image([NSData dataWithBytes:png length:len]);
        if (!image) return -1;

        const CGFloat W = width_for(@[T("Share with Agent"), T("Cancel")]);
        NSPanel *panel = corner_panel(W);
        if (!g_target) g_target = [RedeyeThumbTarget new];
        RedeyeThumbView *root = [[RedeyeThumbView alloc] initWithFrame:NSMakeRect(0, 0, W, kH)];
        root.image = image;   // no file: nothing to drag out, the only ways on are the two buttons
        panel.contentView = root;
        CGFloat y = kH - 12 - 28;
        place(root, g_target, T("Share with Agent"), @selector(share:), YES, 12, y, NO);
        place(root, g_target, T("Cancel"), @selector(refuse:), NO, W - 12, y, YES);
        NSRect vf = pointer_room();
        [panel setFrameOrigin:NSMakePoint(NSMinX(vf) + kEdge, NSMinY(vf) + kEdge)];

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
            g_card.collectionBehavior = panel.collectionBehavior;
            cardView = [[RedeyeCardView alloc] initWithFrame:NSMakeRect(0, 0, cw, ch)];
            g_card.contentView = cardView;
            [g_card setFrameOrigin:NSMakePoint(NSMinX(vf) + kEdge, NSMinY(vf) + kEdge + kH + kGap)];
        }

        const char *shot = demo ? getenv("REDEYE_THUMB_SNAPSHOT") : NULL;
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
        if (getenv("REDEYE_ONBOARD_HIDDEN")) { g_card = nil; return 0; }
        [g_card orderFrontRegardless];

        g_answer = -1;
        [panel orderFrontRegardless];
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
        [panel orderOut:nil];
        NSEvent *e;
        while ((e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]
                                          inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:e];
        return answer;
    }
}
