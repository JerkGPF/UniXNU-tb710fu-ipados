// SPDX-License-Identifier: GPL-3.0-or-later
// Removes the bring-up Auto-Lock disable keys from SpringBoard's preferences and
// only seeds SBAutoLockTime=120 (seconds, 2 minutes) when no valid value exists.
// Existing users' Settings -> Display & Brightness -> Auto-Lock choice is kept.
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#include <unistd.h>

static BOOL valid_auto_lock_value(CFPropertyListRef value) {
    if (!value || CFGetTypeID(value) != CFNumberGetTypeID()) return NO;
    int current = -1;
    if (!CFNumberGetValue((CFNumberRef)value, kCFNumberIntType, &current)) return NO;
    return current == 0 || (current >= 30 && current <= 300);
}

int main(void) {
    @autoreleasepool {
        CFStringRef domain = CFSTR("com.apple.springboard");
        for (int attempt = 0; attempt < 50; ++attempt) {
            CFPreferencesSetAppValue(CFSTR("SBDisableAutoDim"), NULL, domain);
            CFPreferencesSetAppValue(CFSTR("SBDontDimOrLockOnAC"), NULL, domain);
            CFPreferencesSetAppValue(CFSTR("SBDisableIdleSleep"), NULL, domain);
            CFPropertyListRef check = CFPreferencesCopyAppValue(CFSTR("SBAutoLockTime"), domain);
            const BOOL valid = valid_auto_lock_value(check);
            if (check) CFRelease(check);
            if (!valid) {
                int seconds = 120;
                CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &seconds);
                if (!value) return 1;
                CFPreferencesSetAppValue(CFSTR("SBAutoLockTime"), value, domain);
                CFRelease(value);
            }
            if (CFPreferencesAppSynchronize(domain)) {
                CFPropertyListRef after = CFPreferencesCopyAppValue(CFSTR("SBAutoLockTime"), domain);
                const BOOL ok = valid_auto_lock_value(after);
                if (after) CFRelease(after);
                if (ok) {
                    CFPropertyListRef dim = CFPreferencesCopyAppValue(CFSTR("SBDisableAutoDim"), domain);
                    CFPropertyListRef ac = CFPreferencesCopyAppValue(CFSTR("SBDontDimOrLockOnAC"), domain);
                    CFPropertyListRef slp = CFPreferencesCopyAppValue(CFSTR("SBDisableIdleSleep"), domain);
                    const BOOL keysGone = !dim && !ac && !slp;
                    if (dim) CFRelease(dim);
                    if (ac) CFRelease(ac);
                    if (slp) CFRelease(slp);
                    if (keysGone) return 0;
                }
            }
            usleep(100000);
        }
        return 1;
    }
}
