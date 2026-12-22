// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB710FU clear video transport for the macOS 26C5035r user parser.
// Register after the standard UniXNU paravirtualization transport.
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include "AvdDispatch.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" void iris_avd_class_init(void) __asm__("__GLOBAL__sub_I_AvdProvider.cpp");
extern "C" bool iris_avd_available(void);

// IOServiceMatching uses metaclass ancestry. The concrete service and
// client identify the board implementation. No device tree aliases.
class AppleAVD : public IOService {
    OSDeclareAbstractStructors(AppleAVD)
public:
    virtual const avd26::UserParserProfile &parser() const = 0;
};
OSDefineMetaClassAndAbstractStructors(AppleAVD, IOService)

class Tb710fuIrisAVD : public AppleAVD {
    OSDeclareDefaultStructors(Tb710fuIrisAVD)
public:
    const avd26::UserParserProfile &parser() const override { return avd26::irisParser; }
    bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(Tb710fuIrisAVD, AppleAVD)

#include "AvdClient.inc"

namespace {
bool publishCapabilities(IOService *service, const char *key, avd26::Codec codec) {
    auto *caps = OSDictionary::withCapacity(2);
    auto *list = OSArray::withCapacity(3);
    auto *details = OSDictionary::withCapacity(3);
    bool ok = caps && list && details;
    for (const auto &entry : avd26::capabilities) {
        if (!ok || entry.codec != codec) continue;
        char name[12];
        snprintf(name, sizeof name, "%u", entry.profile);
        auto *profile = OSNumber::withNumber(entry.profile, 32);
        auto *level = OSNumber::withNumber(entry.level, 32);
        auto *info = OSDictionary::withCapacity(1);
        ok = profile && level && info && list->setObject(profile) &&
             info->setObject("VTMaxDecodeLevel", level) && details->setObject(name, info);
        OSSafeReleaseNULL(info);
        OSSafeReleaseNULL(level);
        OSSafeReleaseNULL(profile);
    }
    ok = ok && list->getCount() && caps->setObject("VTSupportedProfileArray", list) &&
         caps->setObject("VTPerProfileDetails", details) && service->setProperty(key, caps);
    OSSafeReleaseNULL(details);
    OSSafeReleaseNULL(list);
    OSSafeReleaseNULL(caps);
    return ok;
}
}

bool Tb710fuIrisAVD::start(IOService *provider) {
    if (!parser().valid() || !iris_avd_available() || !AppleAVD::start(provider)) return false;
    // The ordinary IOService user-client path preserves the owning task,
    // security token and the kernel's service-open policy. Advertise no
    // protected path, level 6, compressed output or peak-rate flags.
    const bool ready = setProperty("IrisBackend", "TB710FU SM8650 Iris33") &&
                       setProperty("IrisParserABI", parser().deviceType, 32) &&
                       setProperty("IOUserClientClass", "Tb710fuIrisAVDClient") &&
                       setProperty("NativeSandboxGrantProcess", "*") &&
                       setProperty("AVCSupported", uint64_t(1), 64) &&
                       setProperty("HEVCSupported", true) &&
                       publishCapabilities(this, "IOAVDH264DecodeCapabilities", avd26::Codec::AVC) &&
                       publishCapabilities(this, "IOAVDHEVCDecodeCapabilities", avd26::Codec::HEVC);
    if (!ready) {
        AppleAVD::stop(provider);
        return false;
    }
    registerService(kIOServiceSynchronous);
    return true;
}

// One attempt after the normal transport is up. A collision or
// unavailable decoder leaves the existing transport alone.
static int publishIrisAVD() {
    if (!iris_avd_available()) return -1;
    const char *names[] = {"AppleAVD", "Tb710fuIrisAVD", "Tb710fuIrisAVDClient"};
    for (const auto *name : names) {
        const OSSymbol *symbol = OSSymbol::withCString(name);
        if (!symbol) return -2;
        const bool registered = OSMetaClass::getMetaClassWithName(symbol) != nullptr;
        symbol->release();
        if (registered) return -3;
    }
    void *module = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!module) return -5;
    iris_avd_class_init();
    if (OSMetaClass::postModLoad(module)) return -6;
    // VideoToolbox searches recursively from the MTLDevice's IOService.
    // Keep both codec dictionaries on the decoder and do not change any
    // properties of the accelerator itself.
    auto *match = IOService::serviceMatching("AGXAccelerator");
    // The two board drivers start on separate workers during boot.
    auto *render = match ? IOService::waitForMatchingService(match, 15000000000ULL) : nullptr;
    OSSafeReleaseNULL(match);
    if (!render) return -4;
    auto *prop = render->copyProperty("MetalPluginName");
    const auto *plugin = OSDynamicCast(OSString, prop);
    const bool native = plugin && plugin->isEqualTo("NativeAdrenoMetal");
    OSSafeReleaseNULL(prop);
    int result = -4;
    if (native && !render->isInactive()) {
        auto *service = OSTypeAlloc(Tb710fuIrisAVD);
        if (!service) result = -7;
        else if (!service->init() || !service->attach(render)) result = -8;
        else if (!service->start(render)) {
            service->detach(render);
            result = -9;
        } else result = 1;
        OSSafeReleaseNULL(service);
    }
    render->release();
    return result;
}

extern "C" int iris_avd_attach(int request) {
    static int state;
    int observed = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
    if (!request || observed) return observed;
    if (!__atomic_compare_exchange_n(&state, &observed, 2, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return observed;
    const int result = publishIrisAVD();
    __atomic_store_n(&state, result, __ATOMIC_RELEASE);
    return result;
}
