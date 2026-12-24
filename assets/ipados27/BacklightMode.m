// SPDX-License-Identifier: GPL-3.0-or-later
// CoreBrightness on iPadOS 27 selects VMBLControl when MobileGestalt reports IsVirtualDevice, and that control drops every brightness
// request. The board reports a virtual platform for AMFI (ADT vmm-present) and many other frameworks read the same answer, so it stays
// true. Only backboardd's choice changes: initBLControl: gets the mode a physical device gets (1 instead of 3).
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <dlfcn.h>
#import <dispatch/dispatch.h>
#import <pthread.h>
#import <math.h>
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

/* Feed a kernel auto-brightness change into backboardd's brightness model so the
 * Control Center / Settings slider moves with it. CoreBrightness itself does this
 * for its own changes: -[BKDisplayBrightnessController
 * setBrightnessLevel:reason:options:] with options bit 2 (4) updates the stored
 * level and posts UIBacklightLevelChangedNotification, which UIScreen forwards to
 * Control Center; BKSDisplayBrightnessGetCurrent() returns that level. The level
 * is the 0..1 slider position (sqrt(nits/500): the iOS perceived-brightness curve).
 * Only kernel auto publishes bump tb710fu-publish-seq, so slider-originated writes
 * never loop back here. */
static uint32_t gAutoSliderLogs;
static int gAutoSliderMissing;
static void auto_slider_update(long long rawNits) {
    if (rawNits <= 0) return;
    Class cls = objc_getClass("BKDisplayBrightnessController");
    id controller = cls ? ((id (*)(id, SEL))objc_msgSend)((id)cls, sel_registerName("sharedInstance")) : nil;
    if (!controller) {
        if (!gAutoSliderMissing) { gAutoSliderMissing = 1; diag_text("AutoSlider: BKDisplayBrightnessController missing"); }
        return;
    }
    const double nits = (double)rawNits / 65536.0;
    double slider = sqrt(nits / 500.0);
    if (!(slider > 0.0)) slider = 0.0;
    if (slider > 1.0) slider = 1.0;
    ((void (*)(id, SEL, float, id, unsigned long long))objc_msgSend)(
        controller, sel_registerName("setBrightnessLevel:reason:options:"),
        (float)slider, @"BrightnessSystemDidChange", 4ULL);
    if (__atomic_fetch_add(&gAutoSliderLogs, 1u, __ATOMIC_RELAXED) < 48)
        diag_format("AutoSlider nits=%.1f level=%.4f", nits, slider);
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
static void ensure_auto_lock_prefs(void);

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
        /* cfprefsd is certainly up by now; repeat the idempotent migration in case the
         * constructor ran before it and SpringBoard started after. */
        ensure_auto_lock_prefs();
        long long last = read_nits(service);
        long long lastWake = read_number(service, CFSTR("tb710fu-wake-seq"));
        long long lastPub = read_number(service, CFSTR("tb710fu-publish-seq"));
        if (lastWake < 0) lastWake = 0;
        if (lastPub < 0) lastPub = 0;
        if (last >= 0) set_marker(0x1000 | (int)(last == 0 ? 0 : 1));
        unsigned watchTicks = 0;
        for (;;) {
            usleep(200000);
            if (watchTicks < 10u) ++watchTicks;
            const long long nits = read_nits(service);
            const long long wake = read_number(service, CFSTR("tb710fu-wake-seq"));
            const long long pub = read_number(service, CFSTR("tb710fu-publish-seq"));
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
            if (pub > 0 && pub != lastPub && watchTicks >= 10u) {
                const long long currentNits = read_nits(service);
                auto_slider_update(currentNits > 0 ? currentNits : nits);
            }
            if (wake >= 0) lastWake = wake;
            if (pub >= 0) lastPub = pub;
            last = nits;
        }
    }
    return NULL;
}

static io_service_t find_backlight_service(void) {
    io_service_t service = 0;
    CFMutableDictionaryRef match = IOServiceMatching("AppleARMBacklight");
    if (match) {
        io_iterator_t iterator = 0;
        if (IOServiceGetMatchingServices(0, match, &iterator) == KERN_SUCCESS) {
            service = IOIteratorNext(iterator);
            if (iterator) IOObjectRelease(iterator);
        }
    }
    return service;
}

/* Remove the bring-up SBDisable* keys (they persist as False in older Data seeds and
 * fuxi removes them entirely so native Auto-Lock works). Keep the user's valid
 * SBAutoLockTime (30..300 seconds, or 0 = Never); only seed 120 when absent/invalid. */
static void ensure_auto_lock_prefs(void) {
    CFStringRef domain = CFSTR("com.apple.springboard");
    CFPreferencesSetAppValue(CFSTR("SBDisableAutoDim"), NULL, domain);
    CFPreferencesSetAppValue(CFSTR("SBDontDimOrLockOnAC"), NULL, domain);
    CFPreferencesSetAppValue(CFSTR("SBDisableIdleSleep"), NULL, domain);
    Boolean valid = NO;
    int seconds = 120;
    CFPropertyListRef current = CFPreferencesCopyAppValue(CFSTR("SBAutoLockTime"), domain);
    if (current && CFGetTypeID(current) == CFNumberGetTypeID()) {
        int existing = -1;
        if (CFNumberGetValue((CFNumberRef)current, kCFNumberIntType, &existing)) {
            if (existing == 0 || (existing >= 30 && existing <= 300)) {
                valid = YES;
                seconds = existing;
            }
        }
    }
    if (current) CFRelease(current);
    if (!valid) {
        CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &seconds);
        if (value) {
            CFPreferencesSetAppValue(CFSTR("SBAutoLockTime"), value, domain);
            CFRelease(value);
        }
    }
    const Boolean synced = CFPreferencesAppSynchronize(domain);
    CFPropertyListRef dim = CFPreferencesCopyAppValue(CFSTR("SBDisableAutoDim"), domain);
    CFPropertyListRef ac = CFPreferencesCopyAppValue(CFSTR("SBDontDimOrLockOnAC"), domain);
    CFPropertyListRef slp = CFPreferencesCopyAppValue(CFSTR("SBDisableIdleSleep"), domain);
    diag_format("AutoLock: prefs sync=%d time=%d keys=%d%d%d",
                synced ? 1 : 0, seconds, dim != NULL, ac != NULL, slp != NULL);
    if (dim) CFRelease(dim);
    if (ac) CFRelease(ac);
    if (slp) CFRelease(slp);
}

/* SpringBoard's GlobalBacklightIdleTimer re-sends the identical
 * AWAttentionAwarenessClient configuration with shouldReset=YES about once per second.
 * That reset zeros backboardd's attention-lost countdown before the 20s/30s Auto-Lock
 * timeout can fire. Keep the configuration (and switch attention detection off because
 * TB710FU has no Pearl/TrueDepth sensor) but suppress identical redundant resets; real
 * HID input resets the timer inside backboardd, and genuine timeout/mode changes alter
 * the signature or clear it on suspend/resume/invalidate. */
static char gIdleSigKey;
static BOOL gIdleHooked;
static uint32_t gIdleCfgLogged;
static uint32_t gIdleApplyLogged;
static uint32_t gIdleSuppressLogged;
static uint32_t gIdleSuppressed;
static BOOL gIdleAttentionLogged;

static NSString *idle_config_signature(id cfg) {
    if (!cfg) return @"nil";
    SEL idSel = @selector(identifier);
    SEL toSel = sel_registerName("attentionLostTimeouts");
    SEL mkSel = sel_registerName("eventMask");
    SEL siSel = sel_registerName("samplingInterval");
    SEL sdSel = sel_registerName("samplingDelay");
    id ident = [cfg respondsToSelector:idSel] ? ((id (*)(id, SEL))objc_msgSend)(cfg, idSel) : nil;
    id timeouts = [cfg respondsToSelector:toSel] ? ((id (*)(id, SEL))objc_msgSend)(cfg, toSel) : nil;
    unsigned long long mask = [cfg respondsToSelector:mkSel] ? ((unsigned long long (*)(id, SEL))objc_msgSend)(cfg, mkSel) : 0ull;
    double si = [cfg respondsToSelector:siSel] ? ((double (*)(id, SEL))objc_msgSend)(cfg, siSel) : 0.0;
    double sd = [cfg respondsToSelector:sdSel] ? ((double (*)(id, SEL))objc_msgSend)(cfg, sdSel) : 0.0;
    NSMutableArray *sortedTo = [NSMutableArray array];
    if ([timeouts isKindOfClass:[NSSet class]]) {
        for (NSNumber *n in (NSSet *)timeouts) [sortedTo addObject:[NSString stringWithFormat:@"%.3f", [n doubleValue]]];
    } else if ([timeouts isKindOfClass:[NSArray class]]) {
        for (NSNumber *n in (NSArray *)timeouts) [sortedTo addObject:[NSString stringWithFormat:@"%.3f", [n doubleValue]]];
    } else if (timeouts) {
        [sortedTo addObject:[timeouts description]];
    }
    [sortedTo sortUsingSelector:@selector(compare:)];
    return [NSString stringWithFormat:@"%@|%@|0x%llx|%.3f|%.3f",
            ident ?: @"", [sortedTo componentsJoinedByString:@","], mask, si, sd];
}

static BOOL filter_idle_timer_config(id client, id cfg, BOOL shouldReset) {
    if (!cfg || ![cfg respondsToSelector:@selector(identifier)]) return shouldReset;
    id ident = ((id (*)(id, SEL))objc_msgSend)(cfg, @selector(identifier));
    if (![ident isKindOfClass:[NSString class]]) return shouldReset;
    const char *identText = [(NSString *)ident UTF8String];
    if (gIdleCfgLogged < 10u) {
        ++gIdleCfgLogged;
        diag_format("AutoLock: cfg %s reset=%d", identText ? identText : "?", shouldReset ? 1 : 0);
    }
    if (![(NSString *)ident containsString:@"GlobalBacklightIdleTimer"]) return shouldReset;
    SEL setAttn = sel_registerName("setActivateAttentionDetection:");
    if ([cfg respondsToSelector:setAttn]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(cfg, setAttn, NO);
        if (!gIdleAttentionLogged) {
            gIdleAttentionLogged = YES;
            diag_text("AutoLock: idle attention=off");
        }
    }
    NSString *sig = idle_config_signature(cfg);
    NSString *prev = (NSString *)objc_getAssociatedObject(client, &gIdleSigKey);
    const BOOL sameConfig = prev && [prev isEqualToString:sig];
    if (!sameConfig) {
        objc_setAssociatedObject(client, &gIdleSigKey, sig, OBJC_ASSOCIATION_COPY_NONATOMIC);
    }
    if (shouldReset && sameConfig) {
        const uint32_t idx = __atomic_add_fetch(&gIdleSuppressed, 1u, __ATOMIC_RELAXED);
        if (gIdleSuppressLogged < 6u) {
            ++gIdleSuppressLogged;
            diag_format("AutoLock: idle suppress #%u", idx);
        }
        return NO;
    }
    if (gIdleApplyLogged < 8u) {
        ++gIdleApplyLogged;
        diag_format("AutoLock: idle apply #%u reset=%d", gIdleApplyLogged, shouldReset ? 1 : 0);
    }
    return shouldReset;
}

static void hook_idle_timer(void) {
    if (gIdleHooked) return;
    Class cls = objc_getClass("AWAttentionAwarenessClient");
    if (!cls) return;
    SEL selErr = sel_registerName("setConfiguration:shouldReset:error:");
    Method mErr = class_getInstanceMethod(cls, selErr);
    if (!mErr || method_getNumberOfArguments(mErr) != 5) return;
    gIdleHooked = YES;
    static __thread int inSetCfg = 0;
    __block BOOL (*origErr)(id, SEL, id, BOOL, NSError **) = (BOOL (*)(id, SEL, id, BOOL, NSError **))method_getImplementation(mErr);
    method_setImplementation(mErr, imp_implementationWithBlock(^BOOL(id self, id cfg, BOOL shouldReset, NSError **err) {
        BOOL effectiveReset = shouldReset;
        if (!inSetCfg) {
            inSetCfg = 1;
            effectiveReset = filter_idle_timer_config(self, cfg, shouldReset);
            BOOL ok = origErr(self, selErr, cfg, effectiveReset, err);
            inSetCfg = 0;
            return ok;
        }
        return origErr(self, selErr, cfg, effectiveReset, err);
    }));
    SEL sel2 = sel_registerName("setConfiguration:shouldReset:");
    Method m2 = class_getInstanceMethod(cls, sel2);
    if (m2 && method_getNumberOfArguments(m2) == 4) {
        __block void (*orig2)(id, SEL, id, BOOL) = (void (*)(id, SEL, id, BOOL))method_getImplementation(m2);
        method_setImplementation(m2, imp_implementationWithBlock(^void(id self, id cfg, BOOL shouldReset) {
            BOOL effectiveReset = shouldReset;
            if (!inSetCfg) {
                inSetCfg = 1;
                effectiveReset = filter_idle_timer_config(self, cfg, shouldReset);
                orig2(self, sel2, cfg, effectiveReset);
                inSetCfg = 0;
                return;
            }
            orig2(self, sel2, cfg, effectiveReset);
        }));
    }
    const char *clearSels[] = {"suspendWithError:", "resumeWithError:", "invalidateWithError:"};
    for (unsigned i = 0; i < 3; ++i) {
        SEL cs = sel_registerName(clearSels[i]);
        Method cm = class_getInstanceMethod(cls, cs);
        if (cm && method_getNumberOfArguments(cm) == 3) {
            __block BOOL (*origC)(id, SEL, NSError **) = (BOOL (*)(id, SEL, NSError **))method_getImplementation(cm);
            method_setImplementation(cm, imp_implementationWithBlock(^BOOL(id self, NSError **err) {
                objc_setAssociatedObject(self, &gIdleSigKey, nil, OBJC_ASSOCIATION_ASSIGN);
                return origC(self, cs, err);
            }));
        }
    }
    diag_text("AutoLock: idle hook installed");
}

static void autolock_report(void) {
    CFStringRef domain = CFSTR("com.apple.springboard");
    int seconds = -1;
    CFPropertyListRef value = CFPreferencesCopyAppValue(CFSTR("SBAutoLockTime"), domain);
    if (value && CFGetTypeID(value) == CFNumberGetTypeID()) {
        CFNumberGetValue((CFNumberRef)value, kCFNumberIntType, &seconds);
    }
    if (value) CFRelease(value);
    CFPropertyListRef dim = CFPreferencesCopyAppValue(CFSTR("SBDisableAutoDim"), domain);
    CFPropertyListRef ac = CFPreferencesCopyAppValue(CFSTR("SBDontDimOrLockOnAC"), domain);
    CFPropertyListRef slp = CFPreferencesCopyAppValue(CFSTR("SBDisableIdleSleep"), domain);
    diag_format("AutoLock: state hook=%d svc=%u time=%d keys=%d%d%d",
                gIdleHooked ? 1 : 0, (unsigned)gMarkerService, seconds,
                dim != NULL, ac != NULL, slp != NULL);
    if (dim) CFRelease(dim);
    if (ac) CFRelease(ac);
    if (slp) CFRelease(slp);
}

__attribute__((constructor)) static void start(void) {
    if (!strcmp(getprogname(), "SpringBoard")) {
        @autoreleasepool {
            gSetCFProperty = (SetCFPropertyFn)dlsym(RTLD_DEFAULT, "IORegistryEntrySetCFProperty");
            const io_service_t service = find_backlight_service();
            if (service) gMarkerService = service;
            ensure_auto_lock_prefs();
            hook_idle_timer();
            autolock_report();
            for (int i = 1; i <= 10; ++i) {
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)i * 500 * 1000000ull), dispatch_get_main_queue(), ^{
                    if (!gMarkerService) {
                        const io_service_t late = find_backlight_service();
                        if (late) gMarkerService = late;
                    }
                    hook_idle_timer();
                    if (i == 5 || i == 10) autolock_report();
                });
            }
        }
        return;
    }
    if (strcmp(getprogname(), "backboardd")) return;
    @autoreleasepool {
        ensure_auto_lock_prefs();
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
