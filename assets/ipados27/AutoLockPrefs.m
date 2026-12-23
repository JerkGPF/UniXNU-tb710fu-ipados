// SPDX-License-Identifier: GPL-3.0-or-later
// Writes SpringBoard's auto-lock preference before SpringBoard starts. SpringBoard is
// exec'd before backboardd, so BacklightMode.m's constructor runs too late on the first
// boot after flashing. This LaunchDaemon (mobile user) runs in the early daemon batch
// and persists SBAutoLockTime=120 (seconds) plus removes the old disable keys.
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#include <unistd.h>

int main(void) {
    @autoreleasepool {
        CFStringRef domain = CFSTR("com.apple.springboard");
        for (int attempt = 0; attempt < 50; ++attempt) {
            CFPreferencesSetAppValue(CFSTR("SBDisableAutoDim"), kCFBooleanFalse, domain);
            CFPreferencesSetAppValue(CFSTR("SBDontDimOrLockOnAC"), kCFBooleanFalse, domain);
            CFPreferencesSetAppValue(CFSTR("SBDisableIdleSleep"), kCFBooleanFalse, domain);
            int seconds = 120;
            CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &seconds);
            if (!value) return 1;
            CFPreferencesSetAppValue(CFSTR("SBAutoLockTime"), value, domain);
            CFRelease(value);
            if (CFPreferencesAppSynchronize(domain)) {
                int current = 0;
                CFNumberRef check = (CFNumberRef)CFPreferencesCopyAppValue(CFSTR("SBAutoLockTime"), domain);
                if (check && CFGetTypeID(check) == CFNumberGetTypeID()) {
                    CFNumberGetValue(check, kCFNumberIntType, &current);
                }
                if (check) CFRelease(check);
                if (current == 120) return 0;
            }
            usleep(100000);
        }
        return 1;
    }
}
