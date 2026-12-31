// The `redeye` command of macOS. macOS gives Redeye's screen recording permission to every process that
// runs from inside Redeye.app, and any program can start one. So the program in the app is only the app
// (see request_mac.m), and the command is a file of its own outside it, with an identity of its own:
// ~/.local/bin/redeye, which records by the permission of the terminal or agent that runs it, or not at
// all. The app carries it zipped, because a program inside the bundle would have the app's permission.
#include <CommonCrypto/CommonDigest.h>
#include <limits.h>
#include <pwd.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#import <AppKit/AppKit.h>

int redeye_test_build(void);   // request_mac.m
int redeye_is_app(void);

static NSString *home_file(NSString *name) { return [@(getenv("HOME") ?: "/nonexistent") stringByAppendingPathComponent:name]; }
static NSString *command_path(void) { return home_file(@".local/bin/redeye"); }
static NSString *app_note(void) { return home_file(@".local/state/redeye/app-path"); }
static NSString *command_note(void) { return home_file(@".local/state/redeye/command"); }

// The app this process belongs to: its own bundle, or for the installed command the app that put it there.
NSBundle *redeye_app(void) {
    NSBundle *b = NSBundle.mainBundle;
    if (redeye_is_app()) return b;
    char at[4096];
    uint32_t n = sizeof at;
    struct stat me, command;   // the same file, whatever links lead to it
    if (_NSGetExecutablePath(at, &n) != 0 || stat(at, &me) != 0 || stat(command_path().fileSystemRepresentation, &command) != 0) return nil;
    if (me.st_dev != command.st_dev || me.st_ino != command.st_ino) return nil;
    NSString *app = [NSString stringWithContentsOfFile:app_note() encoding:NSUTF8StringEncoding error:nil];
    return app.length ? [NSBundle bundleWithPath:app] : nil;
}

static int put_command(NSBundle *app) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *zip = [app.bundlePath stringByAppendingPathComponent:@"Contents/Resources/command.zip"];
    NSData *data = [NSData dataWithContentsOfFile:zip];
    if (!data.length) return 1;
    [fm createDirectoryAtPath:app_note().stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    [app.bundlePath writeToFile:app_note() atomically:YES encoding:NSUTF8StringEncoding error:nil];
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.bytes, (CC_LONG)data.length, d);
    NSMutableString *sum = [NSMutableString string];
    for (size_t i = 0; i < sizeof d; i++) [sum appendFormat:@"%02x", d[i]];
    NSString *had = [NSString stringWithContentsOfFile:command_note() encoding:NSUTF8StringEncoding error:nil];
    NSString *to = command_path();
    BOOL there = [fm attributesOfItemAtPath:to error:nil] != nil;   // a link counts, wherever it leads
    if (there && !had) return 2;                                    // somebody else's: left alone
    if (there && [had isEqualToString:sum]) return 0;
    NSString *dir = to.stringByDeletingLastPathComponent;
    [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s/.redeye.XXXXXX", dir.fileSystemRepresentation);
    if (!mkdtemp(tmp)) return 1;
    NSTask *t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:@"/usr/bin/ditto"];
    t.arguments = @[@"-x", @"-k", zip, @(tmp)];
    t.standardOutput = t.standardError = NSFileHandle.fileHandleWithNullDevice;
    int rc = 1;
    if ([t launchAndReturnError:nil]) {
        [t waitUntilExit];
        NSString *from = [@(tmp) stringByAppendingPathComponent:@"redeye"];
        if (t.terminationStatus == 0 && chmod(from.fileSystemRepresentation, 0755) == 0 &&
            // The note says that the file is ours before it is there, and which one only once it is.
            [@"-" writeToFile:command_note() atomically:YES encoding:NSUTF8StringEncoding error:nil] &&
            rename(from.fileSystemRepresentation, to.fileSystemRepresentation) == 0 &&
            [sum writeToFile:command_note() atomically:YES encoding:NSUTF8StringEncoding error:nil]) rc = 0;
    }
    [fm removeItemAtPath:@(tmp) error:nil];
    return rc;
}

// Puts the command of this app in place, or brings it up to date. Off the main thread, at every start.
void redeye_command_install(void) {
    NSBundle *b = NSBundle.mainBundle;
    if (!redeye_is_app()) return;
    // A build for tests leaves the account's own command alone.
    struct passwd *me = getpwuid(getuid());
    if (redeye_test_build() && me && !strcmp(me->pw_dir, getenv("HOME") ?: "")) return;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ @autoreleasepool { put_command(b); } });
}

// After an update without a running app: the command goes along.
void redeye_command_refresh(void) {
    @autoreleasepool { put_command(NSBundle.mainBundle); }
}

// `redeye update` is the app's to do: the command hands itself over.
__attribute__((constructor)) static void update_by_app(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "update")) return;
    @autoreleasepool {
        if (redeye_is_app()) return;
        const char *exe = redeye_app().executablePath.fileSystemRepresentation;
        if (exe) execv(exe, argv);
    }
}
