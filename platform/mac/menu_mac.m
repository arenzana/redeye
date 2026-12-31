// The menu bar item on macOS. It shows state the core gives it and reports which item was chosen;
// what each choice does is decided in src/app.blood.
#import <AppKit/AppKit.h>
NSString *redeye_T(const char *english);
#define T(s) redeye_T(s)

#import <Carbon/Carbon.h>
#import <ServiceManagement/ServiceManagement.h>
#include <malloc/malloc.h>
#include <stdint.h>

enum {
    ACT_AREA = 1, ACT_SCREEN = 2, ACT_COPY = 3, ACT_SAVE = 4, ACT_CHOOSE = 5,
    ACT_OPEN = 6, ACT_LOGIN = 7, ACT_PERMISSION = 8, ACT_QUIT = 9, ACT_GUIDE = 10, ACT_SETTINGS = 11, ACT_SHORTCUT = 12,
    ACT_REOPEN = 13, ACT_LAUNCHED = 14, ACT_ICON = 15, ACT_UPDATE_TICK = 19, ACT_UPDATE_NOW = 20, ACT_HISTORY = 23, ACT_SCROLL = 24, ACT_ASK_SCREEN = 27, ACT_CLEAR = 28,
};

void redeye_settings_state(int32_t copy, int32_t save, int32_t login, int32_t allowed, NSString *folder);
NSString *g_redeye_version;

// Actions waiting for redeye_menu_event, oldest first: two that arrive together are both done.
static uint32_t g_waiting[16];
static int g_waiting_n;
int redeye_overlay_is_open(void);
void redeye_command_install(void);
void redeye_post_action(uint32_t action, int32_t only_if_idle);
void redeye_thumb_current(uint32_t which);
static NSStatusItem *g_item;

// Commands that wait to hear how the action they handed over ended (canvas_mac.m): by process id.
static struct { uint32_t action; int pid; } g_waiters[32];
static int g_waiters_n;
void redeye_handoff_answer(int pid, int code);

// Whether the app takes this action from a command; `pid` then hears how it ended.
int redeye_handoff_take(uint32_t action, int pid) {
    if (redeye_overlay_is_open() || g_waiters_n == 32) return 0;
    redeye_post_action(action, 0);
    for (int i = 0; i < g_waiting_n; i++) if (g_waiting[i] == action) {
        g_waiters[g_waiters_n].action = action; g_waiters[g_waiters_n++].pid = pid;
        return 1;
    }
    return 0;   // too much is waiting already
}

static NSArray<NSNumber *> *waiters_of(uint32_t action) {
    NSMutableArray<NSNumber *> *a = [NSMutableArray array];
    int n = 0;
    for (int i = 0; i < g_waiters_n; i++) {
        if (g_waiters[i].action == action) [a addObject:@(g_waiters[i].pid)];
        else g_waiters[n++] = g_waiters[i];
    }
    g_waiters_n = n;
    return a;
}

// The commands waiting for the action being done, taken over by whoever will answer them.
static NSArray<NSNumber *> *g_ask;
NSArray<NSNumber *> *redeye_handoff_waiters(void) { NSArray *a = g_ask; g_ask = nil; return a; }

void redeye_handoff_done(int32_t code) {
    @autoreleasepool { for (NSNumber *p in redeye_handoff_waiters()) redeye_handoff_answer(p.intValue, code); }
}
static NSMenuItem *g_perm;
static NSImage *g_icon;

static void wake(void) {
    NSEvent *e = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
                               modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                                     subtype:0 data1:0 data2:0];
    [NSApp postEvent:e atStart:NO];
}

// Queues an action for redeye_menu_event. With `only_if_idle`, drops it when one is waiting.
void redeye_post_action(uint32_t action, int32_t only_if_idle) {
    @autoreleasepool {
        if (only_if_idle && g_waiting_n) return;
        // The shortcut pressed again while a pick is open must not open another one after it.
        if (redeye_overlay_is_open() && (action == ACT_AREA || action == ACT_SCREEN || action == ACT_SCROLL || action == ACT_ASK_SCREEN)) return;
        // What a preview's buttons do carries the preview above the low byte: never the same thing twice.
        for (int i = 0; i < g_waiting_n; i++) if (g_waiting[i] == action) return;
        if (g_waiting_n < 16) g_waiting[g_waiting_n++] = action;
        wake();
    }
}

// Whether the person asked for something that has not been done yet; looking for an update is not that.
// Takes in what they did since the last call, so that an update being fetched never keeps them waiting.
int redeye_person_waits(void) {
    if (!g_item) return 0;   // a command, not the app
    @autoreleasepool {
        NSEvent *e;
        while ((e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]
                                         inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:e];
    }
    for (int i = 0; i < g_waiting_n; i++) {
        uint32_t a = g_waiting[i] & 0xFF;
        if (a != ACT_UPDATE_TICK && a != ACT_UPDATE_NOW && a != ACT_CLEAR) return 1;
    }
    return 0;
}

void redeye_settings_icon(int32_t on);
void redeye_handoff_listen(void);

// Opening Redeye again while it runs (from a launcher, Finder or Spotlight) asks for Settings.
// A first start that the user asked for (not a login item) is reported too, so the core can show
// Settings when the menu bar icon is hidden.
@interface RedeyeAppDelegate : NSObject <NSApplicationDelegate>
@end
@implementation RedeyeAppDelegate
- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    (void)app; (void)visible;
    redeye_post_action(ACT_REOPEN, 0);
    return NO;
}
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    (void)n;
    NSAppleEventDescriptor *e = NSAppleEventManager.sharedAppleEventManager.currentAppleEvent;
    BOOL login = [e paramDescriptorForKeyword:keyAEPropData].enumCodeValue == keyAELaunchedAsLogInItem;
    // Started by a command that needed the app: no window beyond what was asked for.
    if (!login && !getenv("REDEYE_QUIET_START")) redeye_post_action(ACT_LAUNCHED, 1);
}
@end
static RedeyeAppDelegate *g_delegate;

@interface RedeyeMenuTarget : NSObject
@end
@implementation RedeyeMenuTarget
- (void)pick:(NSMenuItem *)sender { redeye_post_action((uint32_t)sender.tag, 0); }
@end
static RedeyeMenuTarget *g_target;

static OSStatus on_hotkey(EventHandlerCallRef next, EventRef event, void *user) {
    (void)next; (void)event; (void)user;
    redeye_post_action(ACT_AREA, 0);
    return noErr;
}

// The menu bar mark: two capture corners and a dot. A template image, so macOS colors it.
static NSImage *mark(void) {
    NSImage *img = [NSImage imageWithSize:NSMakeSize(18, 18) flipped:YES drawingHandler:^BOOL(NSRect r) {
        (void)r;
        CGFloat k = 18.0 / 96.0;
        [NSColor.blackColor set];
        NSBezierPath *p = [NSBezierPath bezierPath];
        p.lineWidth = 8 * k; p.lineCapStyle = NSLineCapStyleRound; p.lineJoinStyle = NSLineJoinStyleRound;
        [p moveToPoint:NSMakePoint(20 * k, 44 * k)]; [p lineToPoint:NSMakePoint(20 * k, 20 * k)];
        [p lineToPoint:NSMakePoint(44 * k, 20 * k)];
        [p moveToPoint:NSMakePoint(76 * k, 52 * k)]; [p lineToPoint:NSMakePoint(76 * k, 76 * k)];
        [p lineToPoint:NSMakePoint(52 * k, 76 * k)];
        [p stroke];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(35 * k, 35 * k, 26 * k, 26 * k)] fill];
        return YES;
    }];
    img.template = YES;
    return img;
}

static NSMenuItem *add(NSMenu *menu, NSString *title, NSInteger tag) {
    NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:title action:@selector(pick:) keyEquivalent:@""];
    it.target = g_target;
    it.tag = tag;
    [menu addItem:it];
    return it;
}

// ---- The global shortcut. Its stored form is text such as "cmd+shift+2": modifiers (cmd, ctrl,
// alt or opt, shift) and one key name joined by +. The default is cmd+shift+2.
static EventHotKeyRef g_hotkey;
static UInt32 g_key = kVK_ANSI_2, g_mods = cmdKey | shiftKey;
static NSString *g_key_label = @"2";
static NSMenuItem *g_area;
char g_redeye_shortcut_pending[96];
void redeye_settings_shortcut(NSString *display);

// Key names and their key codes (positions on a US keyboard).
static NSDictionary<NSString *, NSNumber *> *key_codes(void) {
    static NSDictionary *d;
    if (!d) d = @{
        @"a": @0, @"s": @1, @"d": @2, @"f": @3, @"h": @4, @"g": @5, @"z": @6, @"x": @7, @"c": @8, @"v": @9,
        @"b": @11, @"q": @12, @"w": @13, @"e": @14, @"r": @15, @"y": @16, @"t": @17, @"1": @18, @"2": @19,
        @"3": @20, @"4": @21, @"6": @22, @"5": @23, @"=": @24, @"9": @25, @"7": @26, @"-": @27, @"8": @28,
        @"0": @29, @"]": @30, @"o": @31, @"u": @32, @"[": @33, @"i": @34, @"p": @35, @"l": @37, @"j": @38,
        @"'": @39, @"k": @40, @";": @41, @"\\": @42, @",": @43, @"/": @44, @"n": @45, @"m": @46, @".": @47,
        @"`": @50, @"space": @49, @"return": @36, @"tab": @48, @"delete": @51,
        @"left": @123, @"right": @124, @"down": @125, @"up": @126,
        @"f1": @122, @"f2": @120, @"f3": @99, @"f4": @118, @"f5": @96, @"f6": @97, @"f7": @98, @"f8": @100,
        @"f9": @101, @"f10": @109, @"f11": @103, @"f12": @111,
    };
    return d;
}

// The name of a key code, or nil when Redeye has no name for it.
NSString *redeye_key_name(unsigned short code) {
    return [key_codes() allKeysForObject:@(code)].firstObject;
}

static NSString *shortcut_display(void) {
    NSMutableString *d = [NSMutableString new];
    if (g_mods & controlKey) [d appendString:@"⌃"];
    if (g_mods & optionKey) [d appendString:@"⌥"];
    if (g_mods & shiftKey) [d appendString:@"⇧"];
    if (g_mods & cmdKey) [d appendString:@"⌘"];
    [d appendString:g_key_label];
    return d;
}

static bool hotkey_register(void) {
    if (g_hotkey) { UnregisterEventHotKey(g_hotkey); g_hotkey = NULL; }
    EventHotKeyID hk = { 'RDEY', 1 };
    return RegisterEventHotKey(g_key, g_mods, hk, GetApplicationEventTarget(), 0, &g_hotkey) == noErr;
}

// While Settings records a new shortcut the current one is off, so typing it does not capture.
void redeye_shortcut_suspend(void) { if (g_hotkey) { UnregisterEventHotKey(g_hotkey); g_hotkey = NULL; } }
void redeye_shortcut_resume(void) { hotkey_register(); }

// Registers the shortcut in `spec` (empty = the default) and shows it in the menu and Settings.
// 0 ok, 1 when the text is not a shortcut or the system refuses it (another app has it).
int32_t redeye_shortcut_set(const uint8_t *spec, size_t len) {
    @autoreleasepool {
        UInt32 key = kVK_ANSI_2, mods = cmdKey | shiftKey;
        NSString *label = @"2";
        if (len > 0) {
            NSString *s = [[[NSString alloc] initWithBytes:spec length:len encoding:NSUTF8StringEncoding] lowercaseString];
            // "+" separates the parts; a trailing "+" would be the plus key itself, which has no name here.
            NSArray<NSString *> *parts = [s componentsSeparatedByString:@"+"];
            mods = 0;
            NSNumber *code = nil;
            for (NSString *raw in parts) {
                NSString *p = [raw stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
                if ([p isEqual:@"cmd"] || [p isEqual:@"command"] || [p isEqual:@"super"]) mods |= cmdKey;
                else if ([p isEqual:@"ctrl"] || [p isEqual:@"control"]) mods |= controlKey;
                else if ([p isEqual:@"alt"] || [p isEqual:@"opt"] || [p isEqual:@"option"]) mods |= optionKey;
                else if ([p isEqual:@"shift"]) mods |= shiftKey;
                else if (!code && key_codes()[p]) { code = key_codes()[p]; label = p; }
                else return 1;
            }
            if (!code || (mods & (cmdKey | controlKey | optionKey)) == 0) return 1;
            key = code.unsignedIntValue;
            label = label.length == 1 ? label.uppercaseString : label.capitalizedString;
        }
        UInt32 old_key = g_key, old_mods = g_mods; NSString *old_label = g_key_label;
        g_key = key; g_mods = mods; g_key_label = label;
        bool ok = hotkey_register();
        if (!ok) { g_key = old_key; g_mods = old_mods; g_key_label = old_label; hotkey_register(); }
        NSEventModifierFlags f = 0;
        if (g_mods & cmdKey) f |= NSEventModifierFlagCommand;
        if (g_mods & shiftKey) f |= NSEventModifierFlagShift;
        if (g_mods & optionKey) f |= NSEventModifierFlagOption;
        if (g_mods & controlKey) f |= NSEventModifierFlagControl;
        g_area.keyEquivalent = g_key_label.length == 1 ? g_key_label.lowercaseString : @"";
        g_area.keyEquivalentModifierMask = f;
        redeye_settings_shortcut(shortcut_display());
        return ok ? 0 : 1;
    }
}

// The shortcut Settings just recorded, in stored form. Returns its length, 0 if none.
int64_t redeye_shortcut_take(uint8_t *out, size_t cap) {
    @autoreleasepool {
        size_t n = strlen(g_redeye_shortcut_pending);
        if (n == 0 || n > cap) return 0;
        memcpy(out, g_redeye_shortcut_pending, n);
        g_redeye_shortcut_pending[0] = 0;
        return (int64_t)n;
    }
}

// 1 when running from inside an .app bundle (as opposed to a bare binary in a terminal).
int32_t redeye_in_bundle(void) {
    @autoreleasepool {
        NSString *p = NSBundle.mainBundle.bundlePath;
        return [p.pathExtension isEqualToString:@"app"] ? 1 : 0;
    }
}

// Creates the menu bar item and registers the global shortcut (Cmd+Shift+2).
// 0 ok, 2 not on the main thread. Bit 16 set: the shortcut is taken by something else.
int32_t redeye_menu_open(const uint8_t *version, size_t len) {
    if (!NSThread.isMainThread) return 2;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        g_delegate = [RedeyeAppDelegate new];
        NSApp.delegate = g_delegate;
        [NSApp finishLaunching];
        redeye_command_install();
        g_target = [RedeyeMenuTarget new];
        g_icon = mark();
        g_item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
        g_item.button.image = g_icon;
        g_item.button.imagePosition = NSImageLeft;
        g_item.button.toolTip = @"Redeye";

        // Look for a new version shortly after starting, then every six hours. Only when idle:
        // a tick that arrives during a capture is dropped and the next one tries again.
        NSTimeInterval first = getenv("REDEYE_UPDATE_URL") ? 5 : 90;
        [NSTimer scheduledTimerWithTimeInterval:first repeats:NO block:^(NSTimer *t) { redeye_post_action(ACT_UPDATE_TICK, 1); }];
        [NSTimer scheduledTimerWithTimeInterval:6 * 3600 repeats:YES block:^(NSTimer *t) { redeye_post_action(ACT_UPDATE_TICK, 1); }];

        redeye_handoff_listen();

        NSMenu *menu = [NSMenu new];
        menu.autoenablesItems = NO;
        g_area = add(menu, T("Capture Area or Window"), ACT_AREA);
        add(menu, T("Capture Whole Screen"), ACT_SCREEN);
        add(menu, T("Scrolling Capture"), ACT_SCROLL);
        add(menu, T("Screenshot History"), ACT_HISTORY);
        [menu addItem:NSMenuItem.separatorItem];
        // Shown only while the screen recording permission is missing.
        g_perm = add(menu, T("Allow Screen Recording…"), ACT_PERMISSION);
        add(menu, T("Open Folder"), ACT_OPEN);
        NSMenuItem *settings = add(menu, T("Settings…"), ACT_SETTINGS);
        settings.keyEquivalent = @",";
        [menu addItem:NSMenuItem.separatorItem];
        g_redeye_version = [[NSString alloc] initWithBytes:version length:len encoding:NSUTF8StringEncoding];
        NSMenuItem *about = [[NSMenuItem alloc] initWithTitle:[NSString stringWithFormat:@"Redeye %@", g_redeye_version ?: @""]
                                                       action:nil keyEquivalent:@""];
        about.enabled = NO;
        [menu addItem:about];
        add(menu, T("Check for Updates…"), ACT_UPDATE_NOW);
        add(menu, T("Quit Redeye"), ACT_QUIT);
        g_item.menu = menu;

        EventTypeSpec spec = { kEventClassKeyboard, kEventHotKeyPressed };
        InstallApplicationEventHandler(&on_hotkey, 1, &spec, NULL, NULL);
        return 0;
    }
}

// Shows the current settings in the menu. `allowed` is the screen recording grant.
void redeye_menu_state(int32_t copy, int32_t save, int32_t login, int32_t allowed,
                       const uint8_t *folder, size_t len) {
    @autoreleasepool {
        g_perm.hidden = allowed != 0;
        NSString *f = [[NSString alloc] initWithBytes:folder length:len encoding:NSUTF8StringEncoding] ?: @"";
        redeye_settings_state(copy, save, login, allowed, f);
    }
}

// Shows or hides the menu bar icon.
void redeye_menu_icon(int32_t show) {
    g_item.visible = show != 0;
    redeye_settings_icon(show);
}

// Blocks until a menu item or the shortcut is used; returns its action.
uint32_t redeye_menu_event(void) {
    malloc_zone_pressure_relief(NULL, 0);   // a capture's memory goes back to the system
    redeye_handoff_done(1);                 // whoever has not been answered was not served
    for (;;) {
        if (g_waiting_n) {
            uint32_t a = g_waiting[0];
            memmove(g_waiting, g_waiting + 1, (size_t)--g_waiting_n * sizeof g_waiting[0]);
            redeye_thumb_current(a >> 8);
            g_ask = waiters_of(a);
            return a & 0xFF;
        }
        @autoreleasepool {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:NSDate.distantFuture
                                               inMode:NSDefaultRunLoopMode dequeue:YES];
            if (e) [NSApp sendEvent:e];
        }
    }
}

// With the menu bar mark hidden, messages show in a small panel under the menu bar instead.
static NSPanel *g_toast;
static void toast(NSString *t) {
    [g_toast orderOut:nil];
    g_toast = nil;
    if (!t) return;
    NSDictionary *a = @{ NSFontAttributeName: [NSFont systemFontOfSize:13 weight:NSFontWeightMedium], NSForegroundColorAttributeName: NSColor.whiteColor };
    NSScreen *screen = NSScreen.mainScreen;
    if (!screen) return;
    NSSize s = [t sizeWithAttributes:a];
    CGFloat w = MIN(ceil(s.width) + 32, screen.visibleFrame.size.width - 40), h = 34;
    NSRect v = screen.visibleFrame;
    NSPanel *p = [[NSPanel alloc] initWithContentRect:NSMakeRect(NSMidX(v) - w / 2, NSMaxY(v) - h - 12, w, h)
        styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel backing:NSBackingStoreBuffered defer:NO];
    p.releasedWhenClosed = NO;
    p.opaque = NO;
    p.backgroundColor = NSColor.clearColor;
    p.level = NSStatusWindowLevel;
    p.ignoresMouseEvents = YES;
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
    NSView *back = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
    back.wantsLayer = YES;
    back.layer.backgroundColor = [NSColor colorWithSRGBRed:0.063 green:0.067 blue:0.078 alpha:1].CGColor;
    back.layer.cornerRadius = 8;
    NSTextField *f = [NSTextField labelWithAttributedString:[[NSAttributedString alloc] initWithString:t attributes:a]];
    f.lineBreakMode = NSLineBreakByTruncatingTail;
    f.frame = NSMakeRect(16, (h - ceil(s.height)) / 2, w - 32, ceil(s.height));
    [back addSubview:f];
    p.contentView = back;
    [p orderFrontRegardless];
    g_toast = p;
}

// Shows a short message beside the menu bar mark for a moment ("640 × 400 copied").
void redeye_menu_flash(const uint8_t *text, size_t len) {
    @autoreleasepool {
        NSString *t = [[NSString alloc] initWithBytes:text length:len encoding:NSUTF8StringEncoding];
        if (!t || !g_item) return;
        // The core speaks English: a whole message, or a capture report ending in these words.
        t = redeye_T(t.UTF8String);
        t = [t stringByReplacingOccurrencesOfString:@", copied" withString:T(", copied")];
        t = [t stringByReplacingOccurrencesOfString:@", saved" withString:T(", saved")];
        // A later message keeps its own time on screen.
        static int turn;
        int mine = ++turn;
        if (g_item.visible) g_item.button.title = [NSString stringWithFormat:@" %@", t];
        else toast(t);
        double stay = t.length > 40 ? 5 : 2.5;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(stay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            if (mine != turn) return;
            g_item.button.title = @"";
            toast(nil);
        });
    }
}

// Lets the menu finish closing before a capture, so it is not in the shot.
void redeye_menu_settle(void) {
    @autoreleasepool {
        NSDate *until = [NSDate dateWithTimeIntervalSinceNow:0.25];
        for (;;) {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until
                                               inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
    }
}

// Asks for a folder. Writes its path to `out` and returns its length; 0 when cancelled.
int64_t redeye_choose_folder(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.canChooseDirectories = YES;
        panel.canChooseFiles = NO;
        panel.canCreateDirectories = YES;
        panel.prompt = T("Save Here");
        panel.message = T("Where should Redeye save screenshots?");
        panel.level = NSFloatingWindowLevel;
        [NSApp activateIgnoringOtherApps:YES];
        [panel orderFrontRegardless];
        if ([panel runModal] != NSModalResponseOK || !panel.URL) return 0;
        const char *p = panel.URL.path.fileSystemRepresentation;
        size_t n = strlen(p);
        if (n > cap) return 0;
        memcpy(out, p, n);
        return (int64_t)n;
    }
}

void redeye_open_folder(const uint8_t *path, size_t len) {
    @autoreleasepool {
        NSString *p = [[NSString alloc] initWithBytes:path length:len encoding:NSUTF8StringEncoding];
        if (p) [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:p isDirectory:YES]];
    }
}

int32_t redeye_login_enabled(void) {
    return SMAppService.mainAppService.status == SMAppServiceStatusEnabled ? 1 : 0;
}

// Turns start-at-login on or off. Only works from an .app bundle. 0 on success.
int32_t redeye_login_set(int32_t on) {
    @autoreleasepool {
        NSError *err = nil;
        BOOL ok = on ? [SMAppService.mainAppService registerAndReturnError:&err]
                     : [SMAppService.mainAppService unregisterAndReturnError:&err];
        return ok ? 0 : 1;
    }
}
