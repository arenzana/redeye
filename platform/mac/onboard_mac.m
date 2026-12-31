// The windows on macOS: the first-run walkthrough and Settings. It draws the card the core hands it and reports
// button presses through the same queue as the menu; the steps and words are in
// src/onboarding.blood.
#import <AppKit/AppKit.h>
NSString *redeye_T(const char *english);
static CGFloat g_base_height;   // the welcome window's usual content height
#define T(s) redeye_T(s)
const char *redeye_tr(const char *english);
NSString *redeye_T(const char *english) { return [NSString stringWithUTF8String:redeye_tr(english)] ?: @""; }
// Text that arrives from the core in English.
static NSString *TR(NSString *s) { return s.length ? redeye_T(s.UTF8String) : s; }


NSBitmapImageRep *redeye_snapshot_rep(NSView *v);
#include <stdint.h>

void redeye_post_action(uint32_t action, int32_t only_if_idle);

enum { ONB_BASE = 100, ONB_PRIMARY = 1, ONB_SECONDARY = 2, ONB_CLOSE = 3, ONB_TICK = 4, ONB_CHECK = 5 };

static NSColor *rgb(uint32_t hex) {
    return [NSColor colorWithSRGBRed:((hex >> 16) & 0xFF) / 255.0 green:((hex >> 8) & 0xFF) / 255.0
                                blue:(hex & 0xFF) / 255.0 alpha:1.0];
}

@interface RedeyeOnboardRoot : NSView
@end
@implementation RedeyeOnboardRoot
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirty { (void)dirty; [rgb(0x17191C) setFill]; NSRectFill(self.bounds); }
@end

// The mark: two capture corners and a red dot.
@interface RedeyeMarkView : NSView
@end
@implementation RedeyeMarkView
- (BOOL)isFlipped { return YES; }
- (NSSize)intrinsicContentSize { return NSMakeSize(56, 56); }
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    CGFloat k = self.bounds.size.width / 96.0;
    [NSColor.whiteColor set];
    NSBezierPath *p = [NSBezierPath bezierPath];
    p.lineWidth = 7 * k; p.lineCapStyle = NSLineCapStyleRound; p.lineJoinStyle = NSLineJoinStyleRound;
    [p moveToPoint:NSMakePoint(12 * k, 40 * k)]; [p lineToPoint:NSMakePoint(12 * k, 12 * k)];
    [p lineToPoint:NSMakePoint(40 * k, 12 * k)];
    [p moveToPoint:NSMakePoint(84 * k, 56 * k)]; [p lineToPoint:NSMakePoint(84 * k, 84 * k)];
    [p lineToPoint:NSMakePoint(56 * k, 84 * k)];
    [p stroke];
    [rgb(0xFF5A5F) setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(31 * k, 31 * k, 34 * k, 34 * k)] fill];
}
@end

// Where you are: three short lines, the current one red.
@interface RedeyeStepsView : NSView
@property NSInteger index;
@end
@implementation RedeyeStepsView
- (BOOL)isFlipped { return YES; }
- (NSSize)intrinsicContentSize { return NSMakeSize(3 * 32 + 2 * 6, 3); }
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    for (NSInteger i = 0; i < 3; i++) {
        [(i == self.index ? rgb(0xFF5A5F) : rgb(0x3A3E46)) setFill];
        [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(i * 38, 0, 32, 3) xRadius:1.5 yRadius:1.5] fill];
    }
}
@end

// A button drawn the same whether or not the window is active: red fill for the main action,
// a quiet outline for the other.
@interface RedeyeButton : NSButton
@property BOOL main;
@end
@implementation RedeyeButton
- (BOOL)isFlipped { return YES; }
- (NSDictionary *)attrs {
    return @{ NSFontAttributeName: [NSFont systemFontOfSize:14 weight:NSFontWeightMedium],
              NSForegroundColorAttributeName: NSColor.whiteColor };
}
- (NSSize)intrinsicContentSize {
    return NSMakeSize(ceil([self.title sizeWithAttributes:[self attrs]].width) + 36, 36);
}
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:8 yRadius:8];
    BOOL down = self.isHighlighted;
    if (self.main) { [(down ? rgb(0xA92B30) : rgb(0xC7353A)) setFill]; [p fill]; }
    else { [(down ? rgb(0x2A2D33) : rgb(0x1E2024)) setFill]; [p fill]; [rgb(0x3A3E46) setStroke]; [p stroke]; }
    if (self.image) {   // an icon in place of words
        NSSize is = self.image.size;
        [self.image drawInRect:NSMakeRect(round((self.bounds.size.width - is.width) / 2), round((self.bounds.size.height - is.height) / 2), is.width, is.height)
                      fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
        return;
    }
    NSSize ts = [self.title sizeWithAttributes:[self attrs]];
    [self.title drawAtPoint:NSMakePoint((self.bounds.size.width - ts.width) / 2, (self.bounds.size.height - ts.height) / 2 - 0.5)
             withAttributes:[self attrs]];
    if (self.window.firstResponder == self) {
        [NSColor.whiteColor setStroke];
        NSBezierPath *f = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 2.5, 2.5) xRadius:6 yRadius:6];
        f.lineWidth = 1; [f stroke];
    }
}
@end

static RedeyeButton *button(id target, SEL action, BOOL main) {
    RedeyeButton *b = [[RedeyeButton alloc] initWithFrame:NSZeroRect];
    b.main = main; b.target = target; b.action = action; b.bordered = NO; b.title = @"";
    b.translatesAutoresizingMaskIntoConstraints = NO;
    return b;
}

@interface RedeyeOnboardTarget : NSObject <NSWindowDelegate>
@end
@implementation RedeyeOnboardTarget
- (void)primary:(id)s { (void)s; redeye_post_action(ONB_BASE + ONB_PRIMARY, 0); }
- (void)secondary:(id)s { (void)s; redeye_post_action(ONB_BASE + ONB_SECONDARY, 0); }
- (void)check:(id)s { (void)s; redeye_post_action(ONB_BASE + ONB_CHECK, 0); }
- (void)tick:(id)s { (void)s; redeye_post_action(ONB_BASE + ONB_TICK, 1); }
- (BOOL)windowShouldClose:(NSWindow *)w { (void)w; redeye_post_action(ONB_BASE + ONB_CLOSE, 0); return NO; }
@end

static NSWindow *g_win;
static RedeyeOnboardTarget *g_target;
static RedeyeStepsView *g_steps;
static NSTextField *g_title, *g_body, *g_count;
static NSButton *g_primary, *g_secondary, *g_check;
static NSTimer *g_timer;

static NSString *str(const uint8_t *p, size_t n) {
    return [[NSString alloc] initWithBytes:p length:n encoding:NSUTF8StringEncoding] ?: @"";
}

static NSTextField *label(CGFloat size, NSFontWeight weight, NSColor *color) {
    NSTextField *t = [NSTextField wrappingLabelWithString:@""];
    t.font = [NSFont systemFontOfSize:size weight:weight];
    t.textColor = color;
    t.selectable = NO;
    t.translatesAutoresizingMaskIntoConstraints = NO;
    return t;
}

// Opens the window (hidden cards are filled by redeye_onboard_show). 0 ok, 2 not the main thread.
int32_t redeye_onboard_open(void) {
    if (!NSThread.isMainThread) return 2;
    if (g_win) { [NSApp activateIgnoringOtherApps:YES]; [g_win makeKeyAndOrderFront:nil]; [g_win orderFrontRegardless]; return 0; }
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSRect frame = NSMakeRect(0, 0, 560, 470);
        g_win = [[NSWindow alloc] initWithContentRect:frame
                    styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskFullSizeContentView
                      backing:NSBackingStoreBuffered defer:NO];
        g_win.releasedWhenClosed = NO;
        g_win.title = T("Welcome to Redeye");
        g_win.titleVisibility = NSWindowTitleHidden;
        g_win.titlebarAppearsTransparent = YES;
        g_win.movableByWindowBackground = YES;
        g_win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        g_win.backgroundColor = rgb(0x17191C);
        g_target = [RedeyeOnboardTarget new];
        g_win.delegate = g_target;

        g_base_height = frame.size.height;
        RedeyeOnboardRoot *root = [[RedeyeOnboardRoot alloc] initWithFrame:frame];
        g_win.contentView = root;

        RedeyeMarkView *mark = [RedeyeMarkView new];
        mark.translatesAutoresizingMaskIntoConstraints = NO;
        g_steps = [RedeyeStepsView new];
        g_steps.translatesAutoresizingMaskIntoConstraints = NO;
        g_count = label(12, NSFontWeightRegular, rgb(0xA9ADB6));
        g_count.font = [NSFont monospacedDigitSystemFontOfSize:12 weight:NSFontWeightRegular];
        g_title = label(26, NSFontWeightSemibold, NSColor.whiteColor);
        g_body = label(14.5, NSFontWeightRegular, rgb(0xD5D7DC));

        g_check = [NSClassFromString(@"RedeyeCheck") new];
        [g_check setButtonType:NSButtonTypeSwitch];
        g_check.bordered = NO;
        g_check.title = @"";
        g_check.target = g_target;
        g_check.action = @selector(check:);
        g_check.focusRingType = NSFocusRingTypeNone;
        // Wrapped text has to know its width for the window to size itself to the card.
        g_title.preferredMaxLayoutWidth = frame.size.width - 88;
        g_body.preferredMaxLayoutWidth = frame.size.width - 88;
        g_check.translatesAutoresizingMaskIntoConstraints = NO;
        g_primary = button(g_target, @selector(primary:), YES);
        g_primary.keyEquivalent = @"\r";
        g_secondary = button(g_target, @selector(secondary:), NO);

        for (NSView *v in @[mark, g_steps, g_count, g_title, g_body, g_check, g_primary, g_secondary]) [root addSubview:v];
        const CGFloat m = 44;
        [NSLayoutConstraint activateConstraints:@[
            [mark.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:m],
            [mark.topAnchor constraintEqualToAnchor:root.topAnchor constant:52],
            [mark.widthAnchor constraintEqualToConstant:56], [mark.heightAnchor constraintEqualToConstant:56],
            [g_steps.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:m],
            [g_steps.topAnchor constraintEqualToAnchor:mark.bottomAnchor constant:30],
            [g_steps.widthAnchor constraintEqualToConstant:108], [g_steps.heightAnchor constraintEqualToConstant:3],
            [g_count.leadingAnchor constraintEqualToAnchor:g_steps.trailingAnchor constant:12],
            [g_count.centerYAnchor constraintEqualToAnchor:g_steps.centerYAnchor],
            [g_title.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:m],
            [g_title.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-m],
            [g_title.topAnchor constraintEqualToAnchor:g_steps.bottomAnchor constant:22],
            [g_body.leadingAnchor constraintEqualToAnchor:g_title.leadingAnchor],
            [g_body.trailingAnchor constraintEqualToAnchor:g_title.trailingAnchor],
            [g_body.topAnchor constraintEqualToAnchor:g_title.bottomAnchor constant:14],
            [g_primary.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-m],
            [g_primary.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-32],
            [g_secondary.trailingAnchor constraintEqualToAnchor:g_primary.leadingAnchor constant:-10],
            [g_secondary.centerYAnchor constraintEqualToAnchor:g_primary.centerYAnchor],
            // The checkbox has its own line above the buttons: translations are longer.
            [g_check.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:m],
            [g_check.trailingAnchor constraintLessThanOrEqualToAnchor:root.trailingAnchor constant:-m],
            [g_check.heightAnchor constraintEqualToConstant:22],
            [g_check.bottomAnchor constraintEqualToAnchor:g_primary.topAnchor constant:-18],
            [g_check.topAnchor constraintGreaterThanOrEqualToAnchor:g_body.bottomAnchor constant:22],
        ]];

        g_timer = [NSTimer timerWithTimeInterval:1.0 target:g_target selector:@selector(tick:) userInfo:nil repeats:YES];
        [NSRunLoop.mainRunLoop addTimer:g_timer forMode:NSRunLoopCommonModes];
        if (!getenv("REDEYE_ONBOARD_HIDDEN")) {
            // A menu bar app is not allowed to take focus when it starts, so without this the
            // window opens behind whatever is in front. Float it and order it front regardless.
            g_win.level = NSFloatingWindowLevel;
            [g_win center];
            [NSApp activateIgnoringOtherApps:YES];
            [g_win makeKeyAndOrderFront:nil];
            [g_win orderFrontRegardless];
        }
        return 0;
    }
}

// Fills the card. Empty `secondary` or `check` hides that control.
void redeye_onboard_show(uint32_t index, const uint8_t *title, size_t title_len,
                         const uint8_t *body, size_t body_len,
                         const uint8_t *primary, size_t primary_len,
                         const uint8_t *secondary, size_t secondary_len,
                         const uint8_t *check, size_t check_len, int32_t check_on) {
    if (!g_win) return;
    @autoreleasepool {
        g_steps.index = index;
        g_steps.needsDisplay = YES;
        g_count.stringValue = [NSString stringWithFormat:T("%u of 3"), index + 1];
        g_title.stringValue = TR(str(title, title_len));
        NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
        ps.lineSpacing = 4;
        ps.paragraphSpacing = 2;
        g_body.attributedStringValue = [[NSAttributedString alloc] initWithString:TR(str(body, body_len))
            attributes:@{ NSFontAttributeName: g_body.font, NSForegroundColorAttributeName: rgb(0xD5D7DC),
                          NSParagraphStyleAttributeName: ps }];
        g_primary.title = TR(str(primary, primary_len));
        g_secondary.title = TR(str(secondary, secondary_len));
        [g_primary invalidateIntrinsicContentSize]; [g_secondary invalidateIntrinsicContentSize];
        g_primary.needsDisplay = YES; g_secondary.needsDisplay = YES;
        g_secondary.hidden = secondary_len == 0;
        g_check.title = TR(str(check, check_len));
        g_check.hidden = check_len == 0;
        g_check.state = check_on ? NSControlStateValueOn : NSControlStateValueOff;
        [g_check invalidateIntrinsicContentSize];
        // Grow the window when this card's text needs more room than the usual size.
        NSView *root = g_win.contentView;
        CGFloat need = MAX(g_base_height, ceil(root.fittingSize.height));
        NSRect f = g_win.frame;
        NSRect want = [g_win frameRectForContentRect:NSMakeRect(0, 0, root.frame.size.width, need)];
        if (fabs(want.size.height - f.size.height) > 0.5) {
            f.origin.y -= want.size.height - f.size.height;
            f.size.height = want.size.height;
            [g_win setFrame:f display:YES];
        }
    }
}

void redeye_onboard_close(void) {
    @autoreleasepool {
        [g_timer invalidate]; g_timer = nil;
        [g_win orderOut:nil];
        g_win = nil;
    }
}

// Writes the window's content as a PNG (for the docs and for checking the layout). 0 on success.
int32_t redeye_onboard_snapshot(const uint8_t *path, size_t len) {
    if (!g_win) return 1;
    @autoreleasepool {
        NSView *v = g_win.contentView;
        [v layoutSubtreeIfNeeded];
        NSBitmapImageRep *rep = redeye_snapshot_rep(v);
        if (!rep) return 1;
        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        return [png writeToFile:str(path, len) atomically:YES] ? 0 : 1;
    }
}

void redeye_open_privacy_settings(void) {
    @autoreleasepool {
        NSURL *u = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture"];
        [NSWorkspace.sharedWorkspace openURL:u];
    }
}

// Quits and starts Redeye again, which is when macOS applies a new screen recording grant.
void redeye_relaunch(void) {
    @autoreleasepool {
        NSString *bundle = NSBundle.mainBundle.bundlePath;
        NSTask *t = [NSTask new];
        t.executableURL = [NSURL fileURLWithPath:@"/bin/sh"];
        if ([bundle.pathExtension isEqualToString:@"app"]) {
            t.arguments = @[@"-c", @"sleep 0.6; /usr/bin/open \"$0\"", bundle];
        } else {
            t.arguments = @[@"-c", @"sleep 0.6; \"$0\" app &", NSBundle.mainBundle.executablePath ?: @""];
        }
        [t launchAndReturnError:nil];
        exit(0);
    }
}

// ---------------------------------------------------------------------------------------------
// Settings window. It shows what redeye_menu_state gives it and posts the same action codes as
// the menu; the core flips the settings and stores them.

enum { ACT_COPY = 3, ACT_SAVE = 4, ACT_CHOOSE = 5, ACT_OPEN = 6, ACT_LOGIN = 7, ACT_PERMISSION = 8, ACT_GUIDE = 10 };

extern NSString *g_redeye_version;

@interface RedeyeSettingsRoot : NSView
@end
@implementation RedeyeSettingsRoot
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    [rgb(0x17191C) setFill]; NSRectFill(self.bounds);
    [rgb(0x2A2D33) setFill];
    for (NSNumber *y in @[@214, @398, @576]) NSRectFill(NSMakeRect(36, y.doubleValue, self.bounds.size.width - 72, 1));
}
@end

static RedeyeButton *g_set_keys;
static CGFloat g_set_right;
static NSString *g_set_display;
static id g_set_monitor;
extern char g_redeye_shortcut_pending[96];
void redeye_shortcut_suspend(void);
void redeye_shortcut_resume(void);
void redeye_settings_shortcut(NSString *display);
enum { ACT_SHORTCUT = 12 };

@interface RedeyeSettingsTarget : NSObject
@end

static void keys_title(NSString *t);
static void record_stop(void);

NSString *redeye_key_name(unsigned short code);

@implementation RedeyeSettingsTarget
- (void)pick:(NSControl *)s { redeye_post_action((uint32_t)s.tag, 0); }
// Click the shortcut, then type the new one. Esc keeps the old one.
- (void)record:(id)s {
    (void)s;
    if (g_set_monitor) { record_stop(); return; }
    redeye_shortcut_suspend();
    keys_title(T("Type shortcut…"));
    g_set_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent *(NSEvent *e) {
        if (e.keyCode == 53) { record_stop(); return nil; }
        NSEventModifierFlags f = e.modifierFlags;
        NSString *name = redeye_key_name(e.keyCode);
        // A shortcut needs Command, Control or Option; Shift alone would swallow typing.
        if (!name || (f & (NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption)) == 0) { NSBeep(); return nil; }
        NSMutableString *spec = [NSMutableString new];
        if (f & NSEventModifierFlagControl) [spec appendString:@"ctrl+"];
        if (f & NSEventModifierFlagOption) [spec appendString:@"alt+"];
        if (f & NSEventModifierFlagShift) [spec appendString:@"shift+"];
        if (f & NSEventModifierFlagCommand) [spec appendString:@"cmd+"];
        [spec appendString:name];
        snprintf(g_redeye_shortcut_pending, sizeof g_redeye_shortcut_pending, "%s", spec.UTF8String);
        [NSEvent removeMonitor:g_set_monitor]; g_set_monitor = nil;
        redeye_post_action(ACT_SHORTCUT, 0);
        return nil;
    }];
}
@end

static void keys_title(NSString *t) {
    if (!g_set_keys) return;
    g_set_keys.title = t;
    CGFloat w = MAX(64, g_set_keys.intrinsicContentSize.width - 8);
    g_set_keys.frame = NSMakeRect(g_set_right - w, 109, w, 30);
    g_set_keys.needsDisplay = YES;
}

static void record_stop(void) {
    if (g_set_monitor) { [NSEvent removeMonitor:g_set_monitor]; g_set_monitor = nil; }
    redeye_shortcut_resume();
    keys_title(g_set_display ?: @"⌘⇧2");
}

// Shows the current shortcut (called whenever it is registered).
void redeye_settings_shortcut(NSString *display) {
    g_set_display = display;
    keys_title(display);
}

static NSWindow *g_set;
static RedeyeSettingsTarget *g_set_target;
static NSButton *g_set_copy, *g_set_save, *g_set_login;
static NSTextField *g_set_folder, *g_set_perm;
static RedeyeButton *g_set_allow;
static NSButton *g_set_loupe, *g_set_history;
static int32_t g_set_history_on = 1;
enum { ACT_HISTORY_KEEP = 22, FLAG_HISTORY = 4 };
static int g_set_loupe_on = 1;
enum { ACT_LOUPE = 17, ACT_YOLO = 18, ACT_AUTO_UPDATE = 21, FLAG_MAGNIFIER = 1, FLAG_AGENTS_FREE = 2, FLAG_AUTO_UPDATE = 3 };
static NSButton *g_set_update;
static int g_set_update_on = 1;
static NSButton *g_set_yolo;
static int g_set_yolo_on = 0;

// Shows an on/off setting that has no other channel. 1 = the magnifier.
void redeye_settings_flag(uint32_t which, int32_t on) {
    @autoreleasepool {
        if (which == FLAG_AGENTS_FREE) {
            g_set_yolo_on = on;
            g_set_yolo.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        }
        if (which == FLAG_AUTO_UPDATE) {
            g_set_update_on = on;
            g_set_update.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        }
        if (which == FLAG_HISTORY) {
            g_set_history_on = on;
            g_set_history.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        }
        if (which == FLAG_MAGNIFIER) {
            g_set_loupe_on = on;
            g_set_loupe.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        }
    }
}
// Linux only (a keybind handing a capture to the running tray app); here the hotkey is ours.
static NSButton *g_set_icon;
static int g_set_icon_on = 1;
enum { ACT_ICON = 15 };

// Keeps the Settings checkbox in step with the menu bar icon.
void redeye_settings_icon(int32_t on) {
    @autoreleasepool {
        g_set_icon_on = on;
        g_set_icon.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    }
}

static NSTextField *plain(NSView *root, NSString *text, CGFloat size, NSFontWeight weight, NSColor *color, NSRect frame) {
    NSTextField *t = [NSTextField labelWithString:text];
    t.font = [NSFont systemFontOfSize:size weight:weight];
    t.textColor = color;
    t.frame = frame;
    t.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [root addSubview:t];
    return t;
}

// A checkbox in Redeye's look, drawn here so it is the same on every display density: a filled
// red box with a white check when on, an outlined box when off.
@interface RedeyeCheck : NSButton
@end
@implementation RedeyeCheck
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    BOOL on = self.state == NSControlStateValueOn;
    NSRect box = NSMakeRect(1, (self.bounds.size.height - 16) / 2, 16, 16);
    NSBezierPath *shape = [NSBezierPath bezierPathWithRoundedRect:box xRadius:4 yRadius:4];
    if (on) {
        [rgb(0xC7353A) setFill]; [shape fill];
        NSBezierPath *tick = [NSBezierPath bezierPath];
        [tick moveToPoint:NSMakePoint(NSMinX(box) + 4.2, NSMidY(box) + 0.4)];
        [tick lineToPoint:NSMakePoint(NSMinX(box) + 7.0, NSMidY(box) + 3.2)];
        [tick lineToPoint:NSMakePoint(NSMinX(box) + 11.8, NSMidY(box) - 3.0)];
        tick.lineWidth = 1.8; tick.lineCapStyle = NSLineCapStyleRound; tick.lineJoinStyle = NSLineJoinStyleRound;
        [NSColor.whiteColor setStroke]; [tick stroke];
    } else {
        [rgb(0x23262B) setFill]; [shape fill];
        NSBezierPath *edge = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(box, 0.5, 0.5) xRadius:3.5 yRadius:3.5];
        [rgb(0x3A3E46) setStroke]; [edge stroke];
    }
    NSDictionary *a = @{ NSFontAttributeName: [NSFont systemFontOfSize:14],
                         NSForegroundColorAttributeName: self.isEnabled ? NSColor.whiteColor : rgb(0x8A8D94) };
    NSSize ts = [self.title sizeWithAttributes:a];
    [self.title drawAtPoint:NSMakePoint(26, (self.bounds.size.height - ts.height) / 2) withAttributes:a];
    if (self.window.firstResponder == self && self.window.isKeyWindow) {
        [rgb(0xFF5A5F) setStroke];
        [[NSBezierPath bezierPathWithRoundedRect:NSInsetRect(box, -2, -2) xRadius:6 yRadius:6] stroke];
    }
}
- (void)setState:(NSControlStateValue)state { [super setState:state]; [self setNeedsDisplay:YES]; }
- (NSSize)intrinsicContentSize {
    NSSize ts = [self.title sizeWithAttributes:@{ NSFontAttributeName: [NSFont systemFontOfSize:14] }];
    return NSMakeSize(ceil(ts.width) + 30, 22);
}
@end

static NSButton *toggle(NSView *root, NSString *title, NSInteger tag, CGFloat y) {
    RedeyeCheck *b = [RedeyeCheck new];
    [b setButtonType:NSButtonTypeSwitch];
    b.bordered = NO;
    b.title = title;
    b.target = g_set_target;
    b.action = @selector(pick:);
    b.focusRingType = NSFocusRingTypeNone;
    b.tag = tag;
    b.font = [NSFont systemFontOfSize:14];
    b.frame = NSMakeRect(36, y, 440, 22);
    [root addSubview:b];
    return b;
}

static RedeyeButton *quiet(NSView *root, NSString *title, NSInteger tag, CGFloat right, CGFloat y) {
    RedeyeButton *b = button(g_set_target, @selector(pick:), NO);
    b.translatesAutoresizingMaskIntoConstraints = YES;
    b.title = title;
    b.tag = tag;
    CGFloat w = b.intrinsicContentSize.width - 8;
    b.frame = NSMakeRect(right - w, y, w, 30);
    [root addSubview:b];
    return b;
}

static void settings_snapshot(void) {
    const char *path = getenv("REDEYE_SETTINGS_SNAPSHOT");
    if (!path || !g_set) return;
    NSView *v = g_set.contentView;
    [v layoutSubtreeIfNeeded];
    NSBitmapImageRep *rep = redeye_snapshot_rep(v);
    [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(path) atomically:YES];
}

// Called from redeye_menu_state so the window always shows the stored settings.
void redeye_settings_state(int32_t copy, int32_t save, int32_t login, int32_t allowed, NSString *folder) {
    if (!g_set) return;
    g_set_copy.state = copy ? NSControlStateValueOn : NSControlStateValueOff;
    g_set_save.state = save ? NSControlStateValueOn : NSControlStateValueOff;
    g_set_login.state = login ? NSControlStateValueOn : NSControlStateValueOff;
    g_set_folder.stringValue = folder.stringByAbbreviatingWithTildeInPath;
    g_set_folder.textColor = save ? rgb(0xD5D7DC) : rgb(0x8A8F99);
    g_set_perm.stringValue = allowed ? T("Screen recording is allowed") : T("Screen recording is not allowed yet");
    g_set_allow.hidden = allowed != 0;
    settings_snapshot();
}

int redeye_settings_shown(void) { return g_set.visible; }

// Opens Settings, or brings it forward. 0 ok, 2 not the main thread.
int32_t redeye_settings_open(void) {
    if (!NSThread.isMainThread) return 2;
    @autoreleasepool {
        if (!g_set) {
            [NSApplication sharedApplication];
            const CGFloat W = 520, H = 642, R = W - 36;
            NSRect frame = NSMakeRect(0, 0, W, H);
            g_set = [[NSWindow alloc] initWithContentRect:frame
                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskFullSizeContentView
                          backing:NSBackingStoreBuffered defer:NO];
            g_set.releasedWhenClosed = NO;
            g_set.title = T("Redeye Settings");
            g_set.titleVisibility = NSWindowTitleHidden;
            g_set.titlebarAppearsTransparent = YES;
            g_set.movableByWindowBackground = YES;
            g_set.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
            g_set.backgroundColor = rgb(0x17191C);
            g_set_target = [RedeyeSettingsTarget new];
            RedeyeSettingsRoot *root = [[RedeyeSettingsRoot alloc] initWithFrame:frame];
            g_set.contentView = root;
            NSColor *head = rgb(0xA9ADB6), *text = rgb(0xE6E8EC);

            plain(root, T("Settings"), 22, NSFontWeightSemibold, NSColor.whiteColor, NSMakeRect(36, 40, 300, 28));
            NSTextField *ver = plain(root, [NSString stringWithFormat:@"Redeye %@", g_redeye_version ?: @""], 12,
                                     NSFontWeightRegular, head, NSMakeRect(R - 160, 48, 160, 16));
            ver.alignment = NSTextAlignmentRight;

            plain(root, T("Capture"), 12, NSFontWeightMedium, head, NSMakeRect(36, 90, 300, 16));
            plain(root, T("Capture an area, a window or the whole screen"), 14, NSFontWeightRegular, text, NSMakeRect(36, 114, 360, 20));
            g_set_keys = button(g_set_target, @selector(record:), NO);
            g_set_keys.translatesAutoresizingMaskIntoConstraints = YES;
            g_set_keys.toolTip = T("Click, then type the new shortcut");
            [root addSubview:g_set_keys];
            g_set_right = R;
            redeye_settings_shortcut(g_set_display ?: @"⌘⇧2");

            g_set_loupe = toggle(root, T("Show the magnifier while picking"), ACT_LOUPE, 146);
            g_set_loupe.state = g_set_loupe_on ? NSControlStateValueOn : NSControlStateValueOff;
            g_set_loupe.toolTip = T("Off: only the crosshair pointer");
            g_set_yolo = toggle(root, T("Let agents capture without asking"), ACT_YOLO, 176);
            g_set_yolo.state = g_set_yolo_on ? NSControlStateValueOn : NSControlStateValueOff;
            g_set_yolo.toolTip = T("Agent requests take the whole screen at once: no card, no picking. Still logged.");

            plain(root, T("After capture"), 12, NSFontWeightMedium, head, NSMakeRect(36, 232, 300, 16));
            g_set_copy = toggle(root, T("Copy to clipboard"), ACT_COPY, 256);
            g_set_save = toggle(root, T("Also save a file every time"), ACT_SAVE, 286);
            g_set_folder = plain(root, @"", 13, NSFontWeightRegular, text, NSMakeRect(58, 322, 250, 18));
            RedeyeButton *open = quiet(root, T("Open"), ACT_OPEN, R, 316);
            quiet(root, T("Choose…"), ACT_CHOOSE, NSMinX(open.frame) - 8, 316);

            g_set_history = toggle(root, T("Keep the last 20 screenshots"), ACT_HISTORY_KEEP, 352);
            g_set_history.state = g_set_history_on ? NSControlStateValueOn : NSControlStateValueOff;
            g_set_history.toolTip = T("On this computer only, for Screenshot History. Turning it off deletes them.");

            plain(root, T("System"), 12, NSFontWeightMedium, head, NSMakeRect(36, 416, 300, 16));
            g_set_login = toggle(root, T("Start Redeye at login"), ACT_LOGIN, 440);
            g_set_icon = toggle(root, T("Show Redeye in the menu bar"), ACT_ICON, 470);
            g_set_icon.state = g_set_icon_on ? NSControlStateValueOn : NSControlStateValueOff;
            g_set_icon.toolTip = T("When hidden, open Redeye again from your launcher to get back to Settings");
            g_set_update = toggle(root, T("Update automatically"), ACT_AUTO_UPDATE, 500);
            g_set_update.state = g_set_update_on ? NSControlStateValueOn : NSControlStateValueOff;
            g_set_update.toolTip = T("Off: only when you choose Check for Updates");
            g_set_perm = plain(root, @"", 14, NSFontWeightRegular, text, NSMakeRect(36, 536, 300, 20));
            g_set_allow = quiet(root, T("Open System Settings"), ACT_PERMISSION, R, 531);

            { RedeyeButton *guide = quiet(root, T("Show Welcome Guide"), ACT_GUIDE, 36 + 170, 594); NSRect gf = guide.frame; gf.origin.x = 32; guide.frame = gf; }
        }
        if (!getenv("REDEYE_ONBOARD_HIDDEN")) {
            g_set.level = NSFloatingWindowLevel;
            if (!g_set.visible) [g_set center];
            [NSApp activateIgnoringOtherApps:YES];
            [g_set makeKeyAndOrderFront:nil];
            [g_set orderFrontRegardless];
        }
        return 0;
    }
}

void redeye_settings_close(void) {
    @autoreleasepool {
        if (g_set_monitor) record_stop(); [g_set orderOut:nil];
    }
}

// Shared with the corner preview (thumb_mac.m).
// A bitmap for documentation pictures of a view, at two pixels per point whatever the screen is,
// so the pictures stay sharp on high-density displays.
static void sharpen(NSView *v) {
    // Controls that draw through a layer keep the screen's density unless told otherwise.
    if (v.layer) { v.layer.contentsScale = 2; [v.layer setNeedsDisplay]; }
    [v setNeedsDisplay:YES];
    for (NSView *c in v.subviews) sharpen(c);
}

NSBitmapImageRep *redeye_snapshot_rep(NSView *v) {
    sharpen(v);
    [v displayIfNeeded];
    NSSize s = v.bounds.size;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
        pixelsWide:(NSInteger)(s.width * 2) pixelsHigh:(NSInteger)(s.height * 2) bitsPerSample:8
        samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace
        bytesPerRow:0 bitsPerPixel:0];
    rep.size = s;
    // Draw the views straight into the double-density bitmap; caching through the window
    // would bring the screen's density with it.
    NSGraphicsContext *g = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [v displayRectIgnoringOpacity:v.bounds inContext:g];
    [g flushGraphics];
    return rep;
}

NSColor *redeye_rgb(uint32_t hex) { return rgb(hex); }
NSButton *redeye_ui_button(id target, SEL action, BOOL main) { return button(target, action, main); }
