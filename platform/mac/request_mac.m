// The agent request card: who is asking for a screenshot, what they want and why, drawn next to
// the pointer while the person picks. What the agent says about itself is labeled as said; what
// Redeye found out by looking at the calling process is labeled as seen.
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#import <AppKit/AppKit.h>
#import <Security/Security.h>
NSString *redeye_T(const char *english);
#define T(s) redeye_T(s)

#include <libproc.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

static NSString *g_agent, *g_want, *g_reason, *g_session;
static NSString *g_footer;   // the card's last line; nil for the picker's wording
void redeye_request_footer(NSString *text) { g_footer = text; }

static NSString *text_of(const uint8_t *p, size_t n) {
    if (!p || n == 0) return @"";
    NSString *s = [[NSString alloc] initWithBytes:p length:n encoding:NSUTF8StringEncoding];
    return s ?: @"";
}

// The chain of programs that started this one, nearest first, up to the login session.
static NSString *caller_chain(void) {
    NSMutableArray<NSString *> *names = [NSMutableArray array];
    pid_t pid = getppid();
    for (int i = 0; i < 8 && pid > 1; i++) {
        struct proc_bsdinfo info;
        if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) <= 0) break;
        char path[PROC_PIDPATHINFO_MAXSIZE] = {0};
        NSString *name = nil;
        if (proc_pidpath(pid, path, sizeof path) > 0) {
            NSString *full = [NSString stringWithUTF8String:path];
            NSRange app = [full rangeOfString:@".app/"];
            // A program inside an app bundle is shown as the app.
            if (app.location != NSNotFound)
                name = [[full substringToIndex:app.location] lastPathComponent];
            else
                name = full.lastPathComponent;
        }
        if (!name.length) name = [NSString stringWithUTF8String:info.pbi_name];
        if (name.length && ![names.lastObject isEqualToString:name]) [names addObject:name];
        pid = (pid_t)info.pbi_ppid;
    }
    return names.count ? [names componentsJoinedByString:@"  ‹  "] : T("unknown");
}

static NSString *folder(void) {
    char buf[4096];
    if (!getcwd(buf, sizeof buf)) return @"";
    NSString *s = [NSString stringWithUTF8String:buf] ?: @"";
    NSString *home = NSHomeDirectory();
    if ([s isEqualToString:home] || [s hasPrefix:[home stringByAppendingString:@"/"]]) s = [@"~" stringByAppendingString:[s substringFromIndex:home.length]];
    return s;
}

// Called before the overlay opens. All empty: an ordinary capture, no card.
void redeye_overlay_request(const uint8_t *agent, size_t agent_n, const uint8_t *want, size_t want_n,
                            const uint8_t *reason, size_t reason_n, const uint8_t *session, size_t session_n) {
    g_agent = text_of(agent, agent_n);
    g_want = text_of(want, want_n);
    g_reason = text_of(reason, reason_n);
    g_session = text_of(session, session_n);
}

// An agent's request goes by the person's settings and by what the person does, not by what the agent put
// in the environment of the command: another HOME would bring other settings (no asking, no never list),
// and the variables for tests pick, answer or write out pictures. Runs before anything reads them.
//
// The same holds for every process from inside Redeye.app: macOS may let it record the screen by Redeye's
// own permission, whoever started it, and there is no way to tell. So the program in the app is only the
// app: the menu bar app itself, and the scrolling capture it starts, which begins with the person's pick.
// Any other command given to it counts as not allowed, which leaves the choice to the person. Commands
// are for the program outside the app (command_mac.m). A command the system started is refused there too.
static int g_borrowed;
int redeye_borrowed(void) { return g_borrowed; }
int redeye_may_record(void) { return !g_borrowed && CGPreflightScreenCaptureAccess(); }

// What this program is goes by its own signature, as the permission does: the path says nothing, since a
// link to the app or a copy under another name runs just as well. Signed by a developer, only what is
// signed as the command is one; everything else counts as the app, also when the signature cannot be read.
// A build without a developer's signature is the app when it runs from a bundle.
static NSString *g_ident;
static int g_app = -1, g_agent_command;
static void who_am_i(void) {
    if (g_app >= 0) return;
    @autoreleasepool {
        SecCodeRef me = NULL;
        CFDictionaryRef info = NULL;
        SecStaticCodeRef code = NULL;
        g_app = 1;
        if (SecCodeCopySelf(kSecCSDefaultFlags, &me) == errSecSuccess && SecCodeCopyStaticCode(me, kSecCSDefaultFlags, &code) == errSecSuccess &&
            SecCodeCopySigningInformation(code, kSecCSSigningInformation, &info) == errSecSuccess && info) {
            NSDictionary *d = CFBridgingRelease(info);
            NSString *ident = d[(__bridge NSString *)kSecCodeInfoIdentifier], *team = d[(__bridge NSString *)kSecCodeInfoTeamIdentifier];
            // Those come from the file, which may have been changed since this process started. So the running
            // program itself has to be signed as that.
            SecRequirementRef same = NULL;
            NSString *r = [NSString stringWithFormat:@"identifier \"%@\" and anchor apple generic and certificate leaf[subject.OU] = \"%@\"", ident, team];
            BOOL sure = !team.length || (SecRequirementCreateWithString((__bridge CFStringRef)r, kSecCSDefaultFlags, &same) == errSecSuccess &&
                                         SecCodeCheckValidity(me, kSecCSDefaultFlags, same) == errSecSuccess);
            if (same) CFRelease(same);
            if (sure) g_ident = [ident copy];
            if (team.length) g_app = !(sure && [ident hasSuffix:@".command"]);
            else g_app = NSBundle.mainBundle.bundleIdentifier.length > 0;
        }
        if (code) CFRelease(code);
        if (me) CFRelease(me);
    }
}
int redeye_is_app(void) { who_am_i(); return g_app; }
int redeye_agent_command(void) { return g_agent_command; }

// A build for tests (REDEYE_TEST_BUILD in scripts/bundle-macos.sh) listens to the test variables. It is
// signed with another identifier, so it never has Redeye's permission.
int redeye_test_build(void) { who_am_i(); return [g_ident hasSuffix:@".test"]; }

__attribute__((constructor)) static void agent_environment(int argc, char **argv) {
    int app = redeye_is_app(), system = app ? !redeye_test_build() : getppid() == 1;
    int own = argc < 2 || (argc == 2 && !strcmp(argv[1], "app")) || !strncmp(argv[1], "-psn", 4) ||
              (app && argc == 3 && !strcmp(argv[1], "scroll") && !strcmp(argv[2], "--from-app"));
    g_borrowed = (app || system) && !own;
    int agent = argc > 1 && !strcmp(argv[1], "agent");
    for (int i = 1; i < argc && !agent; i++)
        agent = !strcmp(argv[i], "--agent") || !strcmp(argv[i], "--want") || !strcmp(argv[i], "--reason") || !strcmp(argv[i], "--session");
    g_agent_command = agent;
    if (!agent && !system) return;
    struct passwd *me = getpwuid(getuid());
    if (me && me->pw_dir && me->pw_dir[0] == '/') setenv("HOME", me->pw_dir, 1);
    unsetenv("CFFIXED_USER_HOME");
    static const char *const tests[] = { "REDEYE_SELFTEST", "REDEYE_THUMB_SNAPSHOT", "REDEYE_LOG", "REDEYE_CANVAS_SCRIPT", "REDEYE_CANVAS_SNAPSHOT",
                                         "REDEYE_SETTINGS_SNAPSHOT", "REDEYE_UPDATE_URL" };
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) unsetenv(tests[i]);
    if (system) unsetenv("REDEYE_ONBOARD_HIDDEN");
}

int redeye_request_active(void) {
    return g_agent.length || g_want.length || g_reason.length || g_session.length;
}

// "chain\nfolder" for the log. Returns the length, or -1 when it does not fit.
int64_t redeye_caller(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSData *d = [[NSString stringWithFormat:@"%@\n%@", caller_chain(), folder()]
                        dataUsingEncoding:NSUTF8StringEncoding];
        if (d.length > cap) return -1;
        memcpy(out, d.bytes, d.length);
        return (int64_t)d.length;
    }
}

static NSColor *rgb(CGFloat r, CGFloat g, CGFloat b) { return [NSColor colorWithSRGBRed:r green:g blue:b alpha:1]; }

static const CGFloat kW = 340, kPad = 16;

// Lays the card out; draws it when `draw` is set. Returns the height. Flipped coordinates.
static CGFloat card(NSPoint o, BOOL draw) {
    NSColor *white = NSColor.whiteColor, *soft = rgb(0.72, 0.74, 0.78), *dim = rgb(0.50, 0.52, 0.57);
    NSColor *red = rgb(1.0, 0.353, 0.373);
    NSMutableParagraphStyle *wrap = [NSMutableParagraphStyle new];
    wrap.lineBreakMode = NSLineBreakByWordWrapping;
    wrap.lineSpacing = 2;
    NSMutableParagraphStyle *cut = [NSMutableParagraphStyle new];
    cut.lineBreakMode = NSLineBreakByTruncatingMiddle;
    CGFloat inner = kW - 2 * kPad, y = o.y + kPad;

    #define TEXT(str, font, color, style, maxh, x0, w0) do { \
        NSDictionary *a = @{NSFontAttributeName: font, NSForegroundColorAttributeName: color, NSParagraphStyleAttributeName: style}; \
        NSRect r = [str boundingRectWithSize:NSMakeSize(w0, maxh) options:NSStringDrawingUsesLineFragmentOrigin attributes:a]; \
        CGFloat h = MIN(ceil(r.size.height), maxh); \
        if (draw) [str drawWithRect:NSMakeRect(o.x + kPad + x0, y, w0, h) options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine attributes:a]; \
        last = h; } while (0)
    CGFloat last = 0;

    NSString *who = g_agent.length ? g_agent : T("A program");
    TEXT(T("SCREENSHOT REQUEST"), [NSFont systemFontOfSize:10 weight:NSFontWeightSemibold], red, cut, 14, 0, inner);
    y += last + 6;
    TEXT(([NSString stringWithFormat:T("%@ wants to see"), who]), [NSFont systemFontOfSize:13 weight:NSFontWeightRegular], soft, cut, 18, 0, inner);
    y += last + 3;
    NSString *want = g_want.length ? g_want : T("part of your screen (it did not say what)");
    TEXT(want, [NSFont systemFontOfSize:15 weight:NSFontWeightSemibold], white, wrap, 62, 0, inner);
    y += last + 12;

    TEXT(T("Why"), [NSFont systemFontOfSize:11 weight:NSFontWeightMedium], dim, cut, 14, 0, inner);
    y += last + 3;
    NSString *why = g_reason.length ? g_reason : T("No reason given");
    TEXT(why, [NSFont systemFontOfSize:13 weight:NSFontWeightRegular], g_reason.length ? white : soft, wrap, 70, 0, inner);
    y += last + 12;

    if (draw) { [rgb(0.165, 0.176, 0.2) setFill]; NSRectFill(NSMakeRect(o.x + kPad, y, inner, 1)); }
    y += 11;

    // Rows: a label column and a value column.
    NSFont *lab = [NSFont systemFontOfSize:11 weight:NSFontWeightRegular];
    NSFont *val = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    NSArray<NSArray<NSString *> *> *rows = @[
        @[T("Started by"), caller_chain()],
        @[T("Folder"), folder()],
        @[T("Session"), g_session.length ? g_session : T("not given")],
    ];
    // The label column is as wide as the longest label in this language.
    CGFloat col = 0;
    for (NSArray<NSString *> *row in rows)
        col = MAX(col, ceil([row[0] sizeWithAttributes:@{ NSFontAttributeName: lab }].width));
    col += 14;
    for (NSArray<NSString *> *row in rows) {
        TEXT(row[0], lab, dim, cut, 15, 0, col - 4);
        TEXT(row[1], val, soft, cut, 15, col, inner - col);
        y += last + 5;
    }
    y += 3;
    TEXT(T("Agent, request and session are what it says. Started by and folder are what Redeye sees."),
         [NSFont systemFontOfSize:10 weight:NSFontWeightRegular], dim, wrap, 30, 0, inner);
    y += last + 12;

    if (draw) { [rgb(0.165, 0.176, 0.2) setFill]; NSRectFill(NSMakeRect(o.x + kPad, y, inner, 1)); }
    y += 10;
    TEXT((g_footer ?: T("Drag or click to share only that.  Esc to refuse.")), [NSFont systemFontOfSize:12 weight:NSFontWeightMedium], white, cut, 16, 0, inner);
    y += last + kPad;
    #undef TEXT
    return y - o.y;
}

// Draws the card beside the pointer: on the side the magnifier is not using, kept on screen.
// `loupe_right` says the magnifier sits to the right of the pointer (or would).
void redeye_request_draw(NSRect bounds, NSPoint pointer, BOOL loupe_right) {
    if (!redeye_request_active()) return;
    CGFloat h = card(NSZeroPoint, NO);
    CGFloat x = loupe_right ? pointer.x - 24 - kW : pointer.x + 24;
    if (x < 8) x = pointer.x + 24;
    if (x + kW > NSMaxX(bounds) - 8) x = pointer.x - 24 - kW;
    if (x < 8) x = 8;
    CGFloat y = pointer.y + 24;
    if (y + h > NSMaxY(bounds) - 8) y = pointer.y - 24 - h;
    if (y < 8) y = 8;
    NSRect box = NSMakeRect(x, y, kW, h);
    NSBezierPath *shape = [NSBezierPath bezierPathWithRoundedRect:box xRadius:10 yRadius:10];
    [[NSColor colorWithSRGBRed:0.09 green:0.098 blue:0.11 alpha:0.98] setFill];
    [shape fill];
    [rgb(0.227, 0.243, 0.275) setStroke];
    shape.lineWidth = 1;
    [shape stroke];
    card(box.origin, YES);
}

// For showing the card somewhere other than beside the pointer.
CGFloat redeye_request_card_width(void) { return kW; }
CGFloat redeye_request_card_height(void) { return card(NSZeroPoint, NO); }
void redeye_request_draw_in(NSRect box) {
    NSBezierPath *shape = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(box, 0.5, 0.5) xRadius:10 yRadius:10];
    [[NSColor colorWithSRGBRed:0.09 green:0.098 blue:0.11 alpha:1] setFill];
    [shape fill];
    [rgb(0.227, 0.243, 0.275) setStroke];
    [shape stroke];
    card(box.origin, YES);
}

// Whether the person already saw the card in the picker during this request.
static int g_seen;
void redeye_request_mark_seen(void) { g_seen = 1; }
int redeye_request_was_seen(void) { return g_seen; }

// Test aid: the card alone, as a PNG.
int32_t redeye_request_snapshot(const uint8_t *path, size_t n) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        CGFloat h = card(NSZeroPoint, NO) + 32;
        NSRect b = NSMakeRect(0, 0, kW + 32 + 48, h + 48);
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
            pixelsWide:(NSInteger)b.size.width * 2 pixelsHigh:(NSInteger)b.size.height * 2 bitsPerSample:8
            samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        rep.size = b.size;
        NSGraphicsContext *g = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = g;
        NSAffineTransform *flip = [NSAffineTransform transform];
        [flip translateXBy:0 yBy:b.size.height];
        [flip scaleXBy:1 yBy:-1];
        [flip concat];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:g.CGContext flipped:YES];
        [rgb(0.36, 0.38, 0.42) setFill];
        NSRectFill(b);
        redeye_request_draw(b, NSMakePoint(8, 0), NO);
        [NSGraphicsContext restoreGraphicsState];
        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        return [png writeToFile:text_of(path, n) atomically:YES] ? 0 : 1;
    }
}
