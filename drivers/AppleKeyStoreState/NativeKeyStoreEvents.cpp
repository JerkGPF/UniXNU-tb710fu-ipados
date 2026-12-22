// SPDX-License-Identifier: BSD-2-Clause-Patent
// AppleKeyStore for an ephemeral offline fixture: a notification service (the public IOKit matching class used by
// MKBEventsRegister) and, only when aks=1 is set, a user client that answers the state queries of the unchanged
// libaks/MobileKeyBag truthfully for this environment: no keybag, no passcode, nothing locked. Key wrapping is software,
// keyed from the platform identity, so the keychain works and its items survive a restart. Nothing protects that identity:
// this offers no hardware data protection and must not be taken for secure storage.
//
// Answers (selectors and layouts read from the unchanged target's libaks/MobileKeyBag, see docs/touch-nt36532e.md; the set that is
// enough for the system daemons on iOS 16.7 was established on hardware by github.com/dipa-studio/ios-sweet, whose notes document it):
//   0, 4, 5, 12, 13, 26, 27, 55, 101, 102      succeed, no outputs (open handshake, bag/assertion/notify bookkeeping)
//   8, 32    aks_lock_device(device, now)          on macOS (or native_aks_soft_screen_lock() > 0), latch soft screen-lock
//                                                  state on device/system handles (-3..0, -6) without disturbing key wrapping or state queries;
//                                                  unsupported elsewhere.
//   9        aks_unlock_device(device, pwd, len)   succeeds on iPadOS/unlocked state; while macOS soft screen-lock is latched,
//                                                  empty-passcode calls (MKBUnlockDevice(NULL, NULL)) return kIOReturnNotPermitted
//                                                  so loginwindow presents the Lock Screen login UI on wake, while non-empty
//                                                  passcode calls clear the latch and succeed.
//   14       aks_get_system                        scalar out: system keybag handle 0 (keybagd then needs no systembag.kb)
//   7        aks_get_lock_state(device)            scalar out: bit 2 = unlocked since boot
//   17, 35   aks_get_(extended_)device_state       struct out: DER SET{ SEQUENCE{ UTF8String key, INTEGER value } ... }
//            keys ss sls sb sfa sgs sas sgpe srcd sms bh; ss = 4, sls = lock state (0 unlocked; 3 would be "no passcode").
//            On macOS (or when native_aks_per_user_not_found() > 0), per-user bag handles (< -3, excluding
//            AKSHandle.systemKeychain = -6) return kIOReturnNotFound so LocalAuthentication verifies the login
//            password via PAM/OpenDirectory without breaking dasd/ProactiveSupport system keychain queries (-6).
//   10       aks_wrap_key                          scalars in: bag, class; scalar out: class; struct in: key; struct out: blob
//   11       aks_unwrap_key                        scalars in: bag, class; struct in: blob; struct out: key
//   23       aks_get_bag_uuid                      scalar in: bag; struct out: 16 bytes derived from the identity
//   31       aks_get_configuration                 scalar in: optional bag; struct out: DER SET of configuration entries
//                                                  (etp, epp, [guuid], mua, cf, bd, [uuuid], gp=0, cpg=0; enables
//                                                  MKBDeviceGetGracePeriod so macOS Lock Screen settings loads).
//   40       aks_generation                        scalars in: bag, operation; scalar out: generation 0
//   43       aks_ref_key_*                         gated by aks-refkey / native_aks_ref_key_enabled (default on iPadOS/iOS):
//                                                  canonical DER/ACL engine with authenticated encrypted 'UXRK'/'UXRC' payloads
//   160      aks_enable_cache_flow                 succeeds, no outputs
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
#include <pexpert/pexpert.h>
#include <sys/random.h>
#endif
#include "NativeKeyStoreCrypto.h"
#include "NativeKeyStoreKeybag.h"
#include "NativeKeyStoreKeybagFile.h"
#include "NativeKeyStorePasscodePolicy.h"
/* Ref-key selector 43 is disabled in this build to stay inside the strict prelink native-code budget. */
#if defined(NATIVE_AKS_ENABLE_REFKEY) && NATIVE_AKS_ENABLE_REFKEY
#include "NativeKeyStoreRefKey.h"
#endif

extern "C" void native_keyevents_open_refused(void);
extern "C" bool native_aks_state_enabled(void);
extern "C" uint32_t native_aks_lock_state(void);
extern "C" int native_aks_per_user_not_found(void) __attribute__((weak_import));
extern "C" int native_aks_soft_screen_lock(void) __attribute__((weak_import));
extern "C" __attribute__((weak)) int native_aks_ref_key_enabled(void) { return -1; }
extern "C" __attribute__((weak)) int native_aks_keybag_enabled(void) { return -1; }
extern "C" __attribute__((weak)) int native_aks_passcode_reset(void) { return -1; }
extern "C" __attribute__((weak)) uint64_t native_aks_keybag_now_seconds(void) { return 0; }
extern "C" __attribute__((weak)) bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096]) {
    (void)slotIndex;
    (void)slotData;
    return false;
}
extern "C" __attribute__((weak)) void *native_aks_keybag_alloc_scratch(size_t bytes) {
    (void)bytes;
    return nullptr;
}
extern "C" __attribute__((weak)) void native_aks_keybag_free_scratch(void *ptr, size_t bytes) {
    (void)ptr;
    (void)bytes;
}
extern "C" __attribute__((weak)) void native_aks_keybag_lock(void) {}
extern "C" __attribute__((weak)) void native_aks_keybag_unlock(void) {}
extern "C" __attribute__((weak)) int native_aks_keybag_copyin(uint64_t uaddr, void *dst, size_t len) {
    (void)uaddr;
    (void)dst;
    (void)len;
    return 14;  // EFAULT
}
extern "C" void native_aks_call(uint32_t selector, int32_t result);
extern "C" void native_aks_call_detail(uint32_t selector, uint32_t scalar_in_count, uint64_t scalar_in0, int32_t result) __attribute__((weak_import));
extern "C" void native_aks_opened(void);
extern "C" size_t native_aks_device_id(uint8_t *out, size_t capacity);

namespace {
constexpr uint32_t kSelSaveBag = 3, kSelLoadBag = 6, kSelLockState = 7, kSelLockDevice = 8, kSelUnlockDevice = 9, kSelGetSystem = 14;
constexpr uint32_t kSelDeviceState = 17, kSelGetConfiguration = 31, kSelLockDeviceNow = 32, kSelStashCreate = 34, kSelExtendedDeviceState = 35;
constexpr uint32_t kSelWrapKey = 10, kSelUnwrapKey = 11, kSelChangeSecret = 15, kSelBagUuid = 23, kSelGeneration = 40;
constexpr uint32_t kSelRefKey = 43, kSelVerifyPassword = 42, kSelFvNewAccessToken = 74, kSelFvNewVerifier = 76;
constexpr uint32_t kSelFvGetSize = 78, kSelFvOwnersExist = 84, kSelFvGetBlobState = 85;
constexpr uint32_t kSelChangeSecretEpilogue = 88, kSelSeSupportInRm = 94, kSelSeSupportInRmIsSet = 107;
constexpr uint32_t kSelMementoGetState = 139, kSelGetInternalState = 142, kSelCacheFlow = 160;
constexpr uint64_t kFvOpDeleteVerifier = 11, kFvOpGrantOwnership = 16, kFvOpOwnersExist = 17, kFvOpLockVolumeBag = 25, kFvOpSidpStatus = 26;
constexpr uint32_t kVerifierMagic = 0x56465855u;     // 'UXFV' little-endian
constexpr uint32_t kAccessTokenMagic = 0x54415855u;  // 'UXAT' little-endian
constexpr size_t kVerifierPayloadBytes = 4u + 32u + 32u;  // magic(4) + id(32) + mac(32)
constexpr size_t kMaxPasscodeBytes = 256, kMaxPackedVerifyBytes = 528, kMaxFvDerInBytes = 512;
constexpr size_t kTagBytes = 8, kMaxKeyBytes = 256;
constexpr uint64_t kUnlockedSinceBoot = 4;
constexpr uint32_t kStateFlags = 4;
constexpr uint64_t kSystemHandle = 0;
constexpr int32_t kSystemKeychainHandle = -6;         // AKSHandle.systemKeychain (macOS DeviceHandle=6, queried by dasd/ProactiveSupport)
constexpr IOReturn kAksError = (IOReturn)0xe00002bc;   // what libaks reports itself when the connection is missing
constexpr IOReturn kAksUnsupported = (IOReturn)0xe00002c7;
constexpr IOReturn kAksNotPermitted = (IOReturn)0xe00002e2;
constexpr IOReturn kAksNotFound = (IOReturn)0xe00002f0;
volatile uint32_t gSoftDeviceLocked = 0;
unixnu::aks_keybag::KeybagEngine gKeybag;
using unixnu::aks_crypto::Sha256;

struct KeybagLockGuard {
    KeybagLockGuard() { native_aks_keybag_lock(); }
    ~KeybagLockGuard() { native_aks_keybag_unlock(); }
    KeybagLockGuard(const KeybagLockGuard &) = delete;
    KeybagLockGuard &operator=(const KeybagLockGuard &) = delete;
};

struct KeybagSnapshot {
    bool initialized = false;
    bool corrupted = false;
    bool hasPasscode = false;
    uint8_t salt[unixnu::aks_keybag::kSaltBytes] = {};
    unixnu::aks_keybag::KdfParams kdf;
};

KeybagSnapshot snapshotKeybag() {
    KeybagLockGuard guard;
    KeybagSnapshot s;
    s.initialized = gKeybag.isInitialized();
    s.corrupted = gKeybag.isCorrupted();
    s.hasPasscode = gKeybag.hasPasscode();
    if (s.initialized && s.hasPasscode) {
        memcpy(s.salt, gKeybag.activeSalt(), sizeof s.salt);
        s.kdf = gKeybag.activeKdfParams();
    }
    return s;
}

bool keybagModeEnabled() {
    int mode = native_aks_keybag_enabled();
    if (mode >= 0) return mode > 0;
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
    uint32_t arg = 0;
    if (PE_parse_boot_argn("aks-keybag", &arg, sizeof arg)) return arg != 0;
#endif
    return false;
}

bool passcodeResetRequested() {
    int mode = native_aks_passcode_reset();
    if (mode >= 0) return mode > 0;
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
    uint32_t arg = 0;
    if (PE_parse_boot_argn("passcode-reset", &arg, sizeof arg)) return arg != 0;
#endif
    return false;
}

bool perUserNotFoundEnabled() {
    if (&native_aks_per_user_not_found) {
        int mode = native_aks_per_user_not_found();
        if (mode >= 0) return mode > 0;
    }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    return true;
#else
    return false;
#endif
}
bool softScreenLockEnabled() {
    if (&native_aks_soft_screen_lock) {
        int mode = native_aks_soft_screen_lock();
        if (mode >= 0) return mode > 0;
    }
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    return true;
#else
    return false;
#endif
}
[[maybe_unused]] bool refKeyEnabled() {
    int mode = native_aks_ref_key_enabled();
    if (mode >= 0) return mode > 0;
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
    uint32_t arg = 0;
    if (PE_parse_boot_argn("aks-refkey", &arg, sizeof arg)) return arg != 0;
#endif
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    return false;
#else
    return true;
#endif
}
bool isPerUserBag(uint64_t rawHandle) {
    uint32_t low = static_cast<uint32_t>(rawHandle);
    int32_t bag = 0;
    __builtin_memcpy(&bag, &low, sizeof bag);
    return bag < -3 && bag != kSystemKeychainHandle;
}

// The same identity gives the same key at every boot, or existing keychain items could not be opened again.
bool deviceKey(uint8_t key[32]) {
    static uint8_t cached[32];
    static volatile bool ready;
    if (!ready) {
        uint8_t id[32];
        size_t n = native_aks_device_id(id, sizeof id);
        if (!n) return false;
        static const char domain[] = "UniXNU AppleKeyStore v1";
        Sha256 hash;
        hash.update(domain, sizeof domain - 1);
        hash.update(id, n);
        hash.final(cached);
        ready = true;
    }
    for (unsigned i = 0; i < 32; ++i) key[i] = cached[i];
    return true;
}
void wrapTag(const uint8_t key[32], const uint8_t *plain, size_t n, uint8_t tag[kTagBytes]) {
    uint8_t digest[32];
    const uint8_t label = 'T';
    Sha256 hash;
    hash.update(key, 32); hash.update(&label, 1);
    if (plain && n) hash.update(plain, n);
    hash.final(digest);
    for (size_t i = 0; i < kTagBytes; ++i) tag[i] = digest[i];
}
void wrapStream(const uint8_t key[32], const uint8_t tag[kTagBytes], const uint8_t *in, uint8_t *out, size_t n) {
    const uint8_t label = 'S';
    for (size_t at = 0; at < n; at += 32) {
        uint8_t counter[4] = {(uint8_t)(at >> 5), (uint8_t)(at >> 13), (uint8_t)(at >> 21), (uint8_t)(at >> 29)};
        uint8_t digest[32];
        Sha256 hash;
        hash.update(key, 32); hash.update(&label, 1); hash.update(tag, kTagBytes); hash.update(counter, 4);
        hash.final(digest);
        for (size_t i = 0; i < 32 && at + i < n; ++i) out[at + i] = in[at + i] ^ digest[i];
    }
}
[[maybe_unused]] void sha256Parts(const uint8_t *p0, size_t n0, const uint8_t *p1, size_t n1,
                 const uint8_t *p2, size_t n2, const uint8_t *p3, size_t n3,
                 uint8_t digestOut[32]) {
    Sha256 hash;
    if (p0 && n0) hash.update(p0, n0);
    if (p1 && n1) hash.update(p1, n1);
    if (p2 && n2) hash.update(p2, n2);
    if (p3 && n3) hash.update(p3, n3);
    hash.final(digestOut);
}
bool refKeyRandomBytes(uint8_t *dst, size_t len) {
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST)
    read_random(dst, static_cast<unsigned int>(len));
    return true;
#else
    static volatile uint64_t counter = 1;
    uint8_t key[32];
    if (!deviceKey(key)) return false;
    static const char domain[] = "UXRK-RNG";
    for (size_t off = 0; off < len; off += 32) {
        uint64_t seq = __atomic_fetch_add(&counter, 1u, __ATOMIC_RELAXED);
        uint8_t seqLe[8];
        for (unsigned i = 0; i < 8; ++i) seqLe[i] = static_cast<uint8_t>(seq >> (8 * i));
        uint8_t digest[32];
        Sha256 hash;
        hash.update(key, sizeof key);
        hash.update(domain, sizeof domain - 1);
        hash.update(seqLe, sizeof seqLe);
        hash.final(digest);
        size_t take = (len - off < 32) ? (len - off) : 32;
        memcpy(dst + off, digest, take);
    }
#if defined(NATIVE_AKS_ENABLE_REFKEY) && NATIVE_AKS_ENABLE_REFKEY
    unixnu::aks_refkey::wipeBytes(key, sizeof key);
#else
    unixnu::aks_crypto::wipeMemory(key, sizeof key);
#endif
    return true;
#endif
}

IOReturn writeOutput(IOExternalMethodArguments *args, const uint8_t *data, size_t n) {
    if (args->structureOutputDescriptor) {
        IOMemoryDescriptor *memory = args->structureOutputDescriptor;
        if (n > memory->getLength()) return kIOReturnNoSpace;
        IOReturn prep = memory->prepare();
        if (prep != kIOReturnSuccess) return prep;
        size_t wrote = memory->writeBytes(0, data, n);
        memory->complete();
        if (wrote != n) return kIOReturnVMError;
        args->structureOutputDescriptorSize = (uint32_t)n;
        return kIOReturnSuccess;
    }
    if (!args->structureOutput || n > args->structureOutputSize) return kIOReturnNoSpace;
    for (size_t i = 0; i < n; ++i) ((uint8_t *)args->structureOutput)[i] = data[i];
    args->structureOutputSize = (uint32_t)n;
    return kIOReturnSuccess;
}
bool kbRandomBytes(void *, uint8_t *dst, size_t len) { return refKeyRandomBytes(dst, len); }
bool kbDeviceKey(void *, uint8_t out[32]) { return deviceKey(out); }
uint64_t kbNowSeconds(void *) { return native_aks_keybag_now_seconds(); }
void *kbAllocScratch(void *, size_t bytes) { return native_aks_keybag_alloc_scratch(bytes); }
void kbFreeScratch(void *, void *ptr, size_t bytes) { native_aks_keybag_free_scratch(ptr, bytes); }
bool kbWriteSlot(void *, uint32_t slotIndex, const uint8_t slotData[4096]) {
    return native_aks_keybag_write_slot(slotIndex, slotData);
}
unixnu::aks_keybag::KeybagCallbacks makeKeybagCallbacks() {
    unixnu::aks_keybag::KeybagCallbacks cb;
    cb.ctx = nullptr;
    cb.randomBytes = kbRandomBytes;
    cb.deviceKey = kbDeviceKey;
    cb.nowSeconds = kbNowSeconds;
    cb.allocScratch = kbAllocScratch;
    cb.freeScratch = kbFreeScratch;
    cb.writeSlot = kbWriteSlot;
    return cb;
}

IOReturn wrapKey(IOExternalMethodArguments *args) {
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || !args->scalarOutput || args->scalarOutputCount != 1 || !args->structureInput ||
        !n || n > kMaxKeyBytes) return kIOReturnBadArgument;
    if (keybagModeEnabled()) {
        KeybagLockGuard guard;
        if (gKeybag.isInitialized() && gKeybag.hasPasscode()) {
            uint8_t kbBlob[unixnu::aks_keybag::kWrapMaxBlobBytes];
            size_t outLen = 0;
            uint32_t pclass = static_cast<uint32_t>(args->scalarInput[1]);
            int32_t krc = gKeybag.wrapKey(pclass, static_cast<const uint8_t *>(args->structureInput), n,
                                          kbBlob, sizeof kbBlob, outLen);
            if (krc != unixnu::aks_keybag::kStatusSuccess) {
                unixnu::aks_crypto::wipeMemory(kbBlob, sizeof kbBlob);
                return static_cast<IOReturn>(krc);
            }
            IOReturn rc = writeOutput(args, kbBlob, outLen);
            unixnu::aks_crypto::wipeMemory(kbBlob, sizeof kbBlob);
            if (rc == kIOReturnSuccess) args->scalarOutput[0] = args->scalarInput[1];
            return rc;
        }
    }
    uint8_t key[32], blob[kTagBytes + kMaxKeyBytes];
    if (!deviceKey(key)) return kAksError;
    wrapTag(key, (const uint8_t *)args->structureInput, n, blob);
    wrapStream(key, blob, (const uint8_t *)args->structureInput, blob + kTagBytes, n);
    IOReturn rc = writeOutput(args, blob, kTagBytes + n);
    if (rc == kIOReturnSuccess) args->scalarOutput[0] = args->scalarInput[1];
    return rc;
}
IOReturn unwrapKey(IOExternalMethodArguments *args) {
    size_t n = args->structureInputSize;
    if (args->scalarInputCount != 2 || args->scalarOutputCount != 0 || !args->structureInput) {
        return kIOReturnBadArgument;
    }
    const uint8_t *blob = static_cast<const uint8_t *>(args->structureInput);
    if (unixnu::aks_keybag::KeybagEngine::isKeybagBlob(blob, n)) {
        if (!keybagModeEnabled()) return kAksError;
        uint8_t plain[unixnu::aks_keybag::kWrapMaxPlainBytes];
        size_t outLen = 0;
        int32_t krc = unixnu::aks_keybag::kStatusError;
        {
            KeybagLockGuard guard;
            if (!gKeybag.isInitialized()) return kAksError;
            uint32_t pclass = static_cast<uint32_t>(args->scalarInput[1]);
            krc = gKeybag.unwrapKey(pclass, blob, n, plain, sizeof plain, outLen);
        }
        if (krc != unixnu::aks_keybag::kStatusSuccess) {
            unixnu::aks_crypto::wipeMemory(plain, sizeof plain);
            return static_cast<IOReturn>(krc);
        }
        IOReturn rc = writeOutput(args, plain, outLen);
        unixnu::aks_crypto::wipeMemory(plain, sizeof plain);
        return rc;
    }
    if (n <= kTagBytes || n > kTagBytes + kMaxKeyBytes) return kIOReturnBadArgument;
    uint8_t key[32], plain[kMaxKeyBytes], tag[kTagBytes];
    if (!deviceKey(key)) return kAksError;
    n -= kTagBytes;
    wrapStream(key, blob, blob + kTagBytes, plain, n);
    wrapTag(key, plain, n, tag);
    uint8_t difference = 0;
    for (size_t i = 0; i < kTagBytes; ++i) difference |= (uint8_t)(tag[i] ^ blob[i]);
    return difference ? kAksError : writeOutput(args, plain, n);
}
IOReturn bagUuid(IOExternalMethodArguments *args) {
    uint8_t key[32], digest[32];
    if (!deviceKey(key)) return kAksError;
    const uint8_t label = 'U';
    Sha256 hash;
    hash.update(key, 32); hash.update(&label, 1); hash.final(digest);
    args->scalarOutputCount = 0;
    return writeOutput(args, digest, 16);
}
#if defined(NATIVE_AKS_ENABLE_REFKEY) && NATIVE_AKS_ENABLE_REFKEY
IOReturn refKeyCall(IOExternalMethodArguments *args) {
    if (!refKeyEnabled()) return kAksUnsupported;
    if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0 ||
        !args->structureInput || !args->structureInputSize) {
        return kIOReturnBadArgument;
    }
    const unixnu::aks_refkey::CryptoOps crypto = {
        deviceKey,
        sha256Parts,
        wrapTag,
        wrapStream,
        refKeyRandomBytes,
    };
    uint8_t outRaw[3584];
    unixnu::aks_refkey::DerBuf outBuf{outRaw, sizeof outRaw};
    int32_t bag = static_cast<int32_t>(static_cast<uint32_t>(args->scalarInput[0]));
    int32_t rc = unixnu::aks_refkey::handleRefKeyMethod(
        crypto, bag, static_cast<const uint8_t *>(args->structureInput), args->structureInputSize, outBuf);
    if (rc != unixnu::aks_refkey::kReturnSuccess) {
        unixnu::aks_refkey::wipeBytes(outRaw, sizeof outRaw);
        return static_cast<IOReturn>(rc);
    }
    IOReturn writeRc = kIOReturnSuccess;
    if (outBuf.len > 0) {
        writeRc = writeOutput(args, outBuf.data, outBuf.len);
    } else if (args->structureOutputDescriptor) {
        args->structureOutputDescriptorSize = 0;
    } else {
        args->structureOutputSize = 0;
    }
    unixnu::aks_refkey::wipeBytes(outRaw, sizeof outRaw);
    return writeRc;
}
#else
IOReturn refKeyCall(IOExternalMethodArguments *args) {
    (void)args;
    return kAksUnsupported;
}
#endif

struct DerWriter {
    uint8_t *p; size_t cap, n = 0; bool ok = true;
    void put(uint8_t b) { if (n < cap) p[n++] = b; else ok = false; }
    void len(size_t l) { if (l < 0x80) put((uint8_t)l); else { put(0x81); put((uint8_t)l); } }   // entries stay below 256 bytes
};
// Smallest two's-complement big-endian INTEGER content for a non-negative value.
size_t derIntegerContent(uint64_t v, uint8_t out[9]) {
    uint8_t raw[8];
    for (int i = 0; i < 8; ++i) raw[i] = (uint8_t)(v >> (56 - 8 * i));
    size_t start = 0;
    while (start < 7 && raw[start] == 0) ++start;
    size_t n = 0;
    if (raw[start] & 0x80) out[n++] = 0;
    while (start < 8) out[n++] = raw[start++];
    return n;
}
size_t entrySize(const char *key, uint64_t value) {
    uint8_t c[9]; size_t kl = 0; while (key[kl]) ++kl;
    size_t body = (2 + kl) + (2 + derIntegerContent(value, c));
    return 2 + body;
}
size_t octetEntrySize(const char *key, size_t vl) {
    size_t kl = 0; while (key[kl]) ++kl;
    size_t body = (2 + kl) + (2 + vl);
    return 2 + body;
}
void putIntEntry(DerWriter &w, const char *key, uint64_t value) {
    uint8_t c[9]; size_t kl = 0; while (key[kl]) ++kl;
    size_t il = derIntegerContent(value, c);
    w.put(0x30); w.len((2 + kl) + (2 + il));
    w.put(0x0c); w.put((uint8_t)kl); for (size_t i = 0; i < kl; ++i) w.put((uint8_t)key[i]);
    w.put(0x02); w.put((uint8_t)il); for (size_t i = 0; i < il; ++i) w.put(c[i]);
}
void putOctetEntry(DerWriter &w, const char *key, const uint8_t *val, size_t vl) {
    size_t kl = 0; while (key[kl]) ++kl;
    w.put(0x30); w.len((2 + kl) + (2 + vl));
    w.put(0x0c); w.put((uint8_t)kl); for (size_t i = 0; i < kl; ++i) w.put((uint8_t)key[i]);
    w.put(0x04); w.put((uint8_t)vl); for (size_t i = 0; i < vl; ++i) w.put(val[i]);
}
}  // namespace

// DER SET of SEQUENCE{UTF8String, INTEGER}. Returns the length, or 0 when the buffer is too small.
extern "C" int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1) {
    auto cb = makeKeybagCallbacks();
    KeybagLockGuard guard;
    if (passcodeResetRequested()) return gKeybag.reset(cb);
    return gKeybag.loadFromSlots(slot0, slot1, cb);
}

extern "C" int32_t native_aks_verify_passcode_kernel(const uint8_t *passcode, size_t len) {
    if (!keybagModeEnabled()) return (int32_t)kAksUnsupported;
    KeybagSnapshot snap = snapshotKeybag();
    if (!snap.initialized) return (int32_t)kAksUnsupported;
    if (snap.corrupted) return (int32_t)unixnu::aks_keybag::kStatusNotPermitted;
    if (!snap.hasPasscode) return (int32_t)kAksNotFound;
    auto cb = makeKeybagCallbacks();
    unixnu::aks_keybag::PreparedKey prep;
    // Run slow KDF outside the keybag lock so concurrent wrap/unwrap stays non-blocking.
    if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(cb, passcode, len, snap.salt, snap.kdf, prep)) {
        return (int32_t)kIOReturnBadArgument;
    }
    KeybagLockGuard guard;
    return gKeybag.verifyWithPrepared(prep, cb);
}

extern "C" int32_t native_aks_set_passcode_kernel(const uint8_t *oldPass, size_t oldLen,
                                                  const uint8_t *newPass, size_t newLen,
                                                  uint32_t kdfId) {
    if (!keybagModeEnabled()) return (int32_t)kAksUnsupported;
    KeybagSnapshot snap = snapshotKeybag();
    if (!snap.initialized) return (int32_t)kAksUnsupported;
    if (snap.corrupted) return (int32_t)unixnu::aks_keybag::kStatusNotPermitted;
    auto cb = makeKeybagCallbacks();
    unixnu::aks_keybag::PreparedKey oldPrep;
    const unixnu::aks_keybag::PreparedKey *oldPtr = nullptr;
    if (snap.hasPasscode) {
        if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(cb, oldPass, oldLen, snap.salt, snap.kdf, oldPrep)) {
            return (int32_t)unixnu::aks_keybag::kStatusWrongPasscode;
        }
        oldPtr = &oldPrep;
    }
    uint8_t newSalt[unixnu::aks_keybag::kSaltBytes];
    if (!cb.randomBytes(cb.ctx, newSalt, sizeof newSalt)) return (int32_t)kAksError;
    unixnu::aks_keybag::KdfParams kp;
    kp.id = (kdfId == unixnu::aks_keybag::kKdfArgon2id)
                ? unixnu::aks_keybag::kKdfArgon2id
                : unixnu::aks_keybag::kKdfPbkdf2Sha256;
    unixnu::aks_keybag::PreparedKey newPrep;
    if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(cb, newPass, newLen, newSalt, kp, newPrep)) {
        unixnu::aks_crypto::wipeMemory(newSalt, sizeof newSalt);
        return (int32_t)kIOReturnBadArgument;
    }
    unixnu::aks_crypto::wipeMemory(newSalt, sizeof newSalt);
    KeybagLockGuard guard;
    return gKeybag.commitPasscodeChange(oldPtr, newPrep, cb);
}

extern "C" int32_t native_aks_remove_passcode_kernel(const uint8_t *oldPass, size_t oldLen) {
    if (!keybagModeEnabled()) return (int32_t)kAksUnsupported;
    KeybagSnapshot snap = snapshotKeybag();
    if (!snap.initialized) return (int32_t)kAksUnsupported;
    if (snap.corrupted) return (int32_t)unixnu::aks_keybag::kStatusNotPermitted;
    if (!snap.hasPasscode) return (int32_t)unixnu::aks_keybag::kStatusSuccess;
    auto cb = makeKeybagCallbacks();
    unixnu::aks_keybag::PreparedKey oldPrep;
    if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(cb, oldPass, oldLen, snap.salt, snap.kdf, oldPrep)) {
        return (int32_t)unixnu::aks_keybag::kStatusWrongPasscode;
    }
    KeybagLockGuard guard;
    return gKeybag.removePasscode(oldPrep, cb);
}

extern "C" int32_t native_aks_enroll_ownership_kernel(const uint8_t tag[32]) {
    if (!keybagModeEnabled()) return (int32_t)kAksUnsupported;
    auto cb = makeKeybagCallbacks();
    KeybagLockGuard guard;
    return gKeybag.enrollOwnershipTag(tag, cb);
}

extern "C" void native_aks_query_keybag_state(bool *hasPasscodeOut, bool *lockedOut,
                                              uint32_t *failedOut, uint32_t *blockedSecOut) {
    auto cb = makeKeybagCallbacks();
    KeybagLockGuard guard;
    if (hasPasscodeOut) *hasPasscodeOut = gKeybag.isInitialized() && gKeybag.hasPasscode();
    if (lockedOut) *lockedOut = gKeybag.isInitialized() && gKeybag.isLocked();
    if (failedOut) *failedOut = gKeybag.isInitialized() ? gKeybag.failedAttempts() : 0u;
    if (blockedSecOut) *blockedSecOut = gKeybag.isInitialized() ? gKeybag.blockedRemainingSec(cb) : 0u;
}

extern "C" size_t native_aks_encode_state(uint8_t *out, size_t capacity, uint32_t lockState) {
    uint32_t flags = kStateFlags;
    uint32_t sls = lockState;
    if (keybagModeEnabled()) {
        KeybagLockGuard guard;
        if (gKeybag.isInitialized()) {
            flags = gKeybag.stateFlags();
            sls = gKeybag.lockState();
        }
    }
    struct Entry { const char *key; uint64_t value; };
    const Entry entries[] = {{"ss", flags}, {"sls", sls}, {"sb", 0}, {"sfa", 0}, {"sgs", 0},
                             {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"bh", 0}};
    size_t total = 0;
    for (const Entry &e : entries) total += entrySize(e.key, e.value);
    DerWriter w{out, capacity};
    w.put(0x31); w.len(total);
    for (const Entry &e : entries) putIntEntry(w, e.key, e.value);
    return w.ok ? w.n : 0;
}

// DER SET matching macOS 27.3 _aks_get_internal_state (selector 142) schema.
extern "C" size_t native_aks_encode_internal_state(uint8_t *out, size_t capacity, uint32_t lockState,
                                                   const uint8_t *userUuid16) {
    uint32_t flags = kStateFlags;
    uint32_t sls = lockState;
    uint32_t sfa = 0, sb = 0;
    if (keybagModeEnabled()) {
        auto cb = makeKeybagCallbacks();
        KeybagLockGuard guard;
        if (gKeybag.isInitialized()) {
            flags = gKeybag.stateFlags();
            sls = gKeybag.lockState();
            sfa = gKeybag.failedAttempts();
            sb = gKeybag.blockedRemainingSec(cb);
        }
    }
    struct Entry { const char *key; uint64_t value; };
    const Entry entries[] = {
        {"ss", flags}, {"sls", sls}, {"sb", sb}, {"sfa", sfa}, {"sgs", 0},
        {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"bh", 0},
        {"lt", 0}, {"cxw", 0}, {"sllt", 0}, {"slpu", 0}, {"slpa", 0},
        {"slmu", 0}, {"slma", 0},
    };
    size_t total = 0;
    for (const Entry &e : entries) total += entrySize(e.key, e.value);
    if (userUuid16) total += octetEntrySize("uuuid", 16);
    DerWriter w{out, capacity};
    w.put(0x31); w.len(total);
    for (const Entry &e : entries) putIntEntry(w, e.key, e.value);
    if (userUuid16) putOctetEntry(w, "uuuid", userUuid16, 16);
    return w.ok ? w.n : 0;
}

// DER SET matching macOS 27.3 _aks_fv_get_blob_state (selector 85) schema (13 keys).
extern "C" size_t native_aks_encode_fv_blob_state(uint8_t *out, size_t capacity,
                                                  const uint8_t kid16[16], const uint8_t id16[16]) {
    uint32_t sfa = 0, sb = 0;
    if (keybagModeEnabled()) {
        auto cb = makeKeybagCallbacks();
        KeybagLockGuard guard;
        if (gKeybag.isInitialized()) {
            sfa = gKeybag.failedAttempts();
            sb = gKeybag.blockedRemainingSec(cb);
        }
    }
    struct Entry { const char *key; uint64_t value; };
    const Entry entries[] = {
        {"kt", 0}, {"f", 0}, {"kv", 1}, {"sr", 0},
        {"sfa", sfa}, {"sfao", 0}, {"sb", sb}, {"sbo", 0},
        {"cap", 0}, {"refc", 0}, {"vgsg", 0},
    };
    size_t total = octetEntrySize("kid", 16) + octetEntrySize("id", 16);
    for (const Entry &e : entries) total += entrySize(e.key, e.value);
    DerWriter w{out, capacity};
    w.put(0x31); w.len(total);
    putIntEntry(w, "kt", 0);
    putOctetEntry(w, "kid", kid16, 16);
    putOctetEntry(w, "id", id16, 16);
    for (size_t i = 1; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        putIntEntry(w, entries[i].key, entries[i].value);
    }
    return w.ok ? w.n : 0;
}

// DER SET of SEQUENCE{UTF8String, INTEGER|OCTET STRING} for aks_get_configuration (selector 31).
// Matches macOS AppleKeyStore defaults (gp=0 -> MKBDeviceGetGracePeriod returns { GracePeriod = 0; }).
extern "C" size_t native_aks_encode_config(uint8_t *out, size_t capacity, const uint8_t *groupUuid, const uint8_t *userUuid) {
    size_t total = entrySize("etp", 172800) + entrySize("epp", 604800) +
                   entrySize("mua", 10) + entrySize("cf", 1) + entrySize("bd", 5) +
                   entrySize("gp", 0) + entrySize("cpg", 0);
    if (groupUuid) total += octetEntrySize("guuid", 16);
    if (userUuid) total += octetEntrySize("uuuid", 16);
    DerWriter w{out, capacity};
    w.put(0x31); w.len(total);
    putIntEntry(w, "etp", 172800);
    putIntEntry(w, "epp", 604800);
    if (groupUuid) putOctetEntry(w, "guuid", groupUuid, 16);
    putIntEntry(w, "mua", 10);
    putIntEntry(w, "cf", 1);
    putIntEntry(w, "bd", 5);
    if (userUuid) putOctetEntry(w, "uuuid", userUuid, 16);
    putIntEntry(w, "gp", 0);
    putIntEntry(w, "cpg", 0);
    return w.ok ? w.n : 0;
}

class AppleKeyStoreUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient)
public:
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                            OSObject *, void *) override {
        IOReturn rc = kAksUnsupported;
        if (!args) rc = kAksError;
        else switch (selector) {
        // Handshake right after IOServiceOpen (a failure makes libaks drop the connection and reopen on every call), and the
        // bag/assertion/notification calls that need no answer in an environment without keybags.
        case 0: case 4: case 5: case 12: case 13: case 26: case 27: case 55: case 101: case 102: case kSelCacheFlow:
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        case kSelLockDevice:
        case kSelLockDeviceNow: {
            const bool kbActive = keybagModeEnabled();
            KeybagSnapshot snap = kbActive ? snapshotKeybag() : KeybagSnapshot{};
            const bool useKb = kbActive && snap.initialized && snap.hasPasscode;
            if (!softScreenLockEnabled() && !useKb) break;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (isPerUserBag(args->scalarInput[0])) {
                rc = perUserNotFoundEnabled() ? kAksNotFound : kAksUnsupported;
                break;
            }
            if (useKb) {
                KeybagLockGuard guard;
                rc = static_cast<IOReturn>(gKeybag.lock());
                if (rc == kIOReturnSuccess) __atomic_store_n(&gSoftDeviceLocked, 1u, __ATOMIC_RELEASE);
                break;
            }
            __atomic_store_n(&gSoftDeviceLocked, 1u, __ATOMIC_RELEASE);
            rc = kIOReturnSuccess;
            break;
        }
        case kSelUnlockDevice: {
            args->scalarOutputCount = 0;
            if (keybagModeEnabled()) {
                KeybagSnapshot snap = snapshotKeybag();
                if (snap.initialized && snap.hasPasscode) {
                    const uint8_t *pass = static_cast<const uint8_t *>(args->structureInput);
                    const size_t passLen = args->structureInputSize;
                    if (!pass || passLen == 0u) {
                        KeybagLockGuard guard;
                        rc = gKeybag.isLocked() ? kAksNotPermitted : kIOReturnSuccess;
                        break;
                    }
                    auto cb = makeKeybagCallbacks();
                    unixnu::aks_keybag::PreparedKey prep;
                    if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(
                            cb, pass, passLen, snap.salt, snap.kdf, prep)) {
                        rc = kIOReturnBadArgument;
                        break;
                    }
                    KeybagLockGuard guard;
                    rc = static_cast<IOReturn>(gKeybag.unlockWithPrepared(prep, cb));
                    if (rc == kIOReturnSuccess) __atomic_store_n(&gSoftDeviceLocked, 0u, __ATOMIC_RELEASE);
                    break;
                }
            }
            if (!softScreenLockEnabled()) {
                rc = kIOReturnSuccess;
                break;
            }
            bool hasPasscode = (args->scalarInputCount >= 3 && args->scalarInput &&
                                args->scalarInput[1] != 0 && args->scalarInput[2] != 0) ||
                               (args->structureInput && args->structureInputSize > 0);
            if (__atomic_load_n(&gSoftDeviceLocked, __ATOMIC_ACQUIRE) != 0 && !hasPasscode) {
                rc = kAksNotPermitted;
                break;
            }
            if (hasPasscode) __atomic_store_n(&gSoftDeviceLocked, 0u, __ATOMIC_RELEASE);
            rc = kIOReturnSuccess;
            break;
        }
        case kSelGetSystem:
            if (args->scalarOutputCount < 1 || !args->scalarOutput) { rc = kIOReturnBadArgument; break; }
            args->scalarOutput[0] = kSystemHandle;
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        case kSelLockState:
            rc = (args->scalarInputCount == 1 && args->scalarOutputCount == 1 && args->scalarOutput)
                     ? kIOReturnSuccess : kIOReturnBadArgument;
            if (rc == kIOReturnSuccess) {
                uint64_t outFlags = kUnlockedSinceBoot;
                if (keybagModeEnabled()) {
                    KeybagLockGuard guard;
                    if (gKeybag.isInitialized()) outFlags = static_cast<uint64_t>(gKeybag.stateFlags());
                }
                args->scalarOutput[0] = outFlags;
            }
            break;
        case kSelDeviceState:
        case kSelExtendedDeviceState: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0 ||
                (args->scalarInputCount == 1 && !args->scalarInput)) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (args->scalarInputCount == 1 && isPerUserBag(args->scalarInput[0]) && perUserNotFoundEnabled()) {
                rc = kAksNotFound;
                break;
            }
            uint8_t der[160];
            size_t n = native_aks_encode_state(der, sizeof der, native_aks_lock_state());
            if (!n) { rc = kIOReturnNoSpace; break; }
            rc = writeOutput(args, der, n);
            break;
        }
        case kSelWrapKey: rc = wrapKey(args); break;
        case kSelUnwrapKey: rc = unwrapKey(args); break;
        case kSelBagUuid: rc = bagUuid(args); break;
        case kSelGetConfiguration: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0 ||
                (args->scalarInputCount == 1 && !args->scalarInput)) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (args->scalarInputCount == 1 && isPerUserBag(args->scalarInput[0]) && perUserNotFoundEnabled()) {
                rc = kAksNotFound;
                break;
            }
            uint8_t key[32], guuid[32], uuuid[32];
            const uint8_t *gp = nullptr, *up = nullptr;
            if (deviceKey(key)) {
                const uint8_t gl = 'G', ul = 'U';
                Sha256 hg, hu;
                hg.update(key, 32); hg.update(&gl, 1); hg.final(guuid);
                hu.update(key, 32); hu.update(&ul, 1); hu.final(uuuid);
                gp = guuid;
                up = uuuid;
            }
            uint8_t der[192];
            size_t n = native_aks_encode_config(der, sizeof der, gp, up);
            if (!n) { rc = kIOReturnNoSpace; break; }
            rc = writeOutput(args, der, n);
            break;
        }
        case kSelGeneration:
            if (args->scalarInputCount != 2 || !args->scalarOutput || args->scalarOutputCount != 1) { rc = kIOReturnBadArgument; break; }
            args->scalarOutput[0] = 0;
            rc = kIOReturnSuccess;
            break;
        case kSelChangeSecret: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 12 || !args->scalarInput ||
                args->scalarOutputCount < 1 || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (isPerUserBag(args->scalarInput[0])) {
                rc = perUserNotFoundEnabled() ? kAksNotFound : kAksUnsupported;
                break;
            }
            // Reject KEK-based secret changes (unsupported without hardware SEP).
            if (args->scalarInput[8] != 0) {
                rc = kAksUnsupported;
                break;
            }
            const int64_t oldLenSigned = static_cast<int64_t>(args->scalarInput[4]);
            const int64_t newLenSigned = static_cast<int64_t>(args->scalarInput[6]);
            if (oldLenSigned < 0 || oldLenSigned > static_cast<int64_t>(kMaxPasscodeBytes) ||
                newLenSigned < 0 || newLenSigned > static_cast<int64_t>(kMaxPasscodeBytes)) {
                rc = kIOReturnBadArgument;
                break;
            }
            const size_t oldLen = static_cast<size_t>(oldLenSigned);
            const size_t newLen = static_cast<size_t>(newLenSigned);
            uint8_t oldBuf[kMaxPasscodeBytes];
            uint8_t newBuf[kMaxPasscodeBytes];
            memset(oldBuf, 0, sizeof oldBuf);
            memset(newBuf, 0, sizeof newBuf);
            bool copyOk = true;
            if (oldLen > 0) {
                if (args->scalarInput[3] == 0 ||
                    native_aks_keybag_copyin(args->scalarInput[3], oldBuf, oldLen) != 0) {
                    copyOk = false;
                }
            }
            if (copyOk && newLen > 0) {
                if (args->scalarInput[5] == 0 ||
                    native_aks_keybag_copyin(args->scalarInput[5], newBuf, newLen) != 0) {
                    copyOk = false;
                }
            }
            if (!copyOk) {
                unixnu::aks_crypto::wipeMemory(oldBuf, sizeof oldBuf);
                unixnu::aks_crypto::wipeMemory(newBuf, sizeof newBuf);
                args->scalarOutputCount = 0;
                rc = kIOReturnBadArgument;
                break;
            }
            if (newLen == 0) {
                rc = static_cast<IOReturn>(native_aks_remove_passcode_kernel(oldBuf, oldLen));
            } else {
                rc = static_cast<IOReturn>(native_aks_set_passcode_kernel(
                    oldBuf, oldLen, newBuf, newLen, unixnu::aks_keybag::kKdfArgon2id));
            }
            unixnu::aks_crypto::wipeMemory(oldBuf, sizeof oldBuf);
            unixnu::aks_crypto::wipeMemory(newBuf, sizeof newBuf);
            if (rc == kIOReturnSuccess) {
                args->scalarOutput[0] = 0;
                args->scalarOutputCount = 1;
            } else {
                args->scalarOutputCount = 0;
            }
            break;
        }
        case kSelVerifyPassword: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 5 || !args->scalarInput) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (isPerUserBag(args->scalarInput[0]) && perUserNotFoundEnabled()) {
                rc = kAksNotFound;
                break;
            }
            KeybagSnapshot snap = snapshotKeybag();
            if (!snap.initialized) break;
            if (snap.corrupted) {
                rc = kAksNotPermitted;
                break;
            }
            if (!snap.hasPasscode) {
                rc = kAksNotFound;
                break;
            }
            const uint64_t packedAddr = args->scalarInput[2];
            const uint64_t packedLen = args->scalarInput[3];
            if (packedAddr == 0 || packedLen < 4u || packedLen > kMaxPackedVerifyBytes) {
                rc = kIOReturnBadArgument;
                break;
            }
            uint8_t packed[kMaxPackedVerifyBytes];
            memset(packed, 0, sizeof packed);
            if (native_aks_keybag_copyin(packedAddr, packed, static_cast<size_t>(packedLen)) != 0) {
                unixnu::aks_crypto::wipeMemory(packed, sizeof packed);
                rc = kIOReturnBadArgument;
                break;
            }
            // Item 0 format: little-endian u32 length followed by payload bytes padded to 4 bytes.
            const uint32_t passLen = static_cast<uint32_t>(packed[0]) |
                                     (static_cast<uint32_t>(packed[1]) << 8) |
                                     (static_cast<uint32_t>(packed[2]) << 16) |
                                     (static_cast<uint32_t>(packed[3]) << 24);
            if (passLen == 0u || passLen > kMaxPasscodeBytes ||
                static_cast<uint64_t>(4u) + passLen > packedLen) {
                unixnu::aks_crypto::wipeMemory(packed, sizeof packed);
                rc = kIOReturnBadArgument;
                break;
            }
            auto cb = makeKeybagCallbacks();
            unixnu::aks_keybag::PreparedKey prep;
            const bool derived = unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(
                cb, packed + 4, passLen, snap.salt, snap.kdf, prep);
            unixnu::aks_crypto::wipeMemory(packed, sizeof packed);
            if (!derived) {
                rc = kIOReturnBadArgument;
                break;
            }
            KeybagLockGuard guard;
            rc = static_cast<IOReturn>(gKeybag.verifyWithPrepared(prep, cb));
            break;
        }
        case kSelSaveBag: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (isPerUserBag(args->scalarInput[0])) {
                rc = perUserNotFoundEnabled() ? kAksNotFound : kAksUnsupported;
                break;
            }
            // Heap-allocate the 4 KiB slot buffer to avoid deep kernel stack frames.
            constexpr size_t kSz = unixnu::aks_keybag::kSlotSize;
            uint8_t *slotBuf = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(kSz));
            if (!slotBuf) { rc = kIOReturnNoMemory; break; }
            bool exported = false;
            {
                KeybagLockGuard guard;
                exported = gKeybag.exportActiveSlot(slotBuf);
            }
            rc = exported ? writeOutput(args, slotBuf, kSz) : kAksNotPermitted;
            native_aks_keybag_free_scratch(slotBuf, kSz);
            break;
        }
        case kSelLoadBag: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 0 || args->scalarOutputCount < 1 || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            const auto *blob = static_cast<const uint8_t *>(args->structureInput);
            if (!blob || !unixnu::aks_keybag::KeybagEngine::validateSlotBlob(blob, args->structureInputSize)) {
                args->scalarOutputCount = 0;
                rc = kAksNotPermitted;
                break;
            }
            args->scalarOutput[0] = kSystemHandle;
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelStashCreate: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 2 || !args->scalarInput ||
                args->scalarOutputCount < 1 || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (isPerUserBag(args->scalarInput[0])) {
                args->scalarOutputCount = 0;
                rc = perUserNotFoundEnabled() ? kAksNotFound : kAksUnsupported;
                break;
            }
            KeybagLockGuard guard;
            if (!gKeybag.isInitialized() || gKeybag.isCorrupted()) {
                args->scalarOutputCount = 0;
                rc = kAksNotPermitted;
                break;
            }
            args->scalarOutput[0] = gKeybag.isLocked() ? 0u : 1u;
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelRefKey: rc = refKeyCall(args); break;
        case kSelFvNewAccessToken: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 2 || !args->scalarInput || args->scalarOutputCount != 0) {
                rc = kIOReturnBadArgument;
                break;
            }
            {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) break;
                if (gKeybag.isCorrupted()) { rc = kAksNotPermitted; break; }
            }
            uint8_t devKey[32];
            if (!deviceKey(devKey)) { rc = kAksError; break; }
            uint8_t payload[kVerifierPayloadBytes];
            unixnu::aks_crypto::storeLe32(payload, kAccessTokenMagic);
            if (!refKeyRandomBytes(payload + 4, 32)) {
                unixnu::aks_crypto::wipeMemory(devKey, sizeof devKey);
                rc = kAksError;
                break;
            }
            unixnu::aks_crypto::hmacSha256(devKey, sizeof devKey, payload, 36, payload + 36);
            unixnu::aks_crypto::wipeMemory(devKey, sizeof devKey);
            uint8_t der[2 + 2 + kVerifierPayloadBytes + 2 + 6];
            der[0] = 0x30;
            der[1] = static_cast<uint8_t>(2 + kVerifierPayloadBytes + 2 + 6);
            der[2] = 0x04;
            der[3] = static_cast<uint8_t>(kVerifierPayloadBytes);
            memcpy(der + 4, payload, kVerifierPayloadBytes);
            // Optional secondary octet string + 4-byte uint32 tail when caller requests metadata.
            const size_t tail = 4 + kVerifierPayloadBytes;
            der[tail] = 0x04;
            der[tail + 1] = 0x00;
            der[tail + 2] = 0x04;
            der[tail + 3] = 0x04;
            der[tail + 4] = 0x00;
            der[tail + 5] = 0x00;
            der[tail + 6] = 0x00;
            der[tail + 7] = 0x00;
            unixnu::aks_crypto::wipeMemory(payload, sizeof payload);
            rc = writeOutput(args, der, sizeof der);
            unixnu::aks_crypto::wipeMemory(der, sizeof der);
            break;
        }
        case kSelFvNewVerifier: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 3 || !args->scalarInput || args->scalarOutputCount != 0) {
                rc = kIOReturnBadArgument;
                break;
            }
            {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) break;
                if (gKeybag.isCorrupted()) { rc = kAksNotPermitted; break; }
            }
            uint8_t devKey[32];
            if (!deviceKey(devKey)) { rc = kAksError; break; }
            uint8_t payload[kVerifierPayloadBytes];
            unixnu::aks_crypto::storeLe32(payload, kVerifierMagic);
            if (!refKeyRandomBytes(payload + 4, 32)) {
                unixnu::aks_crypto::wipeMemory(devKey, sizeof devKey);
                rc = kAksError;
                break;
            }
            unixnu::aks_crypto::hmacSha256(devKey, sizeof devKey, payload, 36, payload + 36);
            unixnu::aks_crypto::wipeMemory(devKey, sizeof devKey);
            uint8_t der[2 + 2 + kVerifierPayloadBytes];
            der[0] = 0x30;
            der[1] = static_cast<uint8_t>(2 + kVerifierPayloadBytes);
            der[2] = 0x04;
            der[3] = static_cast<uint8_t>(kVerifierPayloadBytes);
            memcpy(der + 4, payload, kVerifierPayloadBytes);
            unixnu::aks_crypto::wipeMemory(payload, sizeof payload);
            rc = writeOutput(args, der, sizeof der);
            unixnu::aks_crypto::wipeMemory(der, sizeof der);
            break;
        }
        case kSelFvGetSize: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 1 || !args->scalarInput ||
                args->scalarOutputCount < 1 || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            args->scalarOutput[0] = static_cast<uint64_t>(kVerifierPayloadBytes);
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelFvOwnersExist: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 4 || !args->scalarInput || args->scalarOutputCount != 0) {
                rc = kIOReturnBadArgument;
                break;
            }
            const uint64_t subOp = args->scalarInput[0];
            if (subOp == kFvOpOwnersExist) {
                bool hasOwner = false;
                {
                    KeybagLockGuard guard;
                    if (!gKeybag.isInitialized()) break;
                    hasOwner = gKeybag.hasOwnership();
                }
                uint8_t der[5] = {0x30, 0x03, 0x04, 0x01, static_cast<uint8_t>(hasOwner ? 1u : 0u)};
                if ((args->structureOutput && args->structureOutputSize >= sizeof der) || args->structureOutputDescriptor) {
                    rc = writeOutput(args, der, sizeof der);
                    if (rc != kIOReturnSuccess) break;
                }
                rc = hasOwner ? kIOReturnSuccess : kAksNotFound;
                break;
            }
            if (subOp == kFvOpDeleteVerifier) {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) break;
                rc = gKeybag.isCorrupted() ? kAksNotPermitted : kIOReturnSuccess;
                break;
            }
            if (subOp == kFvOpGrantOwnership) {
                const uint64_t inAddr = args->scalarInput[2];
                const uint64_t inLen = args->scalarInput[3];
                if (inLen > kMaxFvDerInBytes) { rc = kIOReturnBadArgument; break; }
                uint8_t derIn[kMaxFvDerInBytes];
                memset(derIn, 0, sizeof derIn);
                if (inLen > 0) {
                    if (inAddr == 0 || native_aks_keybag_copyin(inAddr, derIn, static_cast<size_t>(inLen)) != 0) {
                        rc = kIOReturnBadArgument;
                        break;
                    }
                }
                uint8_t ownerTag[32];
                unixnu::aks_crypto::sha256(derIn, static_cast<size_t>(inLen), ownerTag);
                unixnu::aks_crypto::wipeMemory(derIn, sizeof derIn);
                auto cb = makeKeybagCallbacks();
                {
                    KeybagLockGuard guard;
                    rc = static_cast<IOReturn>(gKeybag.enrollOwnershipTag(ownerTag, cb));
                }
                unixnu::aks_crypto::wipeMemory(ownerTag, sizeof ownerTag);
                uint8_t der[5] = {0x30, 0x03, 0x04, 0x01, 0x01};
                if (rc == kIOReturnSuccess &&
                    ((args->structureOutput && args->structureOutputSize >= sizeof der) || args->structureOutputDescriptor)) {
                    rc = writeOutput(args, der, sizeof der);
                }
                break;
            }
            if (subOp == kFvOpLockVolumeBag) {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) break;
                if (gKeybag.hasPasscode()) {
                    rc = static_cast<IOReturn>(gKeybag.lock());
                } else {
                    rc = kIOReturnSuccess;
                }
                break;
            }
            if (subOp == kFvOpSidpStatus) {
                uint8_t der[9] = {0x30, 0x07, 0x04, 0x05, 0x30, 0x03, 0x04, 0x01, 0x00};
                if ((args->structureOutput && args->structureOutputSize >= sizeof der) || args->structureOutputDescriptor) {
                    rc = writeOutput(args, der, sizeof der);
                    if (rc != kIOReturnSuccess) break;
                }
                rc = kIOReturnSuccess;
                break;
            }
            break;
        }
        case kSelFvGetBlobState: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount != 0 || args->scalarOutputCount != 0 ||
                !args->structureInput || args->structureInputSize == 0) {
                rc = kIOReturnBadArgument;
                break;
            }
            {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) break;
                if (gKeybag.isCorrupted()) { rc = kAksNotPermitted; break; }
            }
            uint8_t key[32], kid[32], id[32];
            memset(kid, 0, sizeof kid);
            memset(id, 0, sizeof id);
            if (deviceKey(key)) {
                const uint8_t kl = 'K', il = 'I';
                Sha256 hk, hi;
                hk.update(key, 32); hk.update(&kl, 1); hk.final(kid);
                hi.update(key, 32); hi.update(&il, 1);
                hi.update(static_cast<const uint8_t *>(args->structureInput), args->structureInputSize);
                hi.final(id);
                unixnu::aks_crypto::wipeMemory(key, sizeof key);
            }
            uint8_t der[256];
            size_t n = native_aks_encode_fv_blob_state(der, sizeof der, kid, id);
            if (!n) { rc = kIOReturnNoSpace; break; }
            rc = writeOutput(args, der, n);
            break;
        }
        case kSelChangeSecretEpilogue:
            if (!keybagModeEnabled()) break;
            args->scalarOutputCount = 0;
            {
                KeybagLockGuard guard;
                rc = (gKeybag.isInitialized() && !gKeybag.isCorrupted()) ? kIOReturnSuccess : kAksNotPermitted;
            }
            break;
        case kSelSeSupportInRm:
            if (!keybagModeEnabled()) break;
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        case kSelSeSupportInRmIsSet:
            if (!keybagModeEnabled()) break;
            if (!args->scalarOutput || args->scalarOutputCount < 1) { rc = kIOReturnBadArgument; break; }
            args->scalarOutput[0] = 0;
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        case kSelMementoGetState:
        case kSelGetInternalState: {
            if (!keybagModeEnabled()) break;
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0 ||
                (args->scalarInputCount == 1 && !args->scalarInput)) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (args->scalarInputCount == 1 && isPerUserBag(args->scalarInput[0]) && perUserNotFoundEnabled()) {
                rc = kAksNotFound;
                break;
            }
            uint8_t key[32], uuuid[32];
            const uint8_t *up = nullptr;
            if (deviceKey(key)) {
                const uint8_t ul = 'U';
                Sha256 hu;
                hu.update(key, 32); hu.update(&ul, 1); hu.final(uuuid);
                up = uuuid;
                unixnu::aks_crypto::wipeMemory(key, sizeof key);
            }
            uint8_t der[384];
            size_t n = native_aks_encode_internal_state(der, sizeof der, native_aks_lock_state(), up);
            if (!n) { rc = kIOReturnNoSpace; break; }
            rc = writeOutput(args, der, n);
            break;
        }
        default: break;
        }
        uint32_t reportedInCount = (args && args->scalarInput) ? args->scalarInputCount : 0;
        uint64_t reportedIn0 = reportedInCount ? args->scalarInput[0] : 0;
        native_aks_call(selector, (int32_t)rc);
        if (&native_aks_call_detail) native_aks_call_detail(selector, reportedInCount, reportedIn0, (int32_t)rc);
        return rc;
    }
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient)

class AppleKeyStore final : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
    IOReturn open(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) {
        if (out) *out = nullptr;
        if (!native_aks_state_enabled() || !out) { native_keyevents_open_refused(); return kIOReturnNotReady; }
        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;
        if (!client) return kIOReturnNoMemory;
        if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
            client->release(); return kIOReturnError;
        }
        if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnError; }
        native_aks_opened();
        *out = client;
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setName("Native keystore state service");
        if (!setProperty("NativeKeyStoreEvents", true) ||
            !setProperty("KeyOperationsAvailable", true)) {
            IOService::stop(provider);
            return false;
        }
        registerService();
        return true;
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override {
        return open(t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override {
        return open(t, s, type, nullptr, out);
    }
};
OSDefineMetaClassAndStructors(AppleKeyStore, IOService)
extern "C" IOService *native_keyevents_allocate(void) { return new AppleKeyStore; }
