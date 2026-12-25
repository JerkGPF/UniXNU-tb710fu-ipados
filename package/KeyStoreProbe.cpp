// SPDX-License-Identifier: BSD-2-Clause-Patent
// Mutually exclusive offline probes: unchanged target keystore loading, or
// ephemeral notification-only service. Neither supplies keys or unlock state.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSKext.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
#include "NativeKeyStoreIdentityFile.h"
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include "NativeKeyStoreKeybagFile.h"
#endif
extern kmod_info_t g_kernel_kmod_info;
extern "C" int proc_selfpid(void) __attribute__((weak_import));
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
extern "C" volatile dev_t native_owner_data_device __attribute__((weak_import));
extern "C" volatile int native_owner_data_stage __attribute__((weak_import));
extern "C" volatile int native_owner_data_status __attribute__((weak_import));
#endif
extern "C" int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1) __attribute__((weak_import));
extern "C" void native_keyevents_static_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" IOService *native_keyevents_allocate(void);
extern "C" {
volatile uint32_t native_keyevents_stage, native_keyevents_refused_opens;
volatile int native_keyevents_status = -1;
volatile uint64_t native_keyevents_service;
void native_keyevents_open_refused(void) {
    native_keyevents_refused_opens = native_keyevents_refused_opens + 1;
}
// aks=1: the owned AppleKeyStore answers the state queries (no passcode, nothing locked); counters feed the diagnostic
// page's extension rows (slots 0-1): opens/calls, then selector:count per selector seen ('e' = the last answer was an error).
extern char boot_progress_ext[8][48];
volatile uint32_t native_aks_opens, native_aks_calls;
static volatile uint32_t aks_count[96];
static volatile int32_t aks_rc[96];
bool native_aks_state_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        cached = PE_parse_boot_argn("aks", &value, sizeof(value)) && value == 1;
    }
    return cached == 1;
}
// aks-sls=<n> overrides the reported lock state (default 0 = unlocked; 3 = MobileKeyBag's "no passcode").
uint32_t native_aks_lock_state(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        if (!PE_parse_boot_argn("aks-sls", &value, sizeof(value)) || value > 7) value = 0;
        cached = (int)value;
    }
    return (uint32_t)cached;
}
// Per-user bag handles (< -3 except AKSHandle.systemKeychain = -6) report kIOReturnNotFound on macOS.
int native_aks_per_user_not_found(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-user-notfound", &value, sizeof(value))) mode = value ? 1 : 0;
        cached = mode;
    }
    return cached;
}
// aks_lock_device (sel 8/32) latches a soft screen-lock flag on macOS.
int native_aks_soft_screen_lock(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-screen-lock", &value, sizeof(value))) mode = value ? 1 : 0;
        cached = mode;
    }
    return cached;
}
// Selector 43 (aks_ref_key_*) support: enabled by default on iPadOS, opt-in on macOS via aks-refkey=1.
int native_aks_ref_key_enabled(void) {
    static int cached = -2;
    if (cached == -2) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        int mode = 0;
#else
        int mode = 1;
#endif
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-refkey", &value, sizeof(value))) mode = value ? 1 : 0;
        cached = mode;
    }
    return cached;
}
// Software keybag: enabled with aks=1 unless aks-keybag=0 explicitly turns it off; passcode-reset=1 wipes it.
int native_aks_keybag_enabled(void) {
    static int cached = -2;
    if (cached == -2) {
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-keybag", &value, sizeof(value)))
            cached = value ? 1 : 0;
        else
            cached = native_aks_state_enabled() ? 1 : 0;
    }
    return cached;
}
int native_aks_passcode_reset(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0;
        if (PE_parse_boot_argn("passcode-reset", &value, sizeof(value))) mode = value ? 1 : 0;
        cached = mode;
    }
    return cached;
}
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
static IOLock *volatile gKeybagLock = nullptr;
static IOLock *keybag_lock_get(void) {
    IOLock *lk = __atomic_load_n(&gKeybagLock, __ATOMIC_ACQUIRE);
    if (!lk) {
        IOLock *created = IOLockAlloc();
        if (!created) return nullptr;
        IOLock *expected = nullptr;
        if (__atomic_compare_exchange_n(&gKeybagLock, &expected, created, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lk = created;
        } else {
            IOLockFree(created);
            lk = expected;
        }
    }
    return lk;
}
static bool keybag_data_ready(void) {
    return &native_owner_data_device && &native_owner_data_stage && &native_owner_data_status &&
           native_owner_data_stage >= 4 && native_owner_data_status == 0 && native_owner_data_device != NODEV;
}
void native_aks_keybag_lock(void) {
    if (IOLock *lk = keybag_lock_get()) IOLockLock(lk);
}
void native_aks_keybag_unlock(void) {
    if (IOLock *lk = __atomic_load_n(&gKeybagLock, __ATOMIC_ACQUIRE)) IOLockUnlock(lk);
}
// Bind directly to XNU's _copyin symbol to avoid colliding with the copyin() fortify macro in libkern/copyio.h.
extern "C" int tb710fu_xnu_copyin(uint64_t uaddr, void *kaddr, size_t len) __asm__("_copyin") __attribute__((weak_import));
int native_aks_keybag_copyin(uint64_t uaddr, void *dst, size_t len) {
    if (!dst || len == 0) return 0;
    if (!&tb710fu_xnu_copyin) return 14;  // EFAULT
    return tb710fu_xnu_copyin(uaddr, dst, len);
}
uint64_t native_aks_keybag_now_seconds(void) {
    clock_sec_t sec = 0;
    clock_nsec_t nsec = 0;
    clock_get_system_nanotime(&sec, &nsec);
    return static_cast<uint64_t>(sec);
}
void *native_aks_keybag_alloc_scratch(size_t bytes) {
    if (!bytes || bytes > (32u * 1024u * 1024u)) return nullptr;
    return IOMallocData(bytes);
}
void native_aks_keybag_free_scratch(void *ptr, size_t bytes) {
    if (!ptr) return;
    if (bytes) {
        volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
        for (size_t i = 0; i < bytes; ++i) p[i] = 0;
    }
    IOFreeData(ptr, bytes);
}
bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096]) {
    if (!keybag_data_ready() || !slotData || slotIndex > 1u) return false;
    return unixnu::aks_keybag_file::writeSlot(native_owner_data_device, slotIndex, slotData) == 0;
}
static void native_aks_keybag_try_load(void) {
    static volatile uint32_t gKeybagLoaded = 0;
    if (__atomic_load_n(&gKeybagLoaded, __ATOMIC_ACQUIRE) != 0) return;
    if (native_aks_keybag_enabled() <= 0 || !&native_aks_keybag_load_slots || !keybag_data_ready()) return;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gKeybagLoaded, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    constexpr size_t kDual = unixnu::aks_keybag::kDualSlotBytes;
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(kDual));
    if (!buf) {
        __atomic_store_n(&gKeybagLoaded, 0u, __ATOMIC_RELEASE);
        return;
    }
    memset(buf, 0, kDual);
    int err = unixnu::aks_keybag_file::loadDualSlots(native_owner_data_device, buf);
    if (err == 0 || err == ENOENT) {
        (void)native_aks_keybag_load_slots(buf, buf + unixnu::aks_keybag::kSlotSize);
    } else {
        __atomic_store_n(&gKeybagLoaded, 2u, __ATOMIC_RELEASE);
    }
    native_aks_keybag_free_scratch(buf, kDual);
}
#endif
static void aks_publish(void) {
    // Slot 0: counters; slot 1: selector:count tokens ('e' = the last answer was an error). Slots 2-3 belong to the Data store.
    char row[48];
    unsigned used = 0;
    row[0] = 0;
    for (unsigned sel = 0; sel < 96; ++sel) {
        if (!aks_count[sel]) continue;
        char token[16];
        int n = snprintf(token, sizeof token, "%u:%u%s ", sel, aks_count[sel], aks_rc[sel] ? "e" : "");
        if (n <= 0 || used + (unsigned)n > 46) break;
        memcpy(row + used, token, (size_t)n + 1);
        used += (unsigned)n;
    }
    char head[48];
    snprintf(head, sizeof head, "AKS opens=%u calls=%u", native_aks_opens, native_aks_calls);
    for (unsigned i = 0; i < 47; ++i) boot_progress_ext[0][i] = head[i] ? head[i] : ' ';
    boot_progress_ext[0][47] = 0;
    unsigned i = 0;
    for (; i < 47 && row[i]; ++i) boot_progress_ext[1][i] = row[i];
    for (; i < 47; ++i) boot_progress_ext[1][i] = ' ';
    boot_progress_ext[1][47] = 0;
}
// The identity that keys software wrapping. Optional persistent /private/var/.unixnu-aks-identity-v1 safeguard
// (aks-data-identity=1 load read-only, =2 load-or-create on the verified Data device); otherwise /chosen/unique-chip-id.
size_t native_aks_device_id(uint8_t *out, size_t capacity) {
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
    static uint8_t cachedFileId[unixnu::aks_identity::kIdentityBytes];
    static bool cachedFileValid = false;
    unsigned fileMode = 0;
    if (capacity >= unixnu::aks_identity::kIdentityBytes &&
        PE_parse_boot_argn("aks-data-identity", &fileMode, sizeof(fileMode)) && fileMode >= 1u) {
        if (!cachedFileValid && keybag_data_ready()) {
            uint8_t loaded[unixnu::aks_identity::kIdentityBytes] = {};
            if (unixnu::aks_identity::loadOrCreateDataIdentity(native_owner_data_device, loaded, fileMode >= 2u) == 0) {
                memcpy(cachedFileId, loaded, sizeof(cachedFileId));
                cachedFileValid = true;
            }
        }
        if (cachedFileValid) {
            memcpy(out, cachedFileId, sizeof(cachedFileId));
            return sizeof(cachedFileId);
        }
    }
#endif
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    size_t n = 0;
    if (id && id->getLength() >= 8 && id->getLength() <= capacity) {
        const uint8_t *bytes = static_cast<const uint8_t *>(id->getBytesNoCopy());
        bool nonzero = false;
        for (unsigned i = 0; i < id->getLength(); ++i) { out[i] = bytes[i]; nonzero |= bytes[i] != 0; }
        if (nonzero) n = id->getLength();
    }
    if (chosen) chosen->release();
    return n;
}
void native_aks_opened(void) {
    native_aks_opens = native_aks_opens + 1;
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
    // Safe outside KeybagLockGuard: loads /private/var/.unixnu-aks-keybag-v1 once Data is mounted.
    native_aks_keybag_try_load();
#endif
    aks_publish();
}
void native_aks_call(uint32_t selector, int32_t result) {
    native_aks_calls = native_aks_calls + 1;
    if (selector < 96) { aks_count[selector] = aks_count[selector] + 1; aks_rc[selector] = result; }
    aks_publish();
}
void native_aks_call_detail(uint32_t selector, uint32_t scalar_in_count, uint64_t scalar_in0, int32_t result) {
    (void)selector; (void)scalar_in_count; (void)scalar_in0; (void)result;
}
static void native_keyevents_probe(void) {
    unsigned enabled = 0, original = 0;
    if (!PE_parse_boot_argn("offline-key-events", &enabled, sizeof(enabled)) || enabled != 1 ||
        native_keyevents_stage) return;
    native_keyevents_stage = 1;
    PE_parse_boot_argn("offline-keystore", &original, sizeof(original));
    native_keyevents_status = kIOReturnNotPermitted;
    // An explicit plane requires a path without a second plane prefix.
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) { native_keyevents_status = kIOReturnNoDevice; return; }
    OSData *data = chosen ? OSDynamicCast(OSData, chosen->getProperty("ephemeral-storage")) : nullptr;
    uint32_t ephemeral = 0;
    if (data && data->getLength() == sizeof(ephemeral))
        memcpy(&ephemeral, data->getBytesNoCopy(), sizeof(ephemeral));
    OSSafeReleaseNULL(chosen);
    // A persistent Data store (no ephemeral-storage) still has no SEP: aks keeps the owned service for it.
    if ((ephemeral != 1 && !native_aks_state_enabled()) || original) return;
    const OSSymbol *name = OSSymbol::withCString("AppleKeyStore");
    bool absent = name && !OSMetaClass::getMetaClassWithName(name);
    OSSafeReleaseNULL(name);
    if (!absent) return;
    IOService *provider = IOService::getResourceService();
    if (!provider) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    native_keyevents_static_init();
    native_keyevents_status = OSMetaClass::postModLoad(handle);
    if (native_keyevents_status) return;
    native_keyevents_stage = 2;
    IOService *service = native_keyevents_allocate();
    bool initialized = service && service->init();
    bool attached = initialized && service->attach(provider);
    bool started = attached && service->start(provider);
    if (!started) {
        if (attached) service->detach(provider);
        OSSafeReleaseNULL(service);
        native_keyevents_status = kIOReturnError;
        return;
    }
    /* The sandbox names no AppleKeyStore user client class; without this grant every
     * daemon that opens AKS is refused by MACF before the service sees it. That breaks
     * remembered Wi-Fi networks, Bluetooth link keys and App Store/installd keychain use.
     * Same process list as the reference Macos27Services.cpp. */
    service->setProperty("NativeSandboxGrantProcess",
                         "contextstored,ContextStoreAgen,linkd,securityd,trustd,airportd,"
                         "bluetoothd,wifip2pd,audiomxd,pboard,LockScreen,gamecontrollerd,"
                         "appstored,AppStore,App Store,itunesstored,storekitd,storeaccountd,"
                         "storedownloadd,akd,accountsd,amsaccountsd,amsengagementd,commerce,"
                         "nsurlsessiond,identityservicesd,cloudd,fairplayd,fairplayd.A2,"
                         "installd,secd");
    native_keyevents_service = (uintptr_t)service;
    native_keyevents_status = kIOReturnSuccess;
    native_keyevents_stage = 3;
}
volatile uint32_t native_keystore_stage;
volatile int native_keystore_load_status = -1;
volatile uint64_t native_keystore_service;
volatile uint32_t native_keystore_class_size;
__attribute__((noinline)) void native_keystore_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
}
void native_keystore_probe(void) {
    native_keyevents_probe();
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("offline-keystore", &enabled, sizeof(enabled)) || enabled != 1 ||
        native_keystore_stage) return;
    native_keystore_stage = 1;
    native_keystore_load_status = OSKext::loadKextWithIdentifier(
        "com.apple.driver.AppleSEPKeyStore", true, false,
        kOSKextExcludeNone, kOSKextExcludeNone, nullptr);
    native_keystore_stage = 2;
    if (!native_keystore_load_status) {
        OSDictionary *matching = IOService::serviceMatching("AppleKeyStore");
        IOService *service = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
        native_keystore_service = (uintptr_t)service;
        if (service) native_keystore_class_size = service->getMetaClass()->getClassSize();
        OSSafeReleaseNULL(service);
        OSSafeReleaseNULL(matching);
    }
    native_keystore_stage = 3;
    native_keystore_checkpoint();
}
}
