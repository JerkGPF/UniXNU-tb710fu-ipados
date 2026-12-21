/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CoreAudio AudioServerPlugIn for Lenovo TB710FU built-in speakers.
 * Bridges coreaudiod (48 kHz stereo float32) to the kernel's Tb710fuAudioDevice
 * IOUserClient (package/Tb710fuAudio/Tb710fuAudioAbi.h). */
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <TargetConditionals.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "Tb710fuAudioAbi.h"

enum {
    kObjPlugIn = kAudioObjectPlugInObject,
    kObjDevice = 2,
    kObjOutStream = 3,
    kObjVolume = 4,
    kObjMute = 5,
    kObjInStream = 6,
    kObjInVolume = 7,
    kObjInDataSource = 8,
};

#define kInDataSourceID 0x696d6963u /* 'imic' - Internal Microphone */
#define kSelectorAccs 0x61636373u /* 'accs' private iOS device property */
#define kSelectorAuto 0x6175746fu /* 'auto' private iOS device property */
/* CoreAudio device-level volume properties. iPadOS's system volume path
 * (mediaserverd / Control Center) reads and writes these on the device object,
 * while the Settings slider also goes through the kObjVolume control; both must
 * map to the same gain and notify each other. */
#define kSelDeviceVolumeScalar        0x766f6c6du /* 'volm' */
#define kSelDeviceVolumeDecibels      0x766f6c64u /* 'vold' */
#define kSelDeviceVolumeRangeDecibels 0x76646223u /* 'vdb#' */
#define kSelDeviceVolumeScalarToDb    0x76326462u /* 'v2db' */
#define kSelDeviceVolumeDbToScalar    0x64623276u /* 'db2v' */
#define kSelDeviceMute                0x6d757465u /* 'mute' */

#define kPlugInBundleID "org.unixnu.tb710fu.audio"
#define kDeviceUID      "Tb710fuSpeakersUID"
#define kModelUID       "Tb710fuSpeakersModel"
#define kSampleRate     48000.0
#define kChannels       2u
#define kChunkFrames    (TB710FU_AUDIO_CHUNK_BYTES / (kChannels * sizeof(int16_t))) /* 480 frames = 10 ms */
#define kRingFrames     (kChunkFrames * TB710FU_AUDIO_CHUNKS)                      /* 1920 frames */
#define kSafetyFrames   (kChunkFrames * 2u)                                        /* 960 frames */

static AudioServerPlugInHostRef gHost = NULL;
static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint gRefs = 1;
static io_connect_t gConnect = 0;
static Tb710fuAudioSharedHeader *gShared = NULL;
static uint8_t *gChunksBase = NULL;
static UInt32 gIoUsers = 0;
/* There is no output state to migrate from older, volatile-only versions. */
static Float32 gVolumeScalar = 1.0f;
static Float32 gInVolumeScalar = 0.85f;
static UInt32 gMuted = 0;
static Float64 gHostTicksPerFrame = 0.0;
static uint64_t gAnchorHost = 0;
static uint64_t gZeroSeed = 1;
static uint32_t gStagingChunk = 0;
static uint32_t gStagingFrames = 0;
static UInt32 gCapChunk = 0;
static UInt32 gCapFrames = 0;
static int gCapActive = 0;

/* Real-time microphone DSP state (48 kHz stereo):
 *   1. 2nd-order Butterworth HPF @ 100 Hz (removes residual DC, rumble, breath pops)
 *   2. 1st-order LPF @ 7.5 kHz (removes high-frequency ADC/preamp hiss above voice band)
 *   3. Adaptive noise-floor tracker + linked-stereo soft expander (-22 dB quiet floor)
 *   4. Voice makeup gain + smooth tanh soft limiter (prevents clipping) */
typedef struct {
    float hpf_x1[2], hpf_x2[2], hpf_y1[2], hpf_y2[2];
    float lpf_y[2];
    float env_fast;
    float noise_floor;
    float gate_gain;
} Tb710fuMicDsp;

static Tb710fuMicDsp gMicDsp;

static void micDspReset(void)
{
    memset(&gMicDsp, 0, sizeof gMicDsp);
    gMicDsp.noise_floor = 0.012f;
    gMicDsp.gate_gain = 0.08f;
}

static inline void micDspProcessFrame(Float32 *lOut, Float32 *rOut, Float32 inL, Float32 inR, Float32 gain)
{
    /* 100 Hz 2nd-order Butterworth HPF @ 48 kHz */
    static const float b0 =  0.99078709f;
    static const float b1 = -1.98157418f;
    static const float b2 =  0.99078709f;
    static const float a1 = -1.98148930f;
    static const float a2 =  0.98165906f;
    /* 7.5 kHz 1st-order LPF @ 48 kHz */
    static const float lpAlpha = 0.6253f;

    float x[2] = {inL, inR};
    float y[2];
    for (int ch = 0; ch < 2; ++ch) {
        float hp = b0 * x[ch] + b1 * gMicDsp.hpf_x1[ch] + b2 * gMicDsp.hpf_x2[ch]
                 - a1 * gMicDsp.hpf_y1[ch] - a2 * gMicDsp.hpf_y2[ch];
        gMicDsp.hpf_x2[ch] = gMicDsp.hpf_x1[ch];
        gMicDsp.hpf_x1[ch] = x[ch];
        gMicDsp.hpf_y2[ch] = gMicDsp.hpf_y1[ch];
        gMicDsp.hpf_y1[ch] = hp;

        gMicDsp.lpf_y[ch] += lpAlpha * (hp - gMicDsp.lpf_y[ch]);
        y[ch] = gMicDsp.lpf_y[ch];
    }

    float level = fabsf(y[0]) > fabsf(y[1]) ? fabsf(y[0]) : fabsf(y[1]);
    if (level > gMicDsp.env_fast)
        gMicDsp.env_fast += 0.007f * (level - gMicDsp.env_fast);   /* ~3 ms attack */
    else
        gMicDsp.env_fast += 0.00026f * (level - gMicDsp.env_fast); /* ~80 ms release */

    if (gMicDsp.env_fast < gMicDsp.noise_floor)
        gMicDsp.noise_floor += 0.0005f * (gMicDsp.env_fast - gMicDsp.noise_floor);
    else if (gMicDsp.env_fast < gMicDsp.noise_floor * 2.2f)
        gMicDsp.noise_floor += 0.00001f * (gMicDsp.env_fast - gMicDsp.noise_floor);

    if (gMicDsp.noise_floor < 0.001f) gMicDsp.noise_floor = 0.001f;
    else if (gMicDsp.noise_floor > 0.04f) gMicDsp.noise_floor = 0.04f;

    float snr = gMicDsp.env_fast / (gMicDsp.noise_floor + 1e-6f);
    float target;
    if (snr >= 2.25f) {
        target = 1.0f;
    } else if (snr <= 1.25f) {
        target = 0.08f; /* -22 dB smooth noise floor */
    } else {
        float t = snr - 1.25f;
        target = 0.08f + 0.92f * t * t * (3.0f - 2.0f * t);
    }

    if (target > gMicDsp.gate_gain)
        gMicDsp.gate_gain += 0.010f * (target - gMicDsp.gate_gain);    /* ~2 ms open */
    else
        gMicDsp.gate_gain += 0.000115f * (target - gMicDsp.gate_gain); /* ~180 ms close */

    float g = gMicDsp.gate_gain * gain;
    float oL = y[0] * g;
    float oR = y[1] * g;
    *lOut = 0.95f * tanhf(oL * (1.0f / 0.95f));
    *rOut = 0.95f * tanhf(oR * (1.0f / 0.95f));
}

/* What CoreAudio asked this bundle, written where the kernel can read it back. Tb710fuAudioSharedHeader
 * has seven reserved words the service never touches, so a property query the plugin cannot answer
 * reaches tb710fu_audio_report() instead of ending as a silent "no sound". user89: the words now
 * record the last SetPropertyData request (selector/object+pid/value and per-object volume set
 * counts) so CDC audio shows whether Control Center reaches the HAL at all. */
enum {
    kTraceLastSetSelector = 0,
    kTraceLastSetInfo = 1,       /* (obj << 24) | (pid & 0xffffff) */
    kTraceLastSetValue = 2,      /* raw 32-bit input value (float bits for volume) */
    kTraceDeviceVolumeSets = 3,
    kTraceControlVolumeSets = 4,
    kTraceRefused = 5,
    kTraceLastRefusedSelector = 6,
};
#define kTraceWords 7u
_Static_assert(kTraceLastRefusedSelector < 7u, "the shared header has seven reserved words");

static void traceSet(AudioObjectID obj, UInt32 selector, UInt32 size, const void *data, pid_t pid)
{
    if (!gShared) return;
    gShared->reserved[kTraceLastSetSelector] = selector;
    gShared->reserved[kTraceLastSetInfo] = ((UInt32)obj & 0xffu) << 24 | ((UInt32)pid & 0xffffffu);
    gShared->reserved[kTraceLastSetValue] = (size >= sizeof(UInt32) && data) ? *(const UInt32 *)data : size;
    if (obj == kObjDevice && (selector == kSelDeviceVolumeScalar || selector == kSelDeviceVolumeDecibels))
        __atomic_fetch_add(&gShared->reserved[kTraceDeviceVolumeSets], 1, __ATOMIC_RELAXED);
    else if (obj == kObjVolume && (selector == kAudioLevelControlPropertyScalarValue ||
                                   selector == kAudioLevelControlPropertyDecibelValue))
        __atomic_fetch_add(&gShared->reserved[kTraceControlVolumeSets], 1, __ATOMIC_RELAXED);
}

/* A refused property is the one fact user space cannot see; record which selector it was. */
static void traceRefused(uint32_t selector)
{
    if (!gShared) return;
    __atomic_fetch_add(&gShared->reserved[kTraceRefused], 1, __ATOMIC_RELAXED);
    gShared->reserved[kTraceLastRefusedSelector] = selector;
}

static void initTimebase(void)
{
    if (gHostTicksPerFrame > 0.0) return;
    mach_timebase_info_data_t tb = {1, 1};
    mach_timebase_info(&tb);
    /* ticks_per_sec = 1e9 * denom / numer; ticks_per_frame = ticks_per_sec / kSampleRate */
    gHostTicksPerFrame = (1000000000.0 * (Float64)tb.denom) / ((Float64)tb.numer * kSampleRate);
}

static int connectService(void)
{
    if (gShared) return 0;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(TB710FU_AUDIO_PROVIDER_CLASS));
    if (!service) return -1;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &gConnect);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS) return -1;
    mach_vm_address_t addr = 0;
    mach_vm_size_t size = 0;
    kr = IOConnectMapMemory64(gConnect, 0, mach_task_self(), &addr, &size, kIOMapAnywhere);
    const uint64_t need = TB710FU_AUDIO_SHARED_HEADER + 2u * TB710FU_AUDIO_SHARED_BYTES;
    if (kr != kIOReturnSuccess || size < need) {
        if (kr == kIOReturnSuccess) IOConnectUnmapMemory64(gConnect, 0, mach_task_self(), addr);
        IOServiceClose(gConnect);
        gConnect = 0;
        return -1;
    }
    Tb710fuAudioSharedHeader *hdr = (Tb710fuAudioSharedHeader *)(uintptr_t)addr;
    if (hdr->magic != TB710FU_AUDIO_ABI_MAGIC || hdr->version != TB710FU_AUDIO_ABI_VERSION ||
        hdr->bytes < need || hdr->bytes > size || hdr->chunk_bytes != TB710FU_AUDIO_CHUNK_BYTES ||
        hdr->chunks != TB710FU_AUDIO_CHUNKS) {
        IOConnectUnmapMemory64(gConnect, 0, mach_task_self(), addr);
        IOServiceClose(gConnect);
        gConnect = 0;
        return -1;
    }
    gShared = hdr;
    gChunksBase = (uint8_t *)hdr + TB710FU_AUDIO_SHARED_HEADER;
    return 0;
}

static int callScalar1(uint32_t selector, uint64_t arg)
{
    if (!gConnect) return 0;
    uint64_t in[1] = {arg};
    return IOConnectCallScalarMethod(gConnect, selector, in, 1, NULL, NULL) == kIOReturnSuccess;
}

/* iPadOS's system volume has 16 coarse steps. The system may write either the
 * scalar or the decibel selector, and the old -96 dB range made a linear UI
 * mapping silent below the halfway point (step 8 = -48 dB). Use one consistent
 * linear-in-dB law over a -30..0 dB range for both selectors: step 8 (scalar
 * 0.5 or dB -15) gives -15 dB, step 1 gives about -28 dB, and 100% is 0 dB.
 * If a writer still uses the old wide range, clamp its sub -30 dB values to the
 * lowest audible step instead of muting the whole lower half. */
#define TB710FU_VOLUME_MIN_DB (-30.0f)
#define TB710FU_VOLUME_FLOOR_SCALAR (1.0f / 16.0f)

static Float32 scalarToDb(Float32 s)
{
    if (!isfinite(s) || s <= 0.0f) return -96.0f;
    if (s >= 1.0f) return 0.0f;
    return TB710FU_VOLUME_MIN_DB * (1.0f - s);
}

static Float32 dbToScalar(Float32 db)
{
    if (!isfinite(db) || db <= -96.0f) return 0.0f;
    if (db >= 0.0f) return 1.0f;
    if (db < TB710FU_VOLUME_MIN_DB) return TB710FU_VOLUME_FLOOR_SCALAR;
    return 1.0f + db / (-TB710FU_VOLUME_MIN_DB);
}

/* CoreAudio owns persistent storage. Reject incomplete pairs rather than combining a
 * saved volume with a guessed mute flag. Access the host only outside gLock. */
static void loadOutputState(AudioServerPlugInHostRef host, Float32 *volume, UInt32 *mute)
{
    (void)host;
    /* iOS audiomxd's AudioServerPlugInHost ABI differs from the macOS host table;
     * calling CopyFromStorage here faulted the audio server before it could open
     * our kernel user client. Start unmuted at a comfortable level instead. */
    *volume = 1.0f;
    *mute = 0;
}

static OSStatus saveOutputState(void)
{
    /* Do not touch the iOS AudioServerPlugInHost storage callbacks: keep the
     * current volume/mute in-process and let the kernel amp hold the gain. */
    (void)gHost;
    return kAudioHardwareNoError;
}

/* Called with gLock held. Never lift mute until the kernel has accepted the gain. */
static int applyOutputStateLocked(void)
{
    int32_t db = (int32_t)lrintf(scalarToDb(gVolumeScalar));
    if ((!gMuted || callScalar1(kTb710fuAudioSetMute, 1)) &&
        callScalar1(kTb710fuAudioSetVolume, (uint64_t)(int64_t)db) &&
        (gMuted || callScalar1(kTb710fuAudioSetMute, 0)))
        return 1;
    /* A stream may already be playing. If the mute control itself failed,
     * request maximum digital attenuation through the independent gain path. */
    if (!callScalar1(kTb710fuAudioSetMute, 1))
        (void)callScalar1(kTb710fuAudioSetVolume, (uint64_t)(int64_t)-96);
    return 0;
}

/* ---- COM / AudioServerPlugInDriverInterface ---- */

static HRESULT STDMETHODCALLTYPE QueryInterface(void *driver, REFIID uuid, LPVOID *out)
{
    if (!out) return E_POINTER;
    CFUUIDRef req = CFUUIDCreateFromUUIDBytes(NULL, uuid);
    Boolean match = CFEqual(req, IUnknownUUID) || CFEqual(req, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(req);
    if (!match) { *out = NULL; return E_NOINTERFACE; }
    atomic_fetch_add(&gRefs, 1);
    *out = driver;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE AddRef(void *driver) { (void)driver; return atomic_fetch_add(&gRefs, 1) + 1; }
static ULONG STDMETHODCALLTYPE Release(void *driver) { (void)driver; return atomic_fetch_sub(&gRefs, 1) - 1; }

static OSStatus Initialize(AudioServerPlugInDriverRef driver, AudioServerPlugInHostRef host)
{
    (void)driver;
    Float32 volume;
    UInt32 mute;
    loadOutputState(host, &volume, &mute);
    pthread_mutex_lock(&gLock);
    gHost = host;
    gVolumeScalar = volume;
    gMuted = mute;
    initTimebase();
    /* The device may still be starting. StartIO retries before enabling playback. */
    if (connectService() == 0) (void)applyOutputStateLocked();
    pthread_mutex_unlock(&gLock);
    return kAudioHardwareNoError;
}

static OSStatus CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *c, AudioObjectID *out)
{ (void)d; (void)desc; (void)c; (void)out; return kAudioHardwareUnsupportedOperationError; }
static OSStatus DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID id)
{ (void)d; (void)id; return kAudioHardwareUnsupportedOperationError; }
static OSStatus AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID id, const AudioServerPlugInClientInfo *c)
{ (void)d; (void)id; (void)c; return kAudioHardwareNoError; }
static OSStatus RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID id, const AudioServerPlugInClientInfo *c)
{ (void)d; (void)id; (void)c; return kAudioHardwareNoError; }
static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID id, UInt64 a, void *info)
{ (void)d; (void)id; (void)a; (void)info; return kAudioHardwareNoError; }
static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID id, UInt64 a, void *info)
{ (void)d; (void)id; (void)a; (void)info; return kAudioHardwareNoError; }

static AudioStreamBasicDescription makeStreamFormat(void)
{
    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof f);
    f.mSampleRate = kSampleRate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = kChannels * sizeof(Float32);
    f.mFramesPerPacket = 1;
    f.mBytesPerFrame = kChannels * sizeof(Float32);
    f.mChannelsPerFrame = kChannels;
    f.mBitsPerChannel = 32;
    return f;
}

static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *addr)
{
    (void)d; (void)pid;
    if (!addr) return false;
    /* i525: the audio server's device manager reads these introspection lists for every new
     * device and drops a device whose answer is an unknown-property error (sheng HAL answers
     * them empty). Our device was refusing 'taps' 92 times in one session. */
    if ((addr->mSelector == kAudioObjectPropertyCustomPropertyInfoList ||
         ((addr->mSelector == kAudioPlugInPropertyBoxList || addr->mSelector == kAudioPlugInPropertyClockDeviceList) && obj == kObjPlugIn) ||
         (addr->mSelector == 'taps' && (obj == kObjOutStream || obj == kObjInStream)))) {
        return true;
    }
    switch (obj) {
    case kObjPlugIn:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
        case kAudioPlugInPropertyResourceBundle:
            return true;
        default: traceRefused(addr->mSelector); return false;
        }
    case kObjDevice:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyRelatedDevices:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertyStreams:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyPreferredChannelsForStereo:
        case kAudioDevicePropertyPreferredChannelLayout:
        case kAudioObjectPropertyModelName:
        case kAudioObjectPropertySerialNumber:
        case kAudioObjectPropertyFirmwareVersion:
        case kAudioObjectPropertyIdentify:
        case kAudioObjectPropertyElementName:
        case kAudioDevicePropertyConfigurationApplication:
        case kSelectorAccs:
        case kSelectorAuto:
        case kSelDeviceVolumeScalar:
        case kSelDeviceVolumeDecibels:
        case kSelDeviceVolumeRangeDecibels:
        case kSelDeviceVolumeScalarToDb:
        case kSelDeviceVolumeDbToScalar:
        case kSelDeviceMute:
            return true;
        default: traceRefused(addr->mSelector); return false;
        }
    case kObjOutStream:
    case kObjInStream:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyName:
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            return true;
        default: traceRefused(addr->mSelector); return false;
        }
    case kObjVolume:
    case kObjInVolume:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyName:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
        case kAudioLevelControlPropertyDecibelRange:
        case kAudioLevelControlPropertyConvertScalarToDecibels:
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            return true;
        default: traceRefused(addr->mSelector); return false;
        }
    case kObjMute:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyName:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioBooleanControlPropertyValue:
            return true;
        default: traceRefused(addr->mSelector); return false;
        }
    case kObjInDataSource:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyName:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioSelectorControlPropertyCurrentItem:
        case kAudioSelectorControlPropertyAvailableItems:
        case kAudioSelectorControlPropertyItemName:
        case kAudioSelectorControlPropertyItemKind:
            return true;
        default: traceRefused(addr->mSelector); return false;
        }
    default:
        return false;
    }
}

/* The settable set matches Apple's NullAudio: CoreAudio probes whether it may write the nominal
 * rate and the stream formats before it trusts the device. Reporting them as read-only here made
 * every one of those probes a refusal. */
static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid,
                                   const AudioObjectPropertyAddress *addr, Boolean *out)
{
    (void)d; (void)pid;
    if (!addr || !out) return kAudioHardwareIllegalOperationError;
    *out = false;
    if ((obj == kObjVolume || obj == kObjInVolume) &&
        (addr->mSelector == kAudioLevelControlPropertyScalarValue ||
         addr->mSelector == kAudioLevelControlPropertyDecibelValue)) {
        *out = true;
    } else if (obj == kObjMute && addr->mSelector == kAudioBooleanControlPropertyValue) {
        *out = true;
    } else if (obj == kObjDevice &&
               (addr->mSelector == kSelDeviceVolumeScalar || addr->mSelector == kSelDeviceVolumeDecibels ||
                addr->mSelector == kSelDeviceMute)) {
        *out = true;
    } else if (obj == kObjInDataSource && addr->mSelector == kAudioSelectorControlPropertyCurrentItem) {
        *out = true;
    } else if (obj == kObjDevice && addr->mSelector == kAudioDevicePropertyNominalSampleRate) {
        *out = true;
    } else if ((obj == kObjOutStream || obj == kObjInStream) &&
               (addr->mSelector == kAudioStreamPropertyVirtualFormat ||
                addr->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        *out = true;
    }
    return kAudioHardwareNoError;
}

/* The size table is shared by the size query and the data query: the data path uses it to refuse a
 * caller buffer that is too small instead of writing past the end. */
static OSStatus propertySizeFor(AudioObjectID obj, const AudioObjectPropertyAddress *addr, UInt32 *outSize)
{
    if (!addr || !outSize) return kAudioHardwareIllegalOperationError;
    /* i525: empty introspection lists (custom property info, plug-in boxes/clock devices,
     * stream 'taps') — answer size 0 instead of unknown-property error. */
    if (addr->mSelector == kAudioObjectPropertyCustomPropertyInfoList ||
        ((addr->mSelector == kAudioPlugInPropertyBoxList || addr->mSelector == kAudioPlugInPropertyClockDeviceList) && obj == kObjPlugIn) ||
        (addr->mSelector == 'taps' && (obj == kObjOutStream || obj == kObjInStream))) {
        *outSize = 0;
        return kAudioHardwareNoError;
    }
    switch (obj) {
    case kObjPlugIn:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioPlugInPropertyTranslateUIDToDevice: *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer:
        case kAudioPlugInPropertyResourceBundle: *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        default: traceRefused(addr->mSelector); return kAudioHardwareUnknownPropertyError;
        }
    case kObjDevice:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioObjectPropertyIdentify:
        case kSelectorAccs:
        case kSelectorAuto: *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioObjectPropertyModelName:
        case kAudioObjectPropertySerialNumber:
        case kAudioObjectPropertyFirmwareVersion:
        case kAudioObjectPropertyElementName:
        case kAudioDevicePropertyConfigurationApplication: *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioDevicePropertyRelatedDevices: *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
            *outSize = (addr->mScope == kAudioObjectPropertyScopeInput) ? 3 * sizeof(AudioObjectID)
                     : (addr->mScope == kAudioObjectPropertyScopeOutput ? 3 * sizeof(AudioObjectID) : 6 * sizeof(AudioObjectID));
            return kAudioHardwareNoError;
        case kAudioObjectPropertyControlList:
            *outSize = (addr->mScope == kAudioObjectPropertyScopeInput) ? 2 * sizeof(AudioObjectID)
                     : (addr->mScope == kAudioObjectPropertyScopeOutput ? 2 * sizeof(AudioObjectID) : 4 * sizeof(AudioObjectID));
            return kAudioHardwareNoError;
        case kAudioDevicePropertyStreams:
            *outSize = (addr->mScope == kAudioObjectPropertyScopeGlobal) ? 2 * sizeof(AudioObjectID) : sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyNominalSampleRate: *outSize = sizeof(Float64); return kAudioHardwareNoError;
        case kAudioDevicePropertyAvailableNominalSampleRates: *outSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        case kAudioDevicePropertyPreferredChannelsForStereo: *outSize = 2 * sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyPreferredChannelLayout:
            *outSize = offsetof(AudioChannelLayout, mChannelDescriptions) + kChannels * sizeof(AudioChannelDescription);
            return kAudioHardwareNoError;
        case kSelDeviceVolumeScalar:
        case kSelDeviceVolumeDecibels:
        case kSelDeviceVolumeScalarToDb:
        case kSelDeviceVolumeDbToScalar: *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kSelDeviceVolumeRangeDecibels: *outSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        case kSelDeviceMute: *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        default: traceRefused(addr->mSelector); return kAudioHardwareUnknownPropertyError;
        }
    case kObjOutStream:
    case kObjInStream:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency: *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: *outSize = sizeof(AudioStreamBasicDescription); return kAudioHardwareNoError;
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: *outSize = sizeof(AudioStreamRangedDescription); return kAudioHardwareNoError;
        default: traceRefused(addr->mSelector); return kAudioHardwareUnknownPropertyError;
        }
    case kObjVolume:
    case kObjInVolume:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement: *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
        case kAudioLevelControlPropertyConvertScalarToDecibels:
        case kAudioLevelControlPropertyConvertDecibelsToScalar: *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kAudioLevelControlPropertyDecibelRange: *outSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        default: traceRefused(addr->mSelector); return kAudioHardwareUnknownPropertyError;
        }
    case kObjMute:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioBooleanControlPropertyValue: *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        default: traceRefused(addr->mSelector); return kAudioHardwareUnknownPropertyError;
        }
    case kObjInDataSource:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioSelectorControlPropertyCurrentItem:
        case kAudioSelectorControlPropertyAvailableItems:
        case kAudioSelectorControlPropertyItemKind: *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioObjectPropertyName:
        case kAudioSelectorControlPropertyItemName: *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        default: traceRefused(addr->mSelector); return kAudioHardwareUnknownPropertyError;
        }
    default:
        return kAudioHardwareBadObjectError;
    }
}

static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid,
                                    const AudioObjectPropertyAddress *addr, UInt32 qSize, const void *qData, UInt32 *outSize)
{
    (void)d; (void)pid; (void)qSize; (void)qData;
    return propertySizeFor(obj, addr, outSize);
}

static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid,
                                const AudioObjectPropertyAddress *addr, UInt32 qSize, const void *qData,
                                UInt32 inSize, UInt32 *outSize, void *outData)
{
    (void)d; (void)pid;
    if (!addr || !outSize || !outData) return kAudioHardwareIllegalOperationError;
    {
        UInt32 need = 0;
        OSStatus sized = propertySizeFor(obj, addr, &need); /* also records a refused selector */
        if (sized != kAudioHardwareNoError) return sized;
        if (inSize < need) return kAudioHardwareBadPropertySizeError;
    }
    /* i525: empty introspection lists answer size 0 (see propertySizeFor). */
    if (addr->mSelector == kAudioObjectPropertyCustomPropertyInfoList ||
        ((addr->mSelector == kAudioPlugInPropertyBoxList || addr->mSelector == kAudioPlugInPropertyClockDeviceList) && obj == kObjPlugIn) ||
        (addr->mSelector == 'taps' && (obj == kObjOutStream || obj == kObjInStream))) {
        *outSize = 0;
        return kAudioHardwareNoError;
    }
    switch (obj) {
    case kObjPlugIn:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: *(AudioClassID *)outData = kAudioObjectClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyClass: *(AudioClassID *)outData = kAudioPlugInClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner: *(AudioObjectID *)outData = kAudioObjectUnknown; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer: *(CFStringRef *)outData = CFSTR("Lenovo / UniXNU"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioPlugInPropertyResourceBundle: *(CFStringRef *)outData = CFSTR(""); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
            *(AudioObjectID *)outData = kObjDevice; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioPlugInPropertyTranslateUIDToDevice:
            if (qSize == sizeof(CFStringRef) && qData && CFEqual(*(const CFStringRef *)qData, CFSTR(kDeviceUID)))
                *(AudioObjectID *)outData = kObjDevice;
            else
                *(AudioObjectID *)outData = kAudioObjectUnknown;
            *outSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kObjDevice:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: *(AudioClassID *)outData = kAudioObjectClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyClass: *(AudioClassID *)outData = kAudioDeviceClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner: *(AudioObjectID *)outData = kObjPlugIn; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *(CFStringRef *)outData = CFSTR("TB710FU Speakers"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer: *(CFStringRef *)outData = CFSTR("Lenovo / UniXNU"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceUID: *(CFStringRef *)outData = CFSTR(kDeviceUID); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioDevicePropertyModelUID: *(CFStringRef *)outData = CFSTR(kModelUID); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyModelName: *(CFStringRef *)outData = CFSTR("TB710FU Speakers"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertySerialNumber: *(CFStringRef *)outData = CFSTR("0001"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyFirmwareVersion: *(CFStringRef *)outData = CFSTR("1.0"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyIdentify: *(UInt32 *)outData = 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioObjectPropertyElementName: *(CFStringRef *)outData = CFSTR(""); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioDevicePropertyConfigurationApplication: *(CFStringRef *)outData = CFSTR("com.apple.Preferences"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kSelectorAccs: *(UInt32 *)outData = 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kSelectorAuto: *(UInt32 *)outData = 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyTransportType: *(UInt32 *)outData = kAudioDeviceTransportTypeThunderbolt; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyRelatedDevices: *(AudioObjectID *)outData = kObjDevice; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioDevicePropertyClockDomain: *(UInt32 *)outData = 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceIsAlive: *(UInt32 *)outData = 1; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceIsRunning:
            pthread_mutex_lock(&gLock);
            *(UInt32 *)outData = gIoUsers ? 1 : 0;
            pthread_mutex_unlock(&gLock);
            *outSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            *(UInt32 *)outData = 1;
            *outSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            *(UInt32 *)outData = (addr->mScope == kAudioObjectPropertyScopeInput) ? 0 : 1;
            *outSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyLatency: *(UInt32 *)outData = kChunkFrames; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertySafetyOffset: *(UInt32 *)outData = kSafetyFrames; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyIsHidden: *(UInt32 *)outData = 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyZeroTimeStampPeriod: *(UInt32 *)outData = kRingFrames; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
            if (addr->mScope == kAudioObjectPropertyScopeInput) {
                if (inSize < 3 * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                ((AudioObjectID *)outData)[0] = kObjInStream;
                ((AudioObjectID *)outData)[1] = kObjInVolume;
                ((AudioObjectID *)outData)[2] = kObjInDataSource;
                *outSize = 3 * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            if (addr->mScope == kAudioObjectPropertyScopeGlobal) {
                if (inSize < 6 * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                ((AudioObjectID *)outData)[0] = kObjOutStream;
                ((AudioObjectID *)outData)[1] = kObjInStream;
                ((AudioObjectID *)outData)[2] = kObjVolume;
                ((AudioObjectID *)outData)[3] = kObjMute;
                ((AudioObjectID *)outData)[4] = kObjInVolume;
                ((AudioObjectID *)outData)[5] = kObjInDataSource;
                *outSize = 6 * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            if (inSize < 3 * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            ((AudioObjectID *)outData)[0] = kObjOutStream;
            ((AudioObjectID *)outData)[1] = kObjVolume;
            ((AudioObjectID *)outData)[2] = kObjMute;
            *outSize = 3 * sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyControlList:
            if (addr->mScope == kAudioObjectPropertyScopeInput) {
                if (inSize < 2 * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                ((AudioObjectID *)outData)[0] = kObjInVolume;
                ((AudioObjectID *)outData)[1] = kObjInDataSource;
                *outSize = 2 * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            if (addr->mScope == kAudioObjectPropertyScopeGlobal) {
                if (inSize < 4 * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                ((AudioObjectID *)outData)[0] = kObjVolume;
                ((AudioObjectID *)outData)[1] = kObjMute;
                ((AudioObjectID *)outData)[2] = kObjInVolume;
                ((AudioObjectID *)outData)[3] = kObjInDataSource;
                *outSize = 4 * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            if (inSize < 2 * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            ((AudioObjectID *)outData)[0] = kObjVolume;
            ((AudioObjectID *)outData)[1] = kObjMute;
            *outSize = 2 * sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyStreams:
            if (addr->mScope == kAudioObjectPropertyScopeInput) {
                *(AudioObjectID *)outData = kObjInStream; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            }
            if (addr->mScope == kAudioObjectPropertyScopeGlobal) {
                if (inSize < 2 * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                ((AudioObjectID *)outData)[0] = kObjOutStream;
                ((AudioObjectID *)outData)[1] = kObjInStream;
                *outSize = 2 * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            *(AudioObjectID *)outData = kObjOutStream; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioDevicePropertyNominalSampleRate: *(Float64 *)outData = kSampleRate; *outSize = sizeof(Float64); return kAudioHardwareNoError;
        case kAudioDevicePropertyAvailableNominalSampleRates: {
            AudioValueRange r = {kSampleRate, kSampleRate};
            *(AudioValueRange *)outData = r; *outSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        }
        case kAudioDevicePropertyPreferredChannelsForStereo:
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = 2; *outSize = 2 * sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyPreferredChannelLayout: {
            UInt32 need = offsetof(AudioChannelLayout, mChannelDescriptions) + kChannels * sizeof(AudioChannelDescription);
            if (inSize < need) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = (AudioChannelLayout *)outData;
            memset(l, 0, need);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = kChannels;
            l->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Left;
            l->mChannelDescriptions[1].mChannelLabel = kAudioChannelLabel_Right;
            *outSize = need;
            return kAudioHardwareNoError;
        }
        case kSelDeviceVolumeScalar:
            pthread_mutex_lock(&gLock); *(Float32 *)outData = gVolumeScalar; pthread_mutex_unlock(&gLock);
            *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kSelDeviceVolumeDecibels:
            pthread_mutex_lock(&gLock); *(Float32 *)outData = scalarToDb(gVolumeScalar); pthread_mutex_unlock(&gLock);
            *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kSelDeviceVolumeRangeDecibels: {
            AudioValueRange r = {TB710FU_VOLUME_MIN_DB, 0.0};
            *(AudioValueRange *)outData = r; *outSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        }
        case kSelDeviceVolumeScalarToDb:
            *(Float32 *)outData = scalarToDb(*(Float32 *)outData); *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kSelDeviceVolumeDbToScalar:
            *(Float32 *)outData = dbToScalar(*(Float32 *)outData); *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kSelDeviceMute:
            pthread_mutex_lock(&gLock); *(UInt32 *)outData = gMuted; pthread_mutex_unlock(&gLock);
            *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kObjOutStream:
    case kObjInStream:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: *(AudioClassID *)outData = kAudioObjectClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyClass: *(AudioClassID *)outData = kAudioStreamClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner: *(AudioObjectID *)outData = kObjDevice; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *(CFStringRef *)outData = (obj == kObjInStream) ? CFSTR("TB710FU Microphone Input") : CFSTR("TB710FU Speakers Output"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        case kAudioStreamPropertyIsActive: *(UInt32 *)outData = 1; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioStreamPropertyDirection: *(UInt32 *)outData = (obj == kObjInStream) ? 1 : 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioStreamPropertyTerminalType: *(UInt32 *)outData = (obj == kObjInStream) ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeSpeaker; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioStreamPropertyStartingChannel: *(UInt32 *)outData = 1; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioStreamPropertyLatency: *(UInt32 *)outData = 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            *(AudioStreamBasicDescription *)outData = makeStreamFormat();
            *outSize = sizeof(AudioStreamBasicDescription);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription rd;
            rd.mFormat = makeStreamFormat();
            rd.mSampleRateRange.mMinimum = kSampleRate;
            rd.mSampleRateRange.mMaximum = kSampleRate;
            *(AudioStreamRangedDescription *)outData = rd;
            *outSize = sizeof(AudioStreamRangedDescription);
            return kAudioHardwareNoError;
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kObjVolume:
    case kObjInVolume:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: *(AudioClassID *)outData = kAudioLevelControlClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyClass: *(AudioClassID *)outData = kAudioVolumeControlClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner: *(AudioObjectID *)outData = kObjDevice; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *(CFStringRef *)outData = (obj == kObjInVolume) ? CFSTR("TB710FU Microphone Input Volume") : CFSTR("TB710FU Speakers Volume"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        case kAudioControlPropertyScope: *(AudioObjectPropertyScope *)outData = (obj == kObjInVolume) ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioControlPropertyElement: *(AudioObjectPropertyElement *)outData = kAudioObjectPropertyElementMain; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioLevelControlPropertyScalarValue:
            pthread_mutex_lock(&gLock); *(Float32 *)outData = (obj == kObjInVolume) ? gInVolumeScalar : gVolumeScalar; pthread_mutex_unlock(&gLock);
            *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kAudioLevelControlPropertyDecibelValue:
            pthread_mutex_lock(&gLock); *(Float32 *)outData = scalarToDb((obj == kObjInVolume) ? gInVolumeScalar : gVolumeScalar); pthread_mutex_unlock(&gLock);
            *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kAudioLevelControlPropertyDecibelRange: {
            AudioValueRange r = {TB710FU_VOLUME_MIN_DB, 0.0};
            *(AudioValueRange *)outData = r; *outSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        }
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            *(Float32 *)outData = scalarToDb(*(Float32 *)outData); *outSize = sizeof(Float32); return kAudioHardwareNoError;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            *(Float32 *)outData = dbToScalar(*(Float32 *)outData); *outSize = sizeof(Float32); return kAudioHardwareNoError;
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kObjMute:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: *(AudioClassID *)outData = kAudioBooleanControlClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyClass: *(AudioClassID *)outData = kAudioMuteControlClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner: *(AudioObjectID *)outData = kObjDevice; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *(CFStringRef *)outData = CFSTR("TB710FU Speakers Mute"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        case kAudioControlPropertyScope: *(AudioObjectPropertyScope *)outData = kAudioObjectPropertyScopeOutput; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioControlPropertyElement: *(AudioObjectPropertyElement *)outData = kAudioObjectPropertyElementMain; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioBooleanControlPropertyValue:
            pthread_mutex_lock(&gLock); *(UInt32 *)outData = gMuted; pthread_mutex_unlock(&gLock);
            *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kObjInDataSource:
        switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: *(AudioClassID *)outData = kAudioSelectorControlClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyClass: *(AudioClassID *)outData = kAudioDataSourceControlClassID; *outSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner: *(AudioObjectID *)outData = kObjDevice; *outSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyName: *(CFStringRef *)outData = CFSTR("TB710FU Internal Microphone"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: *outSize = 0; return kAudioHardwareNoError;
        case kAudioControlPropertyScope: *(AudioObjectPropertyScope *)outData = kAudioObjectPropertyScopeInput; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioControlPropertyElement: *(AudioObjectPropertyElement *)outData = kAudioObjectPropertyElementMain; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioSelectorControlPropertyCurrentItem:
        case kAudioSelectorControlPropertyAvailableItems:
            *(UInt32 *)outData = kInDataSourceID; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioSelectorControlPropertyItemName:
            if (qSize == sizeof(UInt32) && qData && *(const UInt32 *)qData != kInDataSourceID)
                return kAudioHardwareIllegalOperationError;
            *(CFStringRef *)outData = CFSTR("Internal Microphone"); *outSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioSelectorControlPropertyItemKind:
            *(UInt32 *)outData = 0; *outSize = sizeof(UInt32); return kAudioHardwareNoError;
        default: return kAudioHardwareUnknownPropertyError;
        }
    default:
        return kAudioHardwareBadObjectError;
    }
}

static OSStatus SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid,
                                const AudioObjectPropertyAddress *addr, UInt32 qSize, const void *qData,
                                UInt32 inSize, const void *inData)
{
    (void)d; (void)qSize; (void)qData;
    if (!addr || !inData) return kAudioHardwareIllegalOperationError;
    traceSet(obj, addr->mSelector, inSize, inData, pid);
    /* IsPropertySettable advertises the nominal rate and the stream formats as writable, so the
     * setter has to honour them. Only the one format this graph is built for is accepted; anything
     * else is refused rather than silently ignored. */
    if (obj == kObjDevice && addr->mSelector == kAudioDevicePropertyNominalSampleRate) {
        if (inSize < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
        const Float64 rate = *(const Float64 *)inData;
        if (rate != kSampleRate) { traceRefused(addr->mSelector); return kAudioHardwareIllegalOperationError; }
        return kAudioHardwareNoError;
    }
    if ((obj == kObjOutStream || obj == kObjInStream) &&
        (addr->mSelector == kAudioStreamPropertyVirtualFormat ||
         addr->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        if (inSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
        const AudioStreamBasicDescription want = makeStreamFormat();
        if (memcmp(inData, &want, sizeof want) != 0) { traceRefused(addr->mSelector); return kAudioHardwareIllegalOperationError; }
        return kAudioHardwareNoError;
    }
    if ((obj == kObjVolume || obj == kObjInVolume || obj == kObjDevice) && inSize == sizeof(Float32)) {
        const int inVolume = (obj == kObjInVolume);
        const int scalar = (addr->mSelector == kAudioLevelControlPropertyScalarValue ||
                            addr->mSelector == kSelDeviceVolumeScalar);
        const int decibel = (addr->mSelector == kAudioLevelControlPropertyDecibelValue ||
                             addr->mSelector == kSelDeviceVolumeDecibels);
        if (!scalar && !decibel) return kAudioHardwareUnknownPropertyError;
        Float32 val = *(const Float32 *)inData;
        if (!isfinite(val)) return kAudioHardwareIllegalOperationError;
        pthread_mutex_lock(&gLock);
        Float32 *slot = inVolume ? &gInVolumeScalar : &gVolumeScalar;
        *slot = decibel ? dbToScalar(val)
                        : (val < 0.0f ? 0.0f : (val > 1.0f ? 1.0f : val));
        if (inVolume) {
            pthread_mutex_unlock(&gLock);
            return kAudioHardwareNoError;
        }
    } else if ((obj == kObjMute && addr->mSelector == kAudioBooleanControlPropertyValue && inSize == sizeof(UInt32)) ||
               (obj == kObjDevice && addr->mSelector == kSelDeviceMute && inSize == sizeof(UInt32))) {
        pthread_mutex_lock(&gLock);
        gMuted = (*(const UInt32 *)inData) ? 1u : 0u;
    } else if (obj == kObjInDataSource && addr->mSelector == kAudioSelectorControlPropertyCurrentItem && inSize == sizeof(UInt32)) {
        if (*(const UInt32 *)inData != kInDataSourceID) return kAudioHardwareIllegalOperationError;
        return kAudioHardwareNoError;
    } else if ((obj == kObjOutStream || obj == kObjInStream) &&
               addr->mSelector == kAudioStreamPropertyIsActive && inSize >= sizeof(UInt32)) {
        return kAudioHardwareNoError;
    } else {
        return kAudioHardwareUnsupportedOperationError;
    }
    /* A setter may arrive before the device has appeared. Keep the requested
     * state in that case and apply it when StartIO establishes the connection. */
    int applied = !gShared || applyOutputStateLocked();
    if (!applied) gMuted = 1;
    const int changedVolume = (obj == kObjVolume || obj == kObjInVolume ||
                               (obj == kObjDevice && (addr->mSelector == kSelDeviceVolumeScalar ||
                                                      addr->mSelector == kSelDeviceVolumeDecibels)));
    const int changedMute = (obj == kObjMute ||
                             (obj == kObjDevice && addr->mSelector == kSelDeviceMute));
    pthread_mutex_unlock(&gLock);
    OSStatus saved = saveOutputState();
    /* Tell the audio server the control moved, so Control Center and the Settings slider stay
     * in sync (the sheng HAL sends the same notifications on iPadOS). Both the control object
     * and the device-level properties are announced because iPadOS's system volume path
     * (mediaserverd) may listen on either one. */
    if (gHost) {
        if (changedVolume) {
            /* iOS Control Center / mediaserverd register device-volume listeners with the
             * Output scope and on the Main element; Settings observes the Volume control
             * with Global/Output. Announce both scopes and channels so every listener sees
             * hardware-key, Settings and Control Center changes. */
            AudioObjectPropertyAddress control[4] = {
                {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain},
                {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain}};
            gHost->PropertiesChanged(gHost, kObjVolume, 4, control);
            AudioObjectPropertyAddress device[8] = {
                {kSelDeviceVolumeScalar, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain},
                {kSelDeviceVolumeDecibels, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain},
                {kSelDeviceVolumeScalar, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                {kSelDeviceVolumeDecibels, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                {kSelDeviceVolumeScalar, kAudioObjectPropertyScopeOutput, 1},
                {kSelDeviceVolumeDecibels, kAudioObjectPropertyScopeOutput, 1},
                {kSelDeviceVolumeScalar, kAudioObjectPropertyScopeOutput, 2},
                {kSelDeviceVolumeDecibels, kAudioObjectPropertyScopeOutput, 2}};
            gHost->PropertiesChanged(gHost, kObjDevice, 8, device);
        } else if (changedMute) {
            AudioObjectPropertyAddress control[2] = {
                {kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                {kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain}};
            gHost->PropertiesChanged(gHost, kObjMute, 2, control);
            AudioObjectPropertyAddress device[3] = {
                {kSelDeviceMute, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain},
                {kSelDeviceMute, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                {kSelDeviceMute, kAudioObjectPropertyScopeOutput, 1}};
            gHost->PropertiesChanged(gHost, kObjDevice, 3, device);
        }
    }
    return applied ? saved : kAudioHardwareUnspecifiedError;
}

static OSStatus StartIO(AudioServerPlugInDriverRef d, AudioObjectID obj, UInt32 clientId)
{
    (void)d; (void)clientId;
    if (obj != kObjDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    initTimebase();
    if (gIoUsers == 0) {
        if (connectService() != 0 || !applyOutputStateLocked()) {
            pthread_mutex_unlock(&gLock);
            return kAudioHardwareNotRunningError;
        }
        gAnchorHost = mach_absolute_time();
        gZeroSeed++;
        gStagingChunk = gShared ? (gShared->produced % TB710FU_AUDIO_CHUNKS) : 0;
        gStagingFrames = 0;
        gCapActive = 0;
        gCapFrames = 0;
        micDspReset();
        if (!callScalar1(kTb710fuAudioStart, 1)) {
            /* The user client records the stream mask even on a failed start. */
            (void)callScalar1(kTb710fuAudioStop, 1);
            pthread_mutex_unlock(&gLock);
            return kAudioHardwareNotRunningError;
        }
    }
    gIoUsers++;
    pthread_mutex_unlock(&gLock);
    return kAudioHardwareNoError;
}

static OSStatus StopIO(AudioServerPlugInDriverRef d, AudioObjectID obj, UInt32 clientId)
{
    (void)d; (void)clientId;
    if (obj != kObjDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (gIoUsers > 0) {
        gIoUsers--;
        if (gIoUsers == 0) {
            callScalar1(kTb710fuAudioStop, 3);
            gCapActive = 0;
            gCapFrames = 0;
        }
    }
    pthread_mutex_unlock(&gLock);
    return kAudioHardwareNoError;
}

static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID obj, UInt32 clientId,
                                 Float64 *outSampleTime, UInt64 *outHostTime, UInt64 *outSeed)
{
    (void)d; (void)clientId;
    if (obj != kObjDevice) return kAudioHardwareBadObjectError;
    uint64_t now = mach_absolute_time();
    Float64 elapsedFrames = (now > gAnchorHost) ? ((Float64)(now - gAnchorHost) / gHostTicksPerFrame) : 0.0;
    uint64_t periods = (uint64_t)(elapsedFrames / (Float64)kRingFrames);
    *outSampleTime = (Float64)(periods * kRingFrames);
    *outHostTime = gAnchorHost + (uint64_t)((Float64)(periods * kRingFrames) * gHostTicksPerFrame);
    *outSeed = gZeroSeed;
    return kAudioHardwareNoError;
}

static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID obj, UInt32 clientId,
                                  UInt32 opId, Boolean *outWillDo, Boolean *outInPlace)
{
    (void)d; (void)obj; (void)clientId;
    *outWillDo = (opId == kAudioServerPlugInIOOperationWriteMix ||
                  opId == kAudioServerPlugInIOOperationReadInput);
    *outInPlace = true;
    return kAudioHardwareNoError;
}

static OSStatus BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID obj, UInt32 c, UInt32 op, UInt32 n, const AudioServerPlugInIOCycleInfo *i)
{ (void)d; (void)obj; (void)c; (void)op; (void)n; (void)i; return kAudioHardwareNoError; }


static OSStatus DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID obj, AudioObjectID stream, UInt32 clientId,
                              UInt32 opId, UInt32 frameCount, const AudioServerPlugInIOCycleInfo *info,
                              void *mainBuf, void *secBuf)
{
    (void)d; (void)obj; (void)stream; (void)clientId; (void)info; (void)secBuf;
    if (!mainBuf) return kAudioHardwareNoError;
    if (!gShared || !gChunksBase) {
        if (opId == kAudioServerPlugInIOOperationReadInput)
            memset(mainBuf, 0, frameCount * kChannels * sizeof(Float32));
        return kAudioHardwareNoError;
    }

    if (opId == kAudioServerPlugInIOOperationReadInput) {
        if (!gCapActive) {
            gCapActive = callScalar1(kTb710fuAudioStart, 2);
            if (!gCapActive) {
                memset(mainBuf, 0, frameCount * kChannels * sizeof(Float32));
                return kAudioHardwareNoError;
            }
        }
        Float32 *dst = (Float32 *)mainBuf;
        UInt32 done = 0;
        const uint8_t *capBase = gChunksBase + TB710FU_AUDIO_SHARED_BYTES;
        while (done < frameCount) {
            if (gCapFrames == 0) {
                const uint32_t tail = __atomic_load_n(&gShared->fetched, __ATOMIC_ACQUIRE);
                const uint32_t head = __atomic_load_n(&gShared->captured, __ATOMIC_ACQUIRE);
                if (head == tail || head - tail > TB710FU_AUDIO_CHUNKS) {
                    memset(dst + done * kChannels, 0, (frameCount - done) * kChannels * sizeof(Float32));
                    break;
                }
                gCapChunk = tail % TB710FU_AUDIO_CHUNKS;
            }
            UInt32 avail = kChunkFrames - gCapFrames;
            UInt32 take = (frameCount - done < avail) ? (frameCount - done) : avail;
            const volatile int16_t *src = (const volatile int16_t *)(capBase + gCapChunk * TB710FU_AUDIO_CHUNK_BYTES)
                + gCapFrames * kChannels;
#ifdef TB710FU_HAL_RAW_TEST
            for (UInt32 i = 0; i < take * kChannels; ++i)
                dst[done * kChannels + i] = (Float32)src[i] / 32768.0f;
#else
            Float32 makeupGain = 2.4f * gInVolumeScalar;
            for (UInt32 f = 0; f < take; ++f) {
                Float32 inL = (Float32)src[f * kChannels] / 32768.0f;
                Float32 inR = (Float32)src[f * kChannels + 1] / 32768.0f;
                micDspProcessFrame(&dst[(done + f) * kChannels],
                                   &dst[(done + f) * kChannels + 1],
                                   inL, inR, makeupGain);
            }
#endif
            gCapFrames += take;
            done += take;
            if (gCapFrames == kChunkFrames) {
                // Keep the full cursor on refusal so that the next callback
                // retries the acknowledgement without replaying the period.
                if (!callScalar1(kTb710fuAudioFetchCapture, gCapChunk)) {
                    if (done < frameCount)
                        memset(dst + done * kChannels, 0, (frameCount - done) * kChannels * sizeof(Float32));
                    break;
                }
                gCapFrames = 0;
            }
        }
        return kAudioHardwareNoError;
    }

    if (opId != kAudioServerPlugInIOOperationWriteMix) return kAudioHardwareNoError;

    const Float32 *src = (const Float32 *)mainBuf;
    UInt32 done = 0;
    while (done < frameCount) {
        UInt32 space = kChunkFrames - gStagingFrames;
        UInt32 take = (frameCount - done < space) ? (frameCount - done) : space;
        volatile int16_t *dst = (volatile int16_t *)(gChunksBase + gStagingChunk * TB710FU_AUDIO_CHUNK_BYTES)
            + gStagingFrames * kChannels;
        for (UInt32 i = 0; i < take * kChannels; ++i) {
            Float32 s = src[done * kChannels + i];
            if (s > 1.0f) s = 1.0f;
            else if (s < -1.0f) s = -1.0f;
            dst[i] = (int16_t)lrintf(s * 32767.0f);
        }
        gStagingFrames += take;
        done += take;
        if (gStagingFrames == kChunkFrames) {
            callScalar1(kTb710fuAudioCommitPlayback, gStagingChunk);
            gStagingChunk = (gStagingChunk + 1u) % TB710FU_AUDIO_CHUNKS;
            gStagingFrames = 0;
        }
    }
    return kAudioHardwareNoError;
}

static OSStatus EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID obj, UInt32 c, UInt32 op, UInt32 n, const AudioServerPlugInIOCycleInfo *i)
{ (void)d; (void)obj; (void)c; (void)op; (void)n; (void)i; return kAudioHardwareNoError; }

static AudioServerPlugInDriverInterface gDriverInterface = {
    NULL,
    QueryInterface,
    AddRef,
    Release,
    Initialize,
    CreateDevice,
    DestroyDevice,
    AddDeviceClient,
    RemoveDeviceClient,
    PerformDeviceConfigurationChange,
    AbortDeviceConfigurationChange,
    HasProperty,
    IsPropertySettable,
    GetPropertyDataSize,
    GetPropertyData,
    SetPropertyData,
    StartIO,
    StopIO,
    GetZeroTimeStamp,
    WillDoIOOperation,
    BeginIOOperation,
    DoIOOperation,
    EndIOOperation,
};

static AudioServerPlugInDriverInterface *gDriverInterfacePtr = &gDriverInterface;

__attribute__((visibility("default")))
void *Tb710fuAudio_Create(CFAllocatorRef allocator, CFUUIDRef requestedTypeUUID)
{
    (void)allocator;
    if (!requestedTypeUUID || !CFEqual(requestedTypeUUID, kAudioServerPlugInTypeUUID)) return NULL;
    return &gDriverInterfacePtr;
}
