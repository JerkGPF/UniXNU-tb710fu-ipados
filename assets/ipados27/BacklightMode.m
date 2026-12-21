// SPDX-License-Identifier: GPL-3.0-or-later
// CoreBrightness on iPadOS 27 selects VMBLControl when MobileGestalt reports IsVirtualDevice, and that control drops every brightness
// request. The board reports a virtual platform for AMFI (ADT vmm-present) and many other frameworks read the same answer, so it stays
// true. Only backboardd's choice changes: initBLControl: gets the mode a physical device gets (1 instead of 3).
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import <pthread.h>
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
static void (*originalPowerOn)(id, SEL);
static void (*originalPowerOff)(id, SEL);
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
    const io_service_t service = gMarkerService;
    const SetCFPropertyFn set_property = gSetCFProperty;
    if (!service || !set_property) return;
    int marker = value;
    CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &marker);
    if (number) {
        set_property(service, CFSTR("FadePeriod"), number);
        CFRelease(number);
    }
}

static long long read_nits(io_service_t service) {
    long long value = -1;
    CFTypeRef property = IORegistryEntryCreateCFProperty(service, CFSTR("brightness-nits"), kCFAllocatorDefault, 0);
    if (!property) return value;
    if (CFGetTypeID(property) == CFNumberGetTypeID()) {
        CFNumberGetValue((CFNumberRef)property, kCFNumberLongLongType, &value);
    }
    CFRelease(property);
    return value;
}

static void hook_power_on(id self, SEL command) {
    (void)self;
    (void)command;
    set_marker(0x4001);
    if (originalPowerOn) originalPowerOn(self, command);
    set_marker(0x4002);
}

static void hook_power_off(id self, SEL command) {
    (void)self;
    (void)command;
    set_marker(0x4101);
    /* Keep CoreBrightness's brightness model lit across compositor blanks on this
     * port: the panel is blanked by our kernel backlight power path, and no matching
     * power-on notification reaches CoreBrightness after boot/lock. Calling the
     * original power-off drops its model to 0 and leaves the slider stuck there. */
    set_marker(0x4102);
}

static id hook_init_proxy(id self, SEL command, id display) {
    id result = originalInitProxy ? originalInitProxy(self, command, display) : nil;
    if (result) gProxy = (__bridge void *)result;
    return result;
}

static void swizzle_proxy(Class cls) {
    if (!cls) return;
    Method off = class_getInstanceMethod(cls, sel_registerName("brightnessNotificationPowerOff"));
    if (off && method_getNumberOfArguments(off) == 2 && method_getTypeEncoding(off)[0] == 'v') {
        originalPowerOff = (void *)method_setImplementation(off, (IMP)hook_power_off);
    }
    Method on = class_getInstanceMethod(cls, sel_registerName("brightnessNotificationPowerOn"));
    if (on && method_getNumberOfArguments(on) == 2 && method_getTypeEncoding(on)[0] == 'v') {
        originalPowerOn = (void *)method_setImplementation(on, (IMP)hook_power_on);
    }
    Method init = class_getInstanceMethod(cls, sel_registerName("initWithCAWindowServerDisplay:"));
    char arg[16] = "";
    if (init && method_getNumberOfArguments(init) == 3) method_getArgumentType(init, 2, arg, sizeof(arg));
    if (init && method_getNumberOfArguments(init) == 3 && method_getTypeEncoding(init)[0] == '@' && arg[0] == '@') {
        originalInitProxy = (void *)method_setImplementation(init, (IMP)hook_init_proxy);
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
        long long last = read_nits(service);
        if (last >= 0) set_marker(0x1000 | (int)(last == 0 ? 0 : 1));
        for (;;) {
            usleep(200000);
            const long long nits = read_nits(service);
            if (last == 0 && nits > 0) {
                set_marker(0x2001);
                const int rc = notify_post("notificationPowerOn");
                set_marker(0x2100 | (rc & 0xff));
                if (gProxy) {
                    id proxy = (__bridge id)gProxy;
                    set_marker(0x2200);
                    [proxy brightnessNotificationPowerOn];
                    set_marker(0x2201);
                }
                usleep(1000000);
                const long long after = read_nits(service);
                set_marker(after == 0 ? 0x3000 : 0x3001);
            }
            last = nits;
        }
    }
    return NULL;
}

__attribute__((constructor)) static void start(void) {
    if (strcmp(getprogname(), "backboardd")) return;
    @autoreleasepool {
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
