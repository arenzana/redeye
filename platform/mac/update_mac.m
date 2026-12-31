// Self-update on macOS. The core decides when (src/update.blood); this file fetches, checks and
// installs. An update is installed only when it is a valid, notarized app signed by the same
// team as the copy that is running, with the same identifier and a higher version.
#import <AppKit/AppKit.h>
#import <CommonCrypto/CommonDigest.h>
#import <Security/Security.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/file.h>
#include <unistd.h>
#include <string.h>

static NSString *text_of(const uint8_t *p, size_t n) {
    return n ? ([[NSString alloc] initWithBytes:p length:n encoding:NSUTF8StringEncoding] ?: @"") : @"";
}

int redeye_person_waits(void);
void redeye_clear_later(void);

// Set when the person asked for something while an update was looked for or fetched: the update is given
// up for now, and looked for again once the corner is clear.
static int g_stopped;
static int stopped(void) { return g_stopped = g_stopped || redeye_person_waits(); }

static NSData *fetch(NSString *address, NSTimeInterval timeout, int64_t most) {
    NSURL *url = [NSURL URLWithString:address];
    if (!url) return nil;
    NSURLSessionConfiguration *cfg = NSURLSessionConfiguration.ephemeralSessionConfiguration;
    cfg.timeoutIntervalForRequest = timeout;
    cfg.timeoutIntervalForResource = timeout * 4;
    cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    __block NSData *got = nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    NSURLSessionTask *task = [[NSURLSession sessionWithConfiguration:cfg] dataTaskWithURL:url
        completionHandler:^(NSData *d, NSURLResponse *r, NSError *e) {
            NSInteger status = [r isKindOfClass:NSHTTPURLResponse.class] ? ((NSHTTPURLResponse *)r).statusCode : 200;
            if (!e && d && status == 200) got = d;
            dispatch_semaphore_signal(done);
        }];
    [task resume];
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:timeout * 5];
    while (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_MSEC)) != 0) {
        if (stopped() || end.timeIntervalSinceNow < 0 || task.countOfBytesReceived > most) { [task cancel]; return nil; }
    }
    return got.length > (NSUInteger)most ? nil : got;
}

// The signing team and identifier of a bundle, or nil when it is not validly signed.
static NSDictionary *signer(NSURL *bundle) {
    SecStaticCodeRef code = NULL;
    if (SecStaticCodeCreateWithPath((__bridge CFURLRef)bundle, kSecCSDefaultFlags, &code) != errSecSuccess) return nil;
    NSDictionary *out = nil;
    if (SecStaticCodeCheckValidity(code, kSecCSCheckAllArchitectures | kSecCSStrictValidate | kSecCSCheckNestedCode, NULL) == errSecSuccess) {
        CFDictionaryRef info = NULL;
        if (SecCodeCopySigningInformation(code, kSecCSSigningInformation, &info) == errSecSuccess && info) {
            NSDictionary *d = CFBridgingRelease(info);
            NSString *team = d[(__bridge NSString *)kSecCodeInfoTeamIdentifier];
            NSString *ident = d[(__bridge NSString *)kSecCodeInfoIdentifier];
            if (team.length && ident.length) out = @{ @"team": team, @"id": ident };
        }
    }
    CFRelease(code);
    return out;
}

static int run(NSString *tool, NSArray<NSString *> *args) {
    NSTask *t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:tool];
    t.arguments = args;
    t.standardOutput = NSFileHandle.fileHandleWithNullDevice;
    t.standardError = NSFileHandle.fileHandleWithNullDevice;
    if (![t launchAndReturnError:nil]) return -1;
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:120];
    while (t.running) {
        if (stopped() || end.timeIntervalSinceNow < 0) { [t terminate]; [t waitUntilExit]; return -1; }
        [NSThread sleepForTimeInterval:0.02];
    }
    return t.terminationStatus;
}

// The names were macos_arm64 and macos_x86_64 up to 0.3.2, whose copies refuse the identity 1.0.0 has.
// Which download this copy takes, or nothing when it does not update itself: not an app bundle,
// not signed by a developer team, somewhere it cannot write, or a build inside a source checkout.
int64_t redeye_update_platform(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSString *bundle = NSBundle.mainBundle.bundlePath;
        if (![bundle.pathExtension isEqualToString:@"app"]) return 0;
        if (!getenv("REDEYE_UPDATE_URL")) {
            NSString *up = bundle.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
            if ([NSFileManager.defaultManager fileExistsAtPath:[up stringByAppendingPathComponent:@".git"]]) return 0;
        }
        if (![NSFileManager.defaultManager isWritableFileAtPath:bundle.stringByDeletingLastPathComponent]) return 0;
        if (!signer(NSBundle.mainBundle.bundleURL)) return 0;
#if defined(__arm64__)
        const char *name = "mac_arm64";
#else
        const char *name = "mac_x86_64";
#endif
        size_t n = strlen(name);
        if (n > cap) return 0;
        memcpy(out, name, n);
        return (int64_t)n;
    }
}

// Fetches a small text file. Returns its length, 0 when it could not be fetched, -1 when it
// does not fit.
int64_t redeye_http_get(const uint8_t *url, size_t url_n, uint8_t *out, size_t cap) {
    @autoreleasepool {
        g_stopped = 0;
        NSData *d = fetch(text_of(url, url_n), 8, 4 << 20);
        if (g_stopped) { redeye_clear_later(); return -2; }
        if (!d.length) return 0;
        if (d.length > cap) return -1;
        memcpy(out, d.bytes, d.length);
        return (int64_t)d.length;
    }
}

// Downloads the zipped app, checks it and puts it in place of the running one. The caller
// relaunches on 0. 1 download, 2 checksum, 3 unpack, 4 signature or identity, 5 not notarized,
// 6 version, 7 could not replace, 8 given up because the person wants something else.
static int32_t install(const uint8_t *url, size_t url_n, const uint8_t *sha, size_t sha_n,
                              const uint8_t *version, size_t version_n) {
    @autoreleasepool {
        NSFileManager *fm = NSFileManager.defaultManager;
        NSData *zip = fetch(text_of(url, url_n), 30, 128 << 20);
        if (!zip.length) return 1;

        unsigned char digest[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256(zip.bytes, (CC_LONG)zip.length, digest);
        NSMutableString *hex = [NSMutableString string];
        for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) [hex appendFormat:@"%02x", digest[i]];
        if (![hex isEqualToString:text_of(sha, sha_n).lowercaseString]) return 2;

        NSURL *me = NSBundle.mainBundle.bundleURL;
        // Unpack next to the app, so the swap stays on one volume.
        NSURL *work = [fm URLForDirectory:NSItemReplacementDirectory inDomain:NSUserDomainMask
                        appropriateForURL:me create:YES error:nil];
        if (!work) return 3;
        NSURL *zipFile = [work URLByAppendingPathComponent:@"update.zip"];
        if (![zip writeToURL:zipFile atomically:YES]) return 3;
        if (run(@"/usr/bin/ditto", @[@"-x", @"-k", zipFile.path, work.path]) != 0) { [fm removeItemAtURL:work error:nil]; return 3; }
        NSURL *fresh = [work URLByAppendingPathComponent:me.lastPathComponent];
        if (![fm fileExistsAtPath:fresh.path]) { [fm removeItemAtURL:work error:nil]; return 3; }

        NSDictionary *mine = signer(me), *theirs = signer(fresh);
        if (!mine || !theirs || ![mine[@"team"] isEqualToString:theirs[@"team"]] ||
            ![mine[@"id"] isEqualToString:theirs[@"id"]]) { [fm removeItemAtURL:work error:nil]; return 4; }
        if (run(@"/usr/sbin/spctl", @[@"-a", @"-t", @"exec", fresh.path]) != 0) { [fm removeItemAtURL:work error:nil]; return 5; }

        NSString *have = NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"] ?: @"0";
        NSString *got = [NSBundle bundleWithURL:fresh].infoDictionary[@"CFBundleShortVersionString"] ?: @"0";
        if (![got isEqualToString:text_of(version, version_n)] ||
            [got compare:have options:NSNumericSearch] != NSOrderedDescending) { [fm removeItemAtURL:work error:nil]; return 6; }

        if (stopped()) { [fm removeItemAtURL:work error:nil]; return 8; }
        // Swap. The old bundle is kept beside the new one until the swap has succeeded.
        NSURL *result = nil;
        NSError *err = nil;
        BOOL ok = [fm replaceItemAtURL:me withItemAtURL:fresh backupItemName:@"Redeye.previous.app"
                               options:0 resultingItemURL:&result error:&err];
        [fm removeItemAtURL:work error:nil];
        return ok ? 0 : 7;
    }
}

void redeye_command_refresh(void);
int32_t redeye_update_install(const uint8_t *url, size_t url_n, const uint8_t *sha, size_t sha_n,
                              const uint8_t *version, size_t version_n) {
    g_stopped = 0;
    // One at a time: two commands that end together may both look for an update.
    NSString *dir = [@(getenv("HOME") ?: "/tmp") stringByAppendingPathComponent:@".local/state/redeye"];
    int turn = open([dir stringByAppendingPathComponent:@"update.lock"].fileSystemRepresentation, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (turn >= 0 && flock(turn, LOCK_EX | LOCK_NB) != 0) { close(turn); redeye_clear_later(); return 8; }
    // The other one may have been here first.
    NSDictionary *there = [NSDictionary dictionaryWithContentsOfURL:[NSBundle.mainBundle.bundleURL URLByAppendingPathComponent:@"Contents/Info.plist"] error:nil];
    int32_t rc = [there[@"CFBundleShortVersionString"] isEqual:text_of(version, version_n)] ? 0
               : install(url, url_n, sha, sha_n, version, version_n);
    if (rc == 0) redeye_command_refresh();
    if (turn >= 0) close(turn);
    if (rc && g_stopped) { redeye_clear_later(); return 8; }
    return rc;
}
