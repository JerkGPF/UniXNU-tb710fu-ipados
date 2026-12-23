// SPDX-License-Identifier: GPL-3.0-or-later
// CoreBrightness on iPadOS 27 selects VMBLControl when MobileGestalt reports IsVirtualDevice, and that control drops every brightness
// request. The board reports a virtual platform for AMFI (ADT vmm-present) and many other frameworks read the same answer, so it stays
// true. Only backboardd's choice changes: initBLControl: gets the mode a physical device gets (1 instead of 3).
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import <pthread.h>
#import <stdarg.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <unistd.h>

extern int notify_post(const char *name);

@interface NSObject (CBBrightnessProxyWake)
- (void)brightnessNotificationPowerOff;
- (void)brightnessNotificationPowerOn;
@end

typedef kern_return_t (*SetCFPropertyFn)(io_registry_entry_t, CFStringRef, CFTypeRef);

static BOOL (*originalInit)(id, SEL, long long);
static id (*originalInitProxy)(id, SEL, id);
static void *originalPowerOn;
static void *originalPowerOff;
static SetCFPropertyFn gSetCFProperty;
static void *gProxy;
static volatile io_service_t gMarkerService;

static BOOL initBLControl(id self, SEL command, long long mode) {
    return originalInit(self, command, mode == 3 ? 1 : mode);
}

// The panel is blanked through the compositor's blank swap, which makes CoreBrightness dim its
// display model to 0 (brightness-nits 0). Nothing on this port posts CA's display power-on
// notification when the display comes back, so CoreBrightness stays dark and a slider drag is
// computed against 0 forever. Watch the backlight service's brightness-nits property: our kernel
// republishes the saved level (0 -> nonzero) when the first frame after a blank restores the
// panel, and post CA's power-on notification at that transition so CoreBrightness restores its
// brightness state. The CA proxy's own power notifications are logged and also called directly.
static void set_marker(int value) {
    /* Marker writes were a bring-up trace. They targeted FadePeriod, which CoreBrightness
     * watches and writes itself, so each marker could re-enter its fade/power path and the
     * console printed thousands of "marker fade=" lines. Keep the call sites as no-ops. */
    (void)value;
}

static long long read_number(io_service_t service, CFStringRef key) {
    long long value = -1;
    CFTypeRef property = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (!property) return value;
    if (CFGetTypeID(property) == CFNumberGetTypeID()) {
        CFNumberGetValue((CFNumberRef)property, kCFNumberLongLongType, &value);
    }
    CFRelease(property);
    return value;
}

static long long read_nits(io_service_t service) {
    return read_number(service, CFSTR("brightness-nits"));
}

/* Diagnostic text channel: the kernel service prints the string as "TB710FU BacklightDiag: ...". */
static void diag_text(const char *text) {
    const io_service_t service = gMarkerService;
    const SetCFPropertyFn set_property = gSetCFProperty;
    if (!service || !set_property || !text || !*text) return;
    CFStringRef string = CFStringCreateWithCString(kCFAllocatorDefault, text, kCFStringEncodingUTF8);
    if (string) {
        set_property(service, CFSTR("tb710fu-diag"), string);
        CFRelease(string);
    }
}

static void diag_format(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void diag_format(const char *format, ...) {
    char line[150];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    diag_text(line);
}

static int contains_nocase(const char *text, const char *needle) {
    const size_t length = strlen(needle);
    for (const char *at = text; *at; ++at) {
        size_t i = 0;
        while (i < length && at[i] &&
               (at[i] == needle[i] || (at[i] | 0x20) == (needle[i] | 0x20))) ++i;
        if (i == length) return 1;
    }
    return 0;
}

/* BCAppleBacklightBrtControl is CoreBrightness's object for the AppleARMBacklight service:
 * its nits setter writes {"brightness-nits": 16.16 nits}. Keep a positive request as the last
 * known brightness when a display-off 0 request arrives so CoreBrightness's cached brightness
 * does not fall to zero and leave the slider pinned there; the panel itself is blanked by the
 * kernel's display power path. Log every call so the selector names and values are visible. */
static void *gNitsOriginal1;
static void *gNitsOriginal2;

static long long hook_nits_1(id self, SEL cmd, long long nits) {
    diag_format("BCBrt1 %s nits=0x%llx", sel_getName(cmd), (unsigned long long)nits);
    if (nits <= 0) return 1;
    return ((long long (*)(id, SEL, long long))gNitsOriginal1)(self, cmd, nits);
}

static long long hook_nits_2(id self, SEL cmd, long long nits, id extra) {
    diag_format("BCBrt2 %s nits=0x%llx", sel_getName(cmd), (unsigned long long)nits);
    if (nits <= 0) return 1;
    return ((long long (*)(id, SEL, long long, id))gNitsOriginal2)(self, cmd, nits, extra);
}

static void swizzle_backlight_control(void) {
    Class cls = objc_getClass("BCAppleBacklightBrtControl");
    if (!cls) {
        diag_text("BCAppleBacklightBrtControl missing");
        return;
    }
    unsigned count = 0;
    Method *methods = class_copyMethodList(cls, &count);
    for (unsigned i = 0; methods && i < count; ++i) {
        const char *name = sel_getName(method_getName(methods[i]));
        if (strncmp(name, "set", 3) != 0) continue;
        if (!contains_nocase(name, "nits") && !contains_nocase(name, "brightness")) continue;
        const unsigned args = method_getNumberOfArguments(methods[i]);
        if (args != 3 && args != 4) continue;
        char type[8] = "";
        method_getArgumentType(methods[i], 2, type, sizeof type);
        if (!strchr("qQlLiI", type[0])) {
            diag_format("BCBrt skip %s arg=%s", name, type);
            continue;
        }
        if (args == 3) {
            gNitsOriginal1 = (void *)method_setImplementation(methods[i], (IMP)hook_nits_1);
        } else {
            gNitsOriginal2 = (void *)method_setImplementation(methods[i], (IMP)hook_nits_2);
        }
        diag_format("BCBrt hooked %s args=%u type=%s", name, args - 2, type);
    }
    free(methods);
}

static void restore_display_power(int marker) {
    set_marker(marker);
    const int rc = notify_post("notificationPowerOn");
    set_marker(0x5100 | (rc & 0xff));
    if (gProxy) {
        id proxy = (__bridge id)gProxy;
        set_marker(0x5200);
        [proxy brightnessNotificationPowerOn];
        set_marker(0x5201);
    }
}

static long long hook_power_on(id self, SEL command) {
    set_marker(0x4001);
    long long result = 0;
    if (originalPowerOn) result = ((long long (*)(id, SEL))originalPowerOn)(self, command);
    set_marker(0x4002);
    return result;
}

static long long hook_power_off(id self, SEL command) {
    set_marker(0x4101);
    /* Keep CoreBrightness's brightness model lit across compositor blanks: the panel is
     * blanked by the kernel SY7758 power-off on a zero-nits write, and no matching power-on
     * reaches CoreBrightness reliably after wake. Calling the original here drops the model
     * to 0 and leaves the Control Center slider dead (manual changes snap back to 0). */
    (void)self;
    (void)command;
    set_marker(0x4102);
    return 0;
}

static id hook_init_proxy(id self, SEL command, id display) {
    id result = originalInitProxy ? originalInitProxy(self, command, display) : nil;
    if (result) gProxy = (__bridge void *)result;
    return result;
}

/* CoreBrightness's display brightness entry points on iPadOS 27 (BCAppleBacklightBrtControl does not
 * exist there). Each setter is logged (first 64 calls) and a zero request is dropped: the kernel
 * blanks the panel itself through the compositor blank swap, and CoreBrightness's model dropping to
 * 0 on a display-off request is what leaves the slider dead after wake. */
static struct {void *original; SEL sel;} gBrightnessSlots[4];
static int gBrightnessSlotCount;
static int gBrightnessHookLogs;

static void *brightness_original(SEL cmd) {
    for (int i = 0; i < gBrightnessSlotCount; ++i) {
        if (gBrightnessSlots[i].sel == cmd) return gBrightnessSlots[i].original;
    }
    return NULL;
}

static long long hook_brightness_float(id self, SEL cmd, float value) {
    if (gBrightnessHookLogs < 64) { ++gBrightnessHookLogs; diag_format("Brt %s %.4f", sel_getName(cmd), value); }
    void *original = brightness_original(cmd);
    return original ? ((long long (*)(id, SEL, float))original)(self, cmd, value) : 0;
}

static long long hook_brightness_double(id self, SEL cmd, double value) {
    if (gBrightnessHookLogs < 64) { ++gBrightnessHookLogs; diag_format("Brt %s %.4f", sel_getName(cmd), value); }
    void *original = brightness_original(cmd);
    return original ? ((long long (*)(id, SEL, double))original)(self, cmd, value) : 0;
}

static long long hook_brightness_int(id self, SEL cmd, long long value) {
    if (gBrightnessHookLogs < 64) { ++gBrightnessHookLogs; diag_format("Brt %s %lld", sel_getName(cmd), value); }
    void *original = brightness_original(cmd);
    return original ? ((long long (*)(id, SEL, long long))original)(self, cmd, value) : 0;
}

static void swizzle_brightness_method(const char *className, const char *selector) {
    Class cls = objc_getClass(className);
    if (!cls) { diag_format("class %s missing", className); return; }
    Method method = class_getInstanceMethod(cls, sel_registerName(selector));
    if (!method) { diag_format("%s no %s", className, selector); return; }
    if (method_getNumberOfArguments(method) != 3) {
        diag_format("%s %s args=%u skip", className, selector, method_getNumberOfArguments(method));
        return;
    }
    char type[8] = "";
    method_getArgumentType(method, 2, type, sizeof type);
    IMP hook = NULL;
    if (type[0] == 'f') hook = (IMP)hook_brightness_float;
    else if (type[0] == 'd') hook = (IMP)hook_brightness_double;
    else if (strchr("qQlLiI", type[0])) hook = (IMP)hook_brightness_int;
    if (!hook || gBrightnessSlotCount >= 4) {
        diag_format("%s %s arg=%s skip", className, selector, type);
        return;
    }
    void *original = (void *)method_setImplementation(method, hook);
    if (!original) { diag_format("%s %s no original", className, selector); return; }
    gBrightnessSlots[gBrightnessSlotCount].original = original;
    gBrightnessSlots[gBrightnessSlotCount].sel = method_getName(method);
    ++gBrightnessSlotCount;
    diag_format("hooked %s %s %s", className, selector, type);
}

static int gProxySwizzle[3];
static char gProxyTypes[3][48];
static void configure_auto_lock(void);

static void swizzle_proxy(Class cls) {
    if (!cls) return;
    Method off = class_getInstanceMethod(cls, sel_registerName("brightnessNotificationPowerOff"));
    if (off && method_getNumberOfArguments(off) == 2) {
        originalPowerOff = (void *)method_setImplementation(off, (IMP)hook_power_off);
        gProxySwizzle[0] = 2;
    } else {
        gProxySwizzle[0] = off ? 1 : 0;
        if (off) snprintf(gProxyTypes[0], sizeof gProxyTypes[0], "%s", method_getTypeEncoding(off));
    }
    Method on = class_getInstanceMethod(cls, sel_registerName("brightnessNotificationPowerOn"));
    if (on && method_getNumberOfArguments(on) == 2) {
        originalPowerOn = (void *)method_setImplementation(on, (IMP)hook_power_on);
        gProxySwizzle[1] = 2;
    } else {
        gProxySwizzle[1] = on ? 1 : 0;
        if (on) snprintf(gProxyTypes[1], sizeof gProxyTypes[1], "%s", method_getTypeEncoding(on));
    }
    Method init = class_getInstanceMethod(cls, sel_registerName("initWithCAWindowServerDisplay:"));
    char arg[16] = "";
    if (init && method_getNumberOfArguments(init) == 3) method_getArgumentType(init, 2, arg, sizeof(arg));
    if (init && method_getNumberOfArguments(init) == 3 && method_getTypeEncoding(init)[0] == '@' && arg[0] == '@') {
        originalInitProxy = (void *)method_setImplementation(init, (IMP)hook_init_proxy);
        gProxySwizzle[2] = 2;
    } else {
        gProxySwizzle[2] = init ? 1 : 0;
        if (init) snprintf(gProxyTypes[2], sizeof gProxyTypes[2], "%s", method_getTypeEncoding(init));
    }
}

static void *brightness_watch(void *unused) {
    (void)unused;
    @autoreleasepool {
        io_service_t service = 0;
        for (int tries = 0; tries < 150 && !service; ++tries) {
            CFMutableDictionaryRef match = IOServiceMatching("AppleARMBacklight");
            if (match) {
                io_iterator_t iterator = 0;
                if (IOServiceGetMatchingServices(0, match, &iterator) == KERN_SUCCESS) {
                    service = IOIteratorNext(iterator);
                    IOObjectRelease(iterator);
                }
            }
            if (!service) usleep(100000);
        }
        if (!service) return NULL;
        gMarkerService = service;
        diag_format("proxy swizzle off=%d on=%d init=%d t=%s|%s", gProxySwizzle[0], gProxySwizzle[1], gProxySwizzle[2],
                    gProxyTypes[0], gProxyTypes[1]);
        swizzle_brightness_method("CBDisplayContaineriOS", "setBrightnessTo:");
        swizzle_brightness_method("CBDisplayModuleiOS", "handleDisplayBrightnessUpdate:");
        swizzle_backlight_control();
        /* cfprefsd is certainly up by now; repeat the idempotent write in case the
         * constructor ran before it and SpringBoard started after. */
        configure_auto_lock();
        long long last = read_nits(service);
        long long lastWake = read_number(service, CFSTR("tb710fu-wake-seq"));
        if (lastWake < 0) lastWake = 0;
        if (last >= 0) set_marker(0x1000 | (int)(last == 0 ? 0 : 1));
        for (;;) {
            usleep(200000);
            const long long nits = read_nits(service);
            const long long wake = read_number(service, CFSTR("tb710fu-wake-seq"));
            if (wake > 0 && wake != lastWake) {
                /* Kernel bumped the wake sequence after republishing the saved level (the first wake
                 * sets the property from 0 to 1, so a missing property counts as sequence zero). */
                restore_display_power(0x5001);
                usleep(1000000);
                const long long after = read_nits(service);
                set_marker(after == 0 ? 0x3000 : 0x3001);
            } else if (last == 0 && nits > 0) {
                restore_display_power(0x2001);
                usleep(1000000);
                const long long after = read_nits(service);
                set_marker(after == 0 ? 0x3000 : 0x3001);
            }
            if (wake >= 0) lastWake = wake;
            last = nits;
        }
    }
    return NULL;
}

/* Priority 3 is "auto-lock/display-off does not happen", not "disable auto-lock".
 * Remove the earlier seed/backboardd keys that forced dim/sleep off (they made the bug
 * worse) and let SpringBoard use its native idle timer with a 2-minute auto-lock. */
static void configure_auto_lock(void) {
    CFStringRef domain = CFSTR("com.apple.springboard");
    CFPreferencesSetAppValue(CFSTR("SBDisableAutoDim"), kCFBooleanFalse, domain);
    CFPreferencesSetAppValue(CFSTR("SBDontDimOrLockOnAC"), kCFBooleanFalse, domain);
    CFPreferencesSetAppValue(CFSTR("SBDisableIdleSleep"), kCFBooleanFalse, domain);
    /* SBAutoLockTime is stored in seconds (30/60/120/180/240/300; iOS uses 120 for
     * the 2-minute setting). Writing a raw 2 makes SpringBoard treat the value as invalid. */
    int seconds = 120;
    CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &seconds);
    if (value) {
        CFPreferencesSetAppValue(CFSTR("SBAutoLockTime"), value, domain);
        CFRelease(value);
    }
    if (!CFPreferencesAppSynchronize(domain)) {
        NSLog(@"[UniXNU backlight] springboard auto-lock preferences sync failed");
    }
}

__attribute__((constructor)) static void start(void) {
    if (strcmp(getprogname(), "backboardd")) return;
    @autoreleasepool {
        configure_auto_lock();
        dlopen("/System/Library/PrivateFrameworks/CoreBrightness.framework/CoreBrightness", RTLD_NOW);
        gSetCFProperty = (SetCFPropertyFn)dlsym(RTLD_DEFAULT, "IORegistryEntrySetCFProperty");
        Method method = class_getInstanceMethod(objc_getClass("BrightnessSystemInternal"), sel_registerName("initBLControl:"));
        char type[16] = "";
        if (method) method_getArgumentType(method, 2, type, sizeof(type));
        if (!method || method_getNumberOfArguments(method) != 3 || !strchr("qQlL", type[0]) || !type[0]) {
            NSLog(@"[UniXNU backlight] initBLControl: ABI mismatch; inactive");
            return;
        }
        originalInit = (void *)method_setImplementation(method, (IMP)initBLControl);
        swizzle_proxy(objc_getClass("CBBrightnessProxyCA"));
        pthread_t thread;
        if (pthread_create(&thread, NULL, brightness_watch, NULL) == 0) {
            pthread_detach(thread);
        }
        NSLog(@"[UniXNU backlight] physical brightness control selected");
    }
}
