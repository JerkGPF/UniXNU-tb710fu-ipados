// SPDX-License-Identifier: BSD-2-Clause-Patent
// iPadOS 27 panel brightness service for the TB710FU SY7758 backlight.
//
// CoreBrightness (backboardd) finds a backlight through a service with
// `backlight-control = true` that conforms to AppleARMBacklight, reads the
// level/nits ranges from IODisplayParameters, then sets `brightness-nits`
// (signed 16.16 nits) on iPadOS 27, or `brightness` + `FadePeriod` on older
// systems. This class cannot itself be named AppleARMBacklight: AppleARMPlatform
// already owns that class name and a duplicate panics on registration. Instead,
// like repo/UniXNU-sheng/package/AppleARMBacklight.cpp, it impersonates the
// AppleARMBacklight metaclass via getMetaClass after finding it by name.
//
// The actual I2C writes stay in Tb710fuBacklightPm.cpp; this service only owns
// the IOService property/interface contract and hands levels to the existing
// thread_call worker.

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <string.h>

#include "Tb710fuInput.h"
extern "C" {
#include "Tb710fuBacklightCore.h"
}

extern "C" uint64_t mach_continuous_time(void);
extern kmod_info_t g_kernel_kmod_info;
extern "C" void tb710fu_backlight_service_static_init(void)
    __asm__("__GLOBAL__sub_I_Tb710fuBacklightService.cpp");

namespace {
constexpr uint32_t kMinNits = TB710FU_BACKLIGHT_MIN_NITS;
constexpr uint32_t kMidNits = TB710FU_BACKLIGHT_MID_NITS;
constexpr uint32_t kMaxNits = TB710FU_BACKLIGHT_MAX_NITS;
constexpr uint32_t kMaxLevel = TB710FU_SY7758_MAX_LEVEL;
unsigned gRequests;
unsigned gPublished;
unsigned gSetCalls;
unsigned gNitsCalls;
unsigned gZeroCalls;
unsigned gPublishCalls;
unsigned gPublishFail;
int32_t gLastRaw;
uint32_t gLastGoal;
uint32_t gLastPublished;
uint32_t gStarted;
uint32_t gWakeSeq;
uint32_t gPublishSeq;
volatile uint64_t gDisplayOnTs;
unsigned gKeyLogs;
unsigned gDiagLogs;
unsigned gSliderLogs;

}

class Tb710fuBacklightService;
static Tb710fuBacklightService *volatile gService;

class Tb710fuBacklightService : public IOService {
    OSDeclareDefaultStructors(Tb710fuBacklightService)

    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {return gAppleClass;}

    bool impersonate() {
        enum {kSlots = 320, kGetMetaClass = 7};
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gAppleClass) return false;
#if __has_feature(ptrauth_calls)
        // arm64e: copied vtables would not authenticate; getMetaClass itself
        // answers the AppleARMBacklight metaclass once this flag is set.
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#endif
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
    }

    static int32_t quantizedNitsForLevel(uint32_t level) {
        const unsigned milli = tb710fu_backlight_milli_nits_for_level(level, kMaxNits);
        return (int32_t)((((uint64_t)milli << 16) + 500ULL) / 1000ULL);
    }

    void publish(uint32_t value, int32_t rawNits) {
        OSDictionary *brightness = OSDictionary::withCapacity(3);
        OSDictionary *milliNits = OSDictionary::withCapacity(3);
        OSDictionary *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32);
        OSNumber *max = OSNumber::withNumber(kMaxLevel, 32);
        OSNumber *current = OSNumber::withNumber(value, 32);
        OSNumber *minMilli = OSNumber::withNumber((uint64_t)kMinNits * 1000ULL, 32);
        OSNumber *maxMilli = OSNumber::withNumber((uint64_t)kMaxNits * 1000ULL, 32);
        const unsigned milli = tb710fu_backlight_milli_nits_for_level(value, kMaxNits);
        OSNumber *currentMilli = OSNumber::withNumber(milli, 32);
        bool ok = false;
        if (brightness && milliNits && parameters && min && max && current &&
            minMilli && maxMilli && currentMilli) {
            brightness->setObject("min", min);
            brightness->setObject("max", max);
            brightness->setObject("value", current);
            milliNits->setObject("min", minMilli);
            milliNits->setObject("max", maxMilli);
            milliNits->setObject("value", currentMilli);
            parameters->setObject("brightness", brightness);
            // BrightnessControl takes the nits range and current nits from here on iPadOS 27.
            parameters->setObject("BrightnessMilliNits", milliNits);
            ok = setProperty("IODisplayParameters", parameters);
            if (OSNumber *nits = OSNumber::withNumber((uint32_t)(rawNits > 0 ? rawNits : 0), 32)) {
                setProperty("brightness-nits", nits);
                nits->release();
            }
        }
        gLastPublished = value;
        ++gPublishCalls;
        if (!ok) ++gPublishFail;
        if (gPublished < 128u) {
            ++gPublished;
            printf("TB710FU BacklightSvc: publish level=%u milli=%u nitsRaw=0x%x ok=%u\n",
                   value, milli, (unsigned)rawNits, ok ? 1u : 0u);
        }
        OSSafeReleaseNULL(min); OSSafeReleaseNULL(max); OSSafeReleaseNULL(current);
        OSSafeReleaseNULL(minMilli); OSSafeReleaseNULL(maxMilli); OSSafeReleaseNULL(currentMilli);
        OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milliNits); OSSafeReleaseNULL(parameters);
    }

    void publishCalibration() {
        const int32_t table[] = {(int32_t)(kMinNits << 16), (int32_t)(kMidNits << 16),
                                 (int32_t)(kMaxNits << 16)};
        if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // LmaxProduct is read as 4 bytes of 16.16; Lmin/MidProduct are numbers.
        if (OSData *value = OSData::withBytes(&table[2], sizeof table[2])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
        const struct {const char *key; uint32_t nits;} products[] = {
            {"LminProduct", kMinNits}, {"LmidProduct", kMidNits},
        };
        for (const auto &product : products) {
            if (OSNumber *value = OSNumber::withNumber(product.nits, 32)) {
                setProperty(product.key, value);
                value->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct {const char *key; uint32_t nits;} fields[] = {
            {"lMinProduct", kMinNits}, {"lMidProduct", kMidNits}, {"lMaxProduct", kMaxNits},
            {"lMinPanel", kMinNits}, {"lMidPanel", kMidNits}, {"lMaxPanel", kMaxNits},
        };
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber((uint64_t)field.nits << 16, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }

public:
    void republish(uint32_t level) {
        publish(level, quantizedNitsForLevel(level));
        // The kernel auto-brightness loop (and wake restore) changes the panel behind
        // CoreBrightness's back. Bump a sequence the backboardd hook watches so it can
        // feed the new level into BKDisplayBrightnessController for the Control Center
        // slider; CoreBrightness-originated writes do not bump it.
        const uint32_t seq = __atomic_add_fetch(&gPublishSeq, 1u, __ATOMIC_RELAXED);
        if (OSNumber *number = OSNumber::withNumber(seq, 32)) {
            setProperty("tb710fu-publish-seq", number);
            number->release();
        }
        if (OSNumber *number = OSNumber::withNumber(level, 32)) {
            setProperty("tb710fu-publish-level", number);
            number->release();
        }
    }

    void bumpWakeSeq() {
        const uint32_t seq = __atomic_add_fetch(&gWakeSeq, 1u, __ATOMIC_RELAXED);
        if (OSNumber *number = OSNumber::withNumber(seq, 32)) {
            setProperty("tb710fu-wake-seq", number);
            number->release();
        }
        // SpringBoard's GlobalBacklightIdleTimer computes idle time from this
        // display-on timestamp. It must stay constant while the display is on
        // and only advance when the panel actually turns back on (wake).
        const uint64_t wakeTs = mach_continuous_time();
        __atomic_store_n(&gDisplayOnTs, wakeTs, __ATOMIC_RELEASE);
        setProperty("displayOnContinuousTimestamp", (unsigned long long)wakeTs, 64);
    }

    using IOService::copyProperty;
    OSObject *copyDisplayTimestamp() const {
        uint64_t ts = __atomic_load_n(&gDisplayOnTs, __ATOMIC_ACQUIRE);
        if (!ts) {
            ts = mach_continuous_time();
            __atomic_store_n(&gDisplayOnTs, ts, __ATOMIC_RELEASE);
        }
        return OSNumber::withNumber((unsigned long long)ts, 64);
    }
    OSObject *copyProperty(const char *aKey) const override {
        if (aKey && !strcmp(aKey, "displayOnContinuousTimestamp")) return copyDisplayTimestamp();
        return IOService::copyProperty(aKey);
    }
    OSObject *copyProperty(const OSSymbol *aKey) const override {
        if (aKey && !strcmp(aKey->getCStringNoCopy(), "displayOnContinuousTimestamp")) return copyDisplayTimestamp();
        return IOService::copyProperty(aKey);
    }

    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        // Diagnostic text channel for the backboardd hook (BacklightMode.m): bounded prints.
        if (OSString *diag = OSDynamicCast(OSString, dictionary->getObject("tb710fu-diag"))) {
            const char *text = diag->getCStringNoCopy();
            if (text && gDiagLogs < 1024u) {
                ++gDiagLogs;
                printf("TB710FU BacklightDiag: %s\n", text);
            }
            return kIOReturnSuccess;
        }
        ++gSetCalls;
        uint32_t goal = 0;
        int32_t raw = 0;
        const char *source = nullptr;
        bool isNits = false;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
            raw = (int32_t)nits->unsigned32BitValue();
            goal = tb710fu_backlight_level_for_nits(raw, kMaxNits);
            source = "brightness-nits";
            isNits = true;
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
            raw = (int32_t)brightness->unsigned32BitValue();
            goal = raw < 0 ? 0u : (uint32_t)raw > kMaxLevel ? kMaxLevel : (uint32_t)raw;
            source = "brightness";
        } else {
            OSNumber *slider = OSDynamicCast(OSNumber, dictionary->getObject("DisplayBrightnessSliderPosition"));
            OSNumber *cap = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits-cap"));
            OSNumber *display = OSDynamicCast(OSNumber, dictionary->getObject("DisplayBrightness"));
            /* FadePeriod and the slider keys are written by CoreBrightness during its own
             * fade/power transitions. They are not level requests and must stay silent:
             * logging each one on the serial console burned CPU and the FadePeriod write
             * itself was re-entering CoreBrightness's fade path. */
            if (gRequests < 16u) {
                ++gRequests;
                printf("TB710FU BacklightSvc: setProperties keys=%u slider=%d display=%d cap=%d\n",
                       dictionary->getCount(),
                       slider ? (int)slider->unsigned32BitValue() : -1,
                       display ? (int)display->unsigned32BitValue() : -1,
                       cap ? (int)cap->unsigned32BitValue() : -1);
            }
            if (slider && gSliderLogs < 32u) {
                ++gSliderLogs;
                printf("TB710FU BacklightSvc: slider#%u pos=%u keys=%u pub=%u\n",
                       gSliderLogs, (unsigned)slider->unsigned32BitValue(),
                       (unsigned)dictionary->getCount(), gLastPublished);
            }
            return kIOReturnSuccess;
        }
        if (isNits) {
            ++gNitsCalls;
            if (goal == 0u) ++gZeroCalls;
        }
        gLastRaw = raw;
        gLastGoal = goal;
        /* A blank/dim request (brightness-nits 0) must not overwrite the displayed
         * IODisplayParameters/brightness-nits values with 0: CoreBrightness keeps
         * its logical brightness model at 0 otherwise and ignores the slider until a
         * display power-on notification that this port never emits. The panel is
         * blanked by the separate power path, which restores the saved hardware level. */
        if (isNits && raw <= 0) {
            /* iPadOS blanks the display on screen lock/idle by fading brightness to 0.
             * Dropping the request left the SY7758 lit on auto-lock; extinguish the panel
             * here (the saved level is kept, and the first woke frame or wake sequence
             * restores it through tb710fu_backlight_power(true)/service_sync). */
            if (!tb710fu_backlight_is_off()) {
                const bool off = tb710fu_backlight_power(false);
                if (gRequests < 128u) {
                    ++gRequests;
                    printf("TB710FU BacklightSvc: brightness-nits raw=0x%x zero -> panel %s (pub=%u)\n",
                           (unsigned)raw, off ? "OFF" : "off-failed", gLastPublished);
                }
            }
            return kIOReturnSuccess;
        }
        if (gRequests < 128u) {
            ++gRequests;
            printf("TB710FU BacklightSvc: %s raw=0x%x -> level %u (set#%u nits#%u zero#%u)\n",
                   source, (unsigned)raw, goal, gSetCalls, gNitsCalls, gZeroCalls);
        }
        uint32_t autoLevel = 0u;
        if (tb710fu_backlight_auto_override(goal, &autoLevel)) {
            /* CoreBrightness echo of its own fade/boot/wake write: keep the ALS level and
             * publish it back once. An unconditional publish here re-triggered setProperties
             * forever (and was the source of the endless marker/nits churn). */
            if (autoLevel && autoLevel != gLastPublished)
                publish(autoLevel, quantizedNitsForLevel(autoLevel));
            return kIOReturnSuccess;
        }
        if (goal) tb710fu_backlight_submit_level(goal);
        const int32_t publishNits = isNits ? (raw > 0 ? raw : 0) : quantizedNitsForLevel(goal);
        publish(goal, publishNits);
        return kIOReturnSuccess;
    }

    bool startService() {
        IOService *provider = IOService::getPlatform();
        if (!provider) provider = IOService::getResourceService();
        if (!provider || !attach(provider)) return false;
        uint32_t control = 1;
        PE_parse_boot_argn("backlight-control", &control, sizeof control);
        const bool impersonated = control == 1u && impersonate() && gAppleClass != nullptr;
        if (impersonated) {
            // CoreBrightness/backboardd's sandbox only lets these processes set
            // properties on AppleARMBacklight; the grant is checked by
            // zzwb-native-sandbox-grant-set-properties.patch in our XNU series.
            setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
            setProperty("backlight-control", true);
            const uint8_t force = 1;
            if (OSData *data = OSData::withBytes(&force, sizeof force)) {
                setProperty("force-brightness-control", data);
                data->release();
            }
        }
        publishCalibration();
        int percent = 0;
        (void)tb710fu_backlight_panel_get(&percent);
        uint32_t current = 0;
        tb710fu_backlight_auto_get_info(nullptr, nullptr, nullptr, &current);
        if (!current) {
            current = tb710fu_backlight_level_for_percent((unsigned)(percent > 0 ? percent : 50));
        }
        const bool native = tb710fu_backlight_start_native(&percent);
        publish(current, quantizedNitsForLevel(current));
        const uint64_t bootTs = mach_continuous_time();
        __atomic_store_n(&gDisplayOnTs, bootTs, __ATOMIC_RELEASE);
        setProperty("displayOnContinuousTimestamp", (unsigned long long)bootTs, 64);
        __atomic_store_n(&gService, this, __ATOMIC_RELEASE);
        registerService();
        printf("TB710FU BacklightSvc: published (AppleARMBacklight=%u native=%u level=%u/%u nits=%u..%u)\n",
               impersonated ? 1u : 0u, native ? 1u : 0u, current, (unsigned)kMaxLevel,
               (unsigned)kMinNits, (unsigned)kMaxNits);
        return true;
    }
};

#if __has_feature(ptrauth_calls)
Tb710fuBacklightService::MetaClass Tb710fuBacklightService::gMetaClass;
const OSMetaClass * const Tb710fuBacklightService::metaClass = &Tb710fuBacklightService::gMetaClass;
const OSMetaClass * const Tb710fuBacklightService::superClass = &IOService::gMetaClass;
Tb710fuBacklightService::Tb710fuBacklightService(const OSMetaClass *meta) : IOService(meta) {}
Tb710fuBacklightService::~Tb710fuBacklightService() {}
const OSMetaClass *Tb710fuBacklightService::getMetaClass() const
{
    return __atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass ? gAppleClass : &gMetaClass;
}
OSMetaClassConstructorInit(Tb710fuBacklightService, IOService, )
OSDefineDefaultStructors(Tb710fuBacklightService, IOService)
#else
OSDefineMetaClassAndStructors(Tb710fuBacklightService, IOService)
#endif

extern "C" void tb710fu_backlight_service_start(void)
{
    int enabled = 1;
    PE_parse_boot_argn("tb710fu-backlight", &enabled, sizeof enabled);
    if (enabled == 0) {
        printf("TB710FU BacklightSvc: skipped (tb710fu-backlight=0)\n");
        return;
    }
    if (__atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL) != 0u) return;
    void *modHandle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!modHandle) {
        printf("TB710FU BacklightSvc: preModLoad failed\n");
        __atomic_store_n(&gStarted, 0u, __ATOMIC_RELEASE);
        return;
    }
    tb710fu_backlight_service_static_init();
    const OSReturn status = OSMetaClass::postModLoad(modHandle);
    if (status != kOSReturnSuccess) {
        printf("TB710FU BacklightSvc: postModLoad failed %x\n", (unsigned)status);
        __atomic_store_n(&gStarted, 0u, __ATOMIC_RELEASE);
        return;
    }
    Tb710fuBacklightService *service = OSTypeAlloc(Tb710fuBacklightService);
    if (!service) return;
    if (!service->init()) {
        service->release();
        return;
    }
    if (!service->startService()) {
        printf("TB710FU BacklightSvc: failed to publish\n");
        service->release();
        return;
    }
    service->release();
}

extern "C" void tb710fu_backlight_service_publish_level(uint32_t level)
{
    Tb710fuBacklightService *service = __atomic_load_n(&gService, __ATOMIC_ACQUIRE);
    if (!service || !level) return;
    service->republish(level);
}

extern "C" void tb710fu_backlight_service_sync(void)
{
    Tb710fuBacklightService *service = __atomic_load_n(&gService, __ATOMIC_ACQUIRE);
    if (!service) return;
    uint32_t current = 0;
    tb710fu_backlight_auto_get_info(nullptr, nullptr, nullptr, &current);
    if (!current) return;
    service->republish(current);
    service->bumpWakeSeq();
}

extern "C" void tb710fu_backlight_service_report(void)
{
    printf("TB710FU BacklightSvc: setCalls=%u nitsCalls=%u zeroCalls=%u lastRaw=0x%x lastGoal=%u "
           "pubCalls=%u lastPub=%u pubFail=%u logged=%u/%u k=%u d=%u\n",
           gSetCalls, gNitsCalls, gZeroCalls, (unsigned)gLastRaw, gLastGoal,
           gPublishCalls, gLastPublished, gPublishFail, gRequests, gPublished,
           gKeyLogs, gDiagLogs);
    printf("TB710FU BacklightSvc: sliderLogs=%u\n", gSliderLogs);
    uint32_t mlux = 0, goal = 0, cur = 0, stats[8] = {0};
    int32_t trim = 0;
    tb710fu_backlight_auto_get_info(&mlux, &trim, &goal, &cur);
    tb710fu_backlight_auto_stats(stats);
    printf("TB710FU BacklightSvc: auto mlux=%u ema=%u trim=%d goal=%u cur=%u base=%u luxCalls=%u goalChanges=%u min=%u max=%u trimUpdates=%u sets=%u\n",
           mlux, stats[7], trim, goal, cur, stats[6], stats[0], stats[1], stats[2], stats[3], stats[4], stats[5]);
}
