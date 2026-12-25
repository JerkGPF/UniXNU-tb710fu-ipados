// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded offline original lifecycle instrument; no desktop claim.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSData.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
extern "C" IOService *native_gop_presenter_create(void);
static IOService *pendingLegacyDisplay;
static IOService *activeGOPPresenter,*activeGOPNub;
// GPU hand-off presenter (fb-gpu=1, phase 4): lives beside the display driver, which offers it frames instead of copying them.
static IOService *gpuHandoffPresenter;
extern "C" bool native_gop_gpu_offer(IOService *,void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);
extern "C" void native_gop_presenter_set_source(IOService *presenter,IOService *nub);
volatile uint32_t native_legacy_gpu_fallbacks,native_legacy_gpu_last_status;
static IOService *activeLegacyDisplay;
// Keep one diagnostic mapping alive until reboot, even after backend stop.
// The pulse is permanently closed before any system-frame copy.
static IOMemoryMap *diagnosticAnchorMapping;
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) __attribute__((weak_import));
static IORegistryEntry *unitScaleChosen;
static bool unitScaleAdded,unitRotationAdded;
static void finishUnitScalePolicy(bool keep) {
    if(unitScaleChosen && !keep) {
        if(unitScaleAdded)unitScaleChosen->removeProperty("display-scale");
        if(unitRotationAdded)unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen);unitScaleAdded=false;unitRotationAdded=false;
}
static bool publishOrMatchWord(IORegistryEntry *entry,const char *key,uint32_t value,bool &added) {
    OSObject *previous=entry->getProperty(key);
    if(previous) {
        OSData *data=OSDynamicCast(OSData,previous);uint32_t word=0;
        if(!data || data->getLength()!=sizeof(word))return false;
        memcpy(&word,data->getBytesNoCopy(),sizeof(word));return word==value;
    }
    OSData *data=OSData::withBytes(&value,sizeof(value));
    bool result=data && entry->setProperty(key,data);OSSafeReleaseNULL(data);added=result;return result;
}
extern "C" {
volatile uint32_t native_legacy_stage;
volatile int native_legacy_meta_status=-1;
volatile uint32_t native_legacy_init_result,native_legacy_start_result,native_legacy_probe_match;
volatile uint32_t native_legacy_parent_match,native_legacy_object_size,native_legacy_released;
volatile uint64_t native_legacy_object,native_legacy_nub,native_legacy_workloop;
volatile uint32_t native_legacy_guard_slot;
volatile uint64_t native_legacy_guard_object,native_legacy_guard_caller;
volatile int native_legacy_surface_status=-1;
volatile uint32_t native_legacy_surface_found;
volatile uint64_t native_legacy_video_base,native_legacy_video_bytes;
volatile uint64_t native_legacy_gop_map,native_legacy_gop_virtual,native_legacy_gop_physical,native_legacy_gop_bytes;
volatile uint32_t native_legacy_gop_width,native_legacy_gop_height;
volatile uint32_t native_legacy_registration_calls,native_legacy_properties_length;
volatile uint32_t native_legacy_dt_attached;
volatile int native_legacy_unit_scale_status=-1;
volatile uint32_t native_legacy_unit_scale_calls,native_legacy_chosen_scale,native_legacy_chosen_rotation;
volatile uint32_t native_legacy_pm_stage,native_legacy_pm_calls,native_legacy_pm_callbacks,native_legacy_pm_ordinal;
volatile int native_legacy_pm_status=-1;
volatile uint32_t native_legacy_swap_validation_calls,native_legacy_swap_validation_result,native_legacy_swap_validation_reason;
volatile uint64_t native_legacy_swap_request,native_legacy_swap_surface;
volatile uint32_t native_legacy_transfer_calls;
volatile int native_legacy_transfer_status=-1;
volatile uint64_t native_legacy_transfer_bytes,native_legacy_transfer_request;
volatile uint32_t native_legacy_retirement_calls,native_legacy_retired_generation,native_legacy_presented_generation,native_legacy_retired_frames;
volatile uint64_t native_legacy_retired_current,native_legacy_retired_pending;
char native_legacy_properties[4096];
volatile uint32_t native_legacy_client_calls,native_legacy_client_type;
volatile int native_legacy_client_pid,native_legacy_client_status=-1;
volatile uint64_t native_legacy_client_task,native_legacy_client_object;
char native_legacy_client_class[64];
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern int boot_progress_prepare_scanout(void) __attribute__((weak_import));
extern void boot_progress_cancel_scanout(void) __attribute__((weak_import));
extern void boot_progress_stage(const char *) __attribute__((weak_import));
volatile uint32_t native_legacy_prepare_calls,native_legacy_prepare_reason,native_legacy_prepare_attempts;
volatile uint32_t native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts;
volatile uint64_t native_legacy_prepare_wait_us;
static uint64_t probeNowUs(void) {uint64_t ns;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
bool native_legacy_prepare_scanout(void) {
    native_legacy_prepare_calls=native_legacy_prepare_calls+1;native_legacy_prepare_reason=0;native_legacy_prepare_attempts=0;
    if (!boot_progress_prepare_scanout) return true;
    if (ml_at_interrupt_context()) {native_legacy_prepare_reason=1;return false;}
    if (!ml_get_interrupts_enabled()) {native_legacy_prepare_reason=2;return false;}
    // Yield to any in-flight diagnostic writer; never spin on a preempted
    // holder or claim a frame that the console can still overwrite.
    const uint64_t began=probeNowUs();
    for (unsigned attempt=0;attempt<100;++attempt) {
        native_legacy_prepare_attempts=attempt+1;
        if (boot_progress_prepare_scanout()) {
            if(attempt) {
                native_legacy_prepare_retried=native_legacy_prepare_retried+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
                if(attempt+1>native_legacy_prepare_max_attempts)native_legacy_prepare_max_attempts=attempt+1;
            }
            return true;
        }
        IOSleep(1);
    }
    native_legacy_prepare_failures=native_legacy_prepare_failures+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
    native_legacy_prepare_reason=3;
    if(boot_progress_cancel_scanout)boot_progress_cancel_scanout();
    return false;
}
// Every exit of the display probes passes here. A probe that did not publish the display (stage 10) says where it stopped, once
// per exit: without the display the OS finds no framebuffer, and the stage is otherwise visible only in memory.
__attribute__((noinline)) void native_legacy_display_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
    if(native_legacy_stage==10)return;
    IOLog("NativeLegacyDisplay: not published: stage %u meta %d init %u surface %d/%u probe %u start %u dt %u scale %d\n",
          native_legacy_stage,native_legacy_meta_status,native_legacy_init_result,native_legacy_surface_status,
          native_legacy_surface_found,native_legacy_probe_match,native_legacy_start_result,native_legacy_dt_attached,
          native_legacy_unit_scale_status);
}
__attribute__((noinline)) void native_legacy_gop_mapping_checkpoint(void) {__asm__ volatile("" ::: "memory");}
__attribute__((noinline)) void native_legacy_client_checkpoint(void) {__asm__ volatile("" ::: "memory");}
void native_legacy_pm_observed(unsigned stage,IOReturn status,unsigned long ordinal) {
    native_legacy_pm_stage=stage;native_legacy_pm_status=status;native_legacy_pm_ordinal=(uint32_t)ordinal;
    native_legacy_pm_calls=native_legacy_pm_calls+1;
    if(stage==3)native_legacy_pm_callbacks=native_legacy_pm_callbacks+1;
}
__attribute__((noinline)) void native_legacy_swap_validation_checkpoint(bool,unsigned,const void *,const void *) {__asm__ volatile("" ::: "memory");}
// Last rejected swap request, copied from the original request layout the validator reads (offsets
// qualified in NativeLegacyDisplay::validateSwap). Observation only; nothing here changes the verdict.
volatile uint32_t native_legacy_swap_accepted_count,native_legacy_swap_rejected_count,native_legacy_rej_reason;
volatile uint64_t native_legacy_rej_surfaces[4];
volatile uint32_t native_legacy_rej_state[3],native_legacy_rej_options[3],native_legacy_rej_size[2],native_legacy_rej_rects[2][4];
char native_legacy_rej_class[32];
volatile uint64_t native_legacy_rej_surface[7];   // width, height, format, planes, stride, allocation, descriptor bytes of the last rejected surface
void native_legacy_surface_rejected(uint64_t width,uint64_t height,uint32_t format,uint32_t planes,uint64_t stride,uint64_t allocation,uint64_t bytes) {
    native_legacy_rej_surface[0]=width;native_legacy_rej_surface[1]=height;native_legacy_rej_surface[2]=format;native_legacy_rej_surface[3]=planes;
    native_legacy_rej_surface[4]=stride;native_legacy_rej_surface[5]=allocation;native_legacy_rej_surface[6]=bytes;
}
// The display's request layout (rectangles, masks, options, dimensions, surfaces); the iPadOS 17 one when the display has none.
extern "C" const unsigned native_legacy_request_layout[6] __attribute__((weak_import));
static void recordRejectedSwap(unsigned reason,const void *request,const void *surface) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(request);
    if(!bytes)return;
    static const unsigned ios17[6]={17,81,792,804,816,2624};
    const unsigned *layout=&native_legacy_request_layout?native_legacy_request_layout:ios17;
    native_legacy_rej_reason=reason;
    uint64_t surfaces[4]={};memcpy(surfaces,bytes+layout[5],sizeof(surfaces));
    for(unsigned i=0;i<4;++i)native_legacy_rej_surfaces[i]=surfaces[i];
    for(unsigned i=0;i<3;++i){uint32_t a=0,b=0;memcpy(&a,bytes+layout[2]+4*i,4);memcpy(&b,bytes+layout[3]+4*i,4);
        native_legacy_rej_state[i]=a;native_legacy_rej_options[i]=b;}
    uint32_t w=0,h=0;memcpy(&w,bytes+layout[4],4);memcpy(&h,bytes+layout[4]+4,4);native_legacy_rej_size[0]=w;native_legacy_rej_size[1]=h;
    const unsigned rectOffsets[2]={layout[0],layout[1]};
    for(unsigned r=0;r<2;++r){uint32_t rect[4]={};memcpy(rect,bytes+rectOffsets[r],sizeof(rect));
        for(unsigned i=0;i<4;++i)native_legacy_rej_rects[r][i]=rect[i];}
    char name[32]={};
    if(surface){const OSObject *object=reinterpret_cast<const OSObject *>(surface);
        const OSMetaClass *meta=object->getMetaClass();const char *cls=meta?meta->getClassName():nullptr;
        if(cls)strlcpy(name,cls,sizeof(name));}
    memcpy(native_legacy_rej_class,name,sizeof(name));
}
// Content statistics of presented frames (copy = kind 0, blank fill = kind 1): the first 32 are kept, with the time
// in seconds since the first frame. A per-frame record shows the animation cadence and when the OS blanks the panel.
#define NATIVE_LEGACY_FRAMES 32
volatile uint32_t native_legacy_frame_count;
volatile uint32_t native_legacy_panel_blanked;
extern "C" bool tb710fu_backlight_power(bool on) __attribute__((weak_import));
extern "C" bool tb710fu_backlight_is_off(void) __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16];
// The original display family's state request drives the panel power edges
// (NativeLegacyDisplay::applyStateRequest). Switch the SY7758 backlight
// immediately with powerstate 0/1; the swap-driven state machine below applies
// the same edge model as sheng's sheng_backlight_display.
static int gNativeLegacyPowerState = -1;
extern "C" void native_legacy_power_transition(bool on) {
    const int next = on ? 1 : 0;
    // Match the hardware-side reference (tb710fu GopDisplaySupport): only skip
    // when the request repeats AND the panel really is in that state, so a
    // backlight service blank/wake cannot desynchronise the cached state.
    const bool panelOff = &tb710fu_backlight_is_off ? tb710fu_backlight_is_off()
                                                    : (__atomic_load_n(&gNativeLegacyPowerState, __ATOMIC_ACQUIRE) == 0);
    if (__atomic_load_n(&gNativeLegacyPowerState, __ATOMIC_ACQUIRE) == next && panelOff == !on) return;
    const bool applied = &tb710fu_backlight_power ? tb710fu_backlight_power(on) : false;
    if (applied) __atomic_store_n(&gNativeLegacyPowerState, next, __ATOMIC_RELEASE);
    printf("TB710FU GopDisplay: pm transition -> %s applied=%u\n", on ? "ON" : "OFF", applied ? 1u : 0u);
}
// Display on/off state machine ported from sheng (LidClamshell.h
// lid_display_from_swap + AppleARMBacklight.cpp sheng_backlight_display):
// an accepted blank swap (reason 5) turns the panel dark at once; after that an
// accepted real surface swap (reason 0) keeps the panel dark until the display
// has shown new frames (two swapstat edges) or 1500 ms pass, so blank/surface
// alternation during lock and wake no longer flickers the SY7758 backlight.
static thread_call_t gSwapOffCall;
static thread_call_t gSwapWakeCall;
static uint32_t gSwapDisplayOn = 1u;
static uint32_t gSwapDisplayOff = 0u;
static uint32_t gSwapWaking = 0u;
static uint32_t gSwapWakeFrames = 0u;
static uint64_t gSwapWakeAtUs = 0u;

static uint32_t swapShownFrames(void) {
    return native_legacy_swapstat[7] + native_legacy_swapstat[9] + native_legacy_swapstat[10];
}
static void swapPowerOffCall(thread_call_param_t, thread_call_param_t) {
    if (__atomic_load_n(&gSwapDisplayOff, __ATOMIC_ACQUIRE))
        native_legacy_power_transition(false);
}
static void swapWakeTick(thread_call_param_t, thread_call_param_t) {
    if (!__atomic_load_n(&gSwapWaking, __ATOMIC_ACQUIRE)) return;
    const uint32_t frames = swapShownFrames();
    const uint32_t delta = frames - gSwapWakeFrames;
    const uint64_t ms = (probeNowUs() - gSwapWakeAtUs) / 1000ull;
    if (delta < 2u && ms < 1500ull) {
        uint64_t at = 0;
        clock_interval_to_deadline(20, kMillisecondScale, &at);
        if (gSwapWakeCall) thread_call_enter_delayed(gSwapWakeCall, at);
        return;
    }
    __atomic_store_n(&gSwapWaking, 0u, __ATOMIC_RELEASE);
    const bool on = __atomic_load_n(&gSwapDisplayOn, __ATOMIC_ACQUIRE) != 0u;
    if (on) {
        __atomic_store_n(&gSwapDisplayOff, 0u, __ATOMIC_RELEASE);
        native_legacy_power_transition(true);
    }
    printf("TB710FU GopDisplay: backlight wake frames_delta=%u ms=%llu on=%u\n",
           delta, (unsigned long long)ms, on ? 1u : 0u);
}
static void swapDisplayDark(void) {
    __atomic_store_n(&gSwapDisplayOn, 0u, __ATOMIC_RELEASE);
    if (__atomic_exchange_n(&gSwapDisplayOff, 1u, __ATOMIC_ACQ_REL)) return;
    __atomic_store_n(&gSwapWaking, 0u, __ATOMIC_RELEASE);
    if (!gSwapOffCall) gSwapOffCall = thread_call_allocate(swapPowerOffCall, nullptr);
    if (gSwapOffCall) thread_call_enter(gSwapOffCall);
    else native_legacy_power_transition(false);
    printf("TB710FU GopDisplay: compositor blank, backlight off\n");
}
static void swapDisplayOnEdge(void) {
    if (__atomic_load_n(&gSwapDisplayOn, __ATOMIC_ACQUIRE)) return;
    if (__atomic_exchange_n(&gSwapDisplayOn, 1u, __ATOMIC_ACQ_REL) ||
        !__atomic_load_n(&gSwapDisplayOff, __ATOMIC_ACQUIRE)) return;
    gSwapWakeFrames = swapShownFrames();
    gSwapWakeAtUs = probeNowUs();
    __atomic_store_n(&gSwapWaking, 1u, __ATOMIC_RELEASE);
    if (!gSwapWakeCall) gSwapWakeCall = thread_call_allocate(swapWakeTick, nullptr);
    if (gSwapWakeCall) {
        uint64_t at = 0;
        clock_interval_to_deadline(20, kMillisecondScale, &at);
        thread_call_enter_delayed(gSwapWakeCall, at);
    } else {
        __atomic_store_n(&gSwapWaking, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gSwapDisplayOff, 0u, __ATOMIC_RELEASE);
        native_legacy_power_transition(true);
    }
    printf("TB710FU GopDisplay: surface after blank, waiting for frames\n");
}
extern "C" void native_legacy_power_state_request(bool on) {
    if (on) swapDisplayOnEdge();
    else swapDisplayDark();
}
/* Scanout copy pacing (ported from GopDisplaySupport.cpp c05c6e6): the CPU copy writes the same
 * single GOP buffer the DPU fetches from. Starting it at an arbitrary point in the scan shows a
 * partly written surface (flat-green tiles / torn band); wait for the INTF frame boundary first.
 * Read-only window at 0xae01000; offsets are relative to it (caihong's 0xae00000 minus 0x1000). */
namespace {
constexpr uint64_t kScanoutCtlBase = 0x0ae01000ull;
constexpr uint32_t kScanoutCtlBytes = 0x8f000u;
constexpr uint32_t kIntfFrameCounter[2] = {0x350acu, 0x360acu};
constexpr uint32_t kCtlFlushStatus = 0x15018u;
constexpr unsigned kScanoutWaitPolls = 64;
constexpr unsigned kScanoutWaitPollUs = 250;
constexpr unsigned kScanoutGiveUpAfter = 8;
volatile uint32_t *gScanoutCtl;
uint32_t gScanoutCounter[2];
bool gScanoutCounterValid;
bool gScanoutMapTried;
bool gScanoutDisabled;
unsigned gScanoutMisses;
volatile uint32_t *scanoutCtl(void) {
    if (gScanoutMapTried) return gScanoutCtl;
    gScanoutMapTried = true;
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        kScanoutCtlBase, kScanoutCtlBytes, kIODirectionIn);
    if (!desc) return nullptr;
    IOMemoryMap *map = desc->map(kIOMapAnywhere | kIOMapInhibitCache);
    desc->release();
    if (!map) return nullptr;
    gScanoutCtl = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    return gScanoutCtl;
}
inline uint32_t scanoutWord(volatile uint32_t *base, uint32_t offset) { return base[offset / 4u]; }
}
volatile uint32_t native_legacy_pace_calls, native_legacy_pace_timeouts;
extern "C" bool native_legacy_pace_scanout(void) {
    native_legacy_pace_calls = native_legacy_pace_calls + 1;
    if (gScanoutDisabled) return true;
    volatile uint32_t *ctl = scanoutCtl();
    if (!ctl) return true;
    const uint32_t left = scanoutWord(ctl, kIntfFrameCounter[0]);
    const uint32_t right = scanoutWord(ctl, kIntfFrameCounter[1]);
    if (!gScanoutCounterValid) {
        gScanoutCounter[0] = left; gScanoutCounter[1] = right; gScanoutCounterValid = true;
        return true;
    }
    for (unsigned poll = 0; poll < kScanoutWaitPolls; ++poll) {
        const uint32_t l = scanoutWord(ctl, kIntfFrameCounter[0]);
        const uint32_t r = scanoutWord(ctl, kIntfFrameCounter[1]);
        if ((l != gScanoutCounter[0] || r != gScanoutCounter[1]) &&
            !(scanoutWord(ctl, kCtlFlushStatus) & 0x3u)) {
            gScanoutCounter[0] = l; gScanoutCounter[1] = r; gScanoutMisses = 0;
            return true;
        }
        IODelay(kScanoutWaitPollUs);
    }
    native_legacy_pace_timeouts = native_legacy_pace_timeouts + 1;
    gScanoutCounter[0] = scanoutWord(ctl, kIntfFrameCounter[0]);
    gScanoutCounter[1] = scanoutWord(ctl, kIntfFrameCounter[1]);
    if (++gScanoutMisses >= kScanoutGiveUpAfter) gScanoutDisabled = true;
    return true;
}
int native_legacy_display_blanked(void) {
    return __atomic_load_n(&native_legacy_panel_blanked, __ATOMIC_ACQUIRE) != 0u;
}
void native_legacy_display_mark_awake(void) {
    __atomic_store_n(&native_legacy_panel_blanked, 0u, __ATOMIC_RELEASE);
}
/* Physical scanout rate from the DPU INTF frame counters, the same measurement as
 * GopDisplaySupport.cpp: the panel keeps its native 120 Hz PLL at boot, and a 60 Hz logical
 * request runs on 120 Hz hardware scanout with 2x vsync pacing. Measuring instead of trusting
 * the boot argument keeps the compositor tick and published refresh interval on the rate the
 * panel actually scans (120 Hz on TB710FU) even when the boot argument says 60. */
static unsigned measureScanoutHz() {
    volatile uint32_t *ctl = scanoutCtl();
    if (!ctl) return 0;
    constexpr uint32_t kIntervals = 8;
    constexpr unsigned kNominalRates[] = {60, 120, 144};
    uint64_t timeout = 0;
    nanoseconds_to_absolutetime(260000000ull, &timeout);
    uint32_t previousFrame = scanoutWord(ctl, kIntfFrameCounter[0]);
    uint64_t previousTime = mach_absolute_time();
    const uint64_t start = previousTime;
    uint32_t firstFrame = 0;
    uint64_t firstEdge = 0;
    uint64_t firstGap = 0;
    for (;;) {
        IOSleep(1);
        const uint32_t frame = scanoutWord(ctl, kIntfFrameCounter[0]);
        const uint64_t now = mach_absolute_time();
        if (now - start >= timeout) return 0;
        const uint64_t gap = now - previousTime;
        if (frame - previousFrame == 1) {
            const uint64_t edge = previousTime + gap / 2;
            if (!firstEdge) {
                firstFrame = frame;
                firstEdge = edge;
                firstGap = gap;
            } else if (frame - firstFrame >= kIntervals) {
                const uint32_t intervals = frame - firstFrame;
                uint64_t ns = 0, errorNs = 0;
                absolutetime_to_nanoseconds(edge - firstEdge, &ns);
                absolutetime_to_nanoseconds((firstGap + gap + 1) / 2, &errorNs);
                if (!ns || errorNs >= ns / 16) return 0;
                const uint64_t scaled = intervals * 1000000000ull;
                for (const unsigned nominal : kNominalRates) {
                    if (scaled >= nominal * (ns - errorNs) && scaled <= nominal * (ns + errorNs)) return nominal;
                }
                const uint64_t hz = (scaled + ns / 2) / ns;
                return hz <= 240 ? static_cast<unsigned>(hz) : 0;
            }
        }
        previousFrame = frame;
        previousTime = now;
    }
}
static unsigned gMeasuredScanoutHz;
static bool gMeasuredScanoutTried;
extern "C" unsigned native_legacy_refresh_hz(void) {
    if (!gMeasuredScanoutTried) {
        gMeasuredScanoutTried = true;
        const unsigned measured = measureScanoutHz();
        unsigned bootHz = 0;
        PE_parse_boot_argn("vsync", &bootHz, sizeof(bootHz));
        if (measured == 60u || measured == 120u || measured == 144u) gMeasuredScanoutHz = measured;
        printf("TB710FU GopDisplay: panel measured_hz=%u boot_vsync=%u chosen=%u\n", measured, bootHz, gMeasuredScanoutHz);
    }
    if (gMeasuredScanoutHz) return gMeasuredScanoutHz;
    unsigned vsync = 0u;
    PE_parse_boot_argn("vsync", &vsync, sizeof(vsync));
    return (vsync >= 30u && vsync <= 480u) ? vsync : 0u;
}
int native_legacy_vblank_hz(void) {
    const unsigned hz = native_legacy_refresh_hz();
    return (int)(hz ? hz : 60u);
}
volatile uint32_t native_legacy_frame_kind[NATIVE_LEGACY_FRAMES];
volatile uint32_t native_legacy_frame_time[NATIVE_LEGACY_FRAMES];
volatile uint64_t native_legacy_frame_stats[NATIVE_LEGACY_FRAMES][5];
static uint64_t frameEpoch;
// Backlight power follows the panel power edges: the compositor's accepted blank swap
// (reason 5) turns it off; an accepted surface swap (reason 0) or explicit state request
// starts the frame-gated wake path, as sheng_backlight_display does.
void native_legacy_frame_observed(unsigned kind,uint64_t count,uint64_t minx,uint64_t miny,uint64_t maxx,uint64_t maxy) {
    (void)__atomic_exchange_n(&native_legacy_panel_blanked, kind ? 1u : 0u, __ATOMIC_ACQ_REL);
    uint32_t n=native_legacy_frame_count;
    uint64_t now,frequency;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(now));__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
    if(!frameEpoch)frameEpoch=now;
    if(n<NATIVE_LEGACY_FRAMES) {
        native_legacy_frame_kind[n]=kind;
        native_legacy_frame_time[n]=frequency?(uint32_t)((now-frameEpoch)/frequency):0;
        native_legacy_frame_stats[n][0]=count;native_legacy_frame_stats[n][1]=minx;native_legacy_frame_stats[n][2]=miny;
        native_legacy_frame_stats[n][3]=maxx;native_legacy_frame_stats[n][4]=maxy;
    }
    native_legacy_frame_count=n+1;
    if(n<NATIVE_LEGACY_FRAMES)
        printf("sheng-fb: frame %u kind %u: %llu lit pixels in (%llu,%llu)-(%llu,%llu)\n",n,kind,count,minx,miny,maxx,maxy);
}
volatile uint32_t native_legacy_frame_colors[8][4];
volatile uint64_t native_legacy_frame_color_counts[8][4],native_legacy_frame_color_other[8];
// Called right after the matching native_legacy_frame_observed(); fills slot count-1 (or the blank slot).
void native_legacy_frame_colors_observed(const uint32_t *colors,const uint64_t *counts,uint64_t other) {
    uint32_t n=native_legacy_frame_count;
    if(!n || n>8)return;   // dominant colours are kept for the first eight frames only
    n-=1;
    for(unsigned i=0;i<4;++i){native_legacy_frame_colors[n][i]=colors[i];native_legacy_frame_color_counts[n][i]=counts[i];}
    native_legacy_frame_color_other[n]=other;
}
// The life of every accepted swap, from the kernel's side: validated (the client submitted it), offered to the GPU copy (or started on the CPU),
// and retired. Times are microseconds since boot; the last 64 are kept.
struct SwapEvent {uint64_t submitted,offered,done;uint32_t number;};
static SwapEvent swapEvents[64];static uint32_t swapEventCount;
extern "C" void native_legacy_swap_stage(unsigned stage) {
    const uint64_t now=probeNowUs();
    uint32_t total=swapEventCount;
    if(stage==0) {
        SwapEvent &e=swapEvents[total%64];e={now,0,0,total+1};swapEventCount=total+1;return;
    }
    uint32_t first=total>64?total-64:0;
    for(uint32_t i=first;i<total;++i) {
        SwapEvent &e=swapEvents[i%64];
        if(stage==1 && !e.offered && !e.done){e.offered=now;return;}
        if(stage==2 && !e.done){e.done=now;if(!e.offered)e.offered=now;return;}
    }
}
extern "C" unsigned native_legacy_swap_timeline(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
    uint32_t total=swapEventCount,first=total>40?total-40:0;
    for(uint32_t i=first;i<total && at+90<cap;++i) {
        const SwapEvent &e=swapEvents[i%64];
        uint64_t previous=i>first?swapEvents[(i-1)%64].submitted:e.submitted;
        at+=snprintf(out+at,cap-at,"W%u t=%llu.%03llus +%llums offer=%lldms done=%lldms\n",e.number,(unsigned long long)(e.submitted/1000000),
            (unsigned long long)((e.submitted/1000)%1000),(unsigned long long)((e.submitted-previous)/1000),
            e.offered?(long long)((e.offered-e.submitted)/1000):-1LL,e.done?(long long)((e.done-e.submitted)/1000):-1LL);
    }
    return at;
}
// The display refresh tick (NativeLegacyDisplay, vsync): vsync messages sent, arms, idle stops, late ticks, starts, refresh
// properties reported at that rate, and the rate.
static volatile uint64_t vsyncEvents[6];
static volatile unsigned vsyncHz;
// Each tick event while the diagnostic export holds a ring (BootDiagExport.c kernel.vsync.bin): (mach time << 3) | event, events as above
// (0 armed, 1 sent, 2 idle stop, 3 late, 4 started, 5 refresh reported). native_legacy_vsync_count counts every one.
extern "C" {uint64_t *native_legacy_vsync_ring;volatile uint32_t native_legacy_vsync_count;}
void native_legacy_vsync_observed(unsigned event,unsigned hz) {
    if(event<6)vsyncEvents[event]=vsyncEvents[event]+1;
    vsyncHz=hz;
    if(uint64_t *ring=native_legacy_vsync_ring) {
        const uint32_t n=__atomic_fetch_add(&native_legacy_vsync_count,1u,__ATOMIC_RELAXED);
        ring[n&65535]=(mach_absolute_time()<<3)|(event&7);
    }
}
// What the compositor presents and where each frame goes (NativeLegacyDisplay.cpp native_legacy_formats).
extern "C" volatile uint32_t native_legacy_formats[10] __attribute__((weak_import));
// Direct/fence telemetry (NativeLegacyDisplay.cpp native_legacy_direct): [9] waits begun, [10] wait us,
// [11] max wait us, [12] waits over 250 ms, [13] waits >= 8 ms.
extern "C" volatile uint32_t native_legacy_direct[14] __attribute__((weak_import));
// 53f49cd OPT-E1 per-surface fence and 2-stage latch telemetry (defined in NativeLegacyDisplay.cpp).
extern "C" volatile uint64_t native_legacy_e1_stats[16] __attribute__((weak_import));
extern "C" volatile uint64_t native_legacy_latch_stats[3] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_scan_return[3] __attribute__((weak_import));
// The scanout report: the prepare counters, the refresh tick (sent stays 0 while no client asks for vsync messages: the macOS render server
// paces itself with its own display timer at the published refresh interval), then the formats: swaps accepted as BGRA/compressed BGRA/half
// float, refused for their format with the last such format, and the frames' paths: fetched by the display pipes, copied by the GPU client
// (8-bit/half float), converted by the CPU (8-bit/half float).
extern "C" unsigned native_legacy_prepare_report(char *out,unsigned cap) {
    unsigned at=(unsigned)snprintf(out,cap,"prepare calls=%u failures=%u retried=%u max_attempts=%u waited_ms=%llu vsync hz=%u sent=%llu arms=%llu idle=%llu late=%llu start=%llu refresh=%llu",
        native_legacy_prepare_calls,native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts,
        (unsigned long long)(native_legacy_prepare_wait_us/1000),vsyncHz,(unsigned long long)vsyncEvents[1],(unsigned long long)vsyncEvents[0],
        (unsigned long long)vsyncEvents[2],(unsigned long long)vsyncEvents[3],(unsigned long long)vsyncEvents[4],(unsigned long long)vsyncEvents[5]);
    if(&native_legacy_formats && at<cap) {
        const volatile uint32_t *f=native_legacy_formats;
        at+=(unsigned)snprintf(out+at,cap-at," fmt %u/%u/%u no %u:%08x direct %u gpu %u/%u cpu %u/%u",f[0],f[1],f[2],f[3],f[4],f[5],f[6],f[7],f[8],f[9]);
    }
    if(&native_legacy_e1_stats && at<cap) {
        const volatile uint64_t *e=native_legacy_e1_stats;
        at+=(unsigned)snprintf(out+at,cap-at," e1 on=%llu q=%llu r0=%llu r1=%llu zero=%llu fb=%llu g>s=%llu gs_us=%llu gs_max=%llu before_g=%llu surf_us=%llu glob_us=%llu irq=%llu timer=%llu",
            e[0],e[1],e[2],e[3],e[4],e[5],e[6],e[7],e[8],e[9],e[10],e[11],e[12],e[13]);
    }
    if(&native_legacy_latch_stats && at<cap) {
        const volatile uint64_t *l=native_legacy_latch_stats;
        at+=(unsigned)snprintf(out+at,cap-at," latch coarse=%llu fine=%llu over=%llu",l[0],l[1],l[2]);
    }
    if(&native_legacy_scan_return && at<cap) {
        const volatile uint32_t *r=native_legacy_scan_return;
        at+=(unsigned)snprintf(out+at,cap-at," scanret chk=%u ret=%u overlap=%u",r[0],r[1],r[2]);
    }
    return at;
}
void native_legacy_swap_validation_observed(bool accepted,unsigned reason,const void *request,const void *surface) {
    if(accepted) {
        // Same model as sheng lid_display_from_swap: the compositor's blank swap
        // (reason 5) is the panel-dark edge and a real surface swap (reason 0)
        // enters the frame-gated wake path of sheng_backlight_display.
        if(reason==5u)swapDisplayDark();
        else if(reason==0u)swapDisplayOnEdge();
        native_legacy_swap_stage(0);
    }
    if(accepted)native_legacy_swap_accepted_count=native_legacy_swap_accepted_count+1;
    else {native_legacy_swap_rejected_count=native_legacy_swap_rejected_count+1;recordRejectedSwap(reason,request,surface);}
    native_legacy_swap_validation_calls=native_legacy_swap_validation_calls+1;
    native_legacy_swap_validation_result=accepted;native_legacy_swap_validation_reason=reason;
    native_legacy_swap_request=(uintptr_t)request;native_legacy_swap_surface=(uintptr_t)surface;
    native_legacy_swap_validation_checkpoint(accepted,reason,request,surface);
}
// Time of the pixel copy into the scanout buffer (counter ticks): swaps completed, last/maximum/sum, for the banner.
volatile uint64_t native_legacy_copy_n,native_legacy_copy_last,native_legacy_copy_max,native_legacy_copy_sum,native_legacy_copy_bytes_last,native_legacy_copy_bytes_sum;
/* A frame reached the panel: after a compositor blank the backlight comes back on. Called from the CPU copy's
 * timing hook and from the DPU direct-scanout path (dpu-scanout=2), which never copies. */
extern "C" void native_legacy_panel_frame_observed(void) {
    // Frame visibility only; backlight edges are driven by the swap state machine.
    (void)__atomic_exchange_n(&native_legacy_panel_blanked, 0u, __ATOMIC_ACQ_REL);
}
void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes) {
    native_legacy_panel_frame_observed();
    native_legacy_copy_bytes_last=bytes;native_legacy_copy_bytes_sum=native_legacy_copy_bytes_sum+bytes;
    native_legacy_copy_n=native_legacy_copy_n+1;native_legacy_copy_last=ticks;native_legacy_copy_sum=native_legacy_copy_sum+ticks;
    if(ticks>native_legacy_copy_max)native_legacy_copy_max=ticks;
    if(native_legacy_copy_n<=32) {
        uint64_t frequency;__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
        printf("sheng-fb: copy %u: %llu bytes in %llu us\n",(unsigned)native_legacy_copy_n,bytes,frequency?ticks*1000000/frequency:0);
    }
}
__attribute__((noinline)) void native_legacy_transfer_observed(IOReturn status,const void *request,uint64_t bytes) {
    native_legacy_transfer_calls=native_legacy_transfer_calls+1;
    if(status==kIOReturnSuccess)native_legacy_swap_stage(2);
    native_legacy_transfer_status=status;native_legacy_transfer_request=(uintptr_t)request;native_legacy_transfer_bytes=bytes;
    if(status!=kIOReturnSuccess && boot_progress_stage) {
        char message[120];snprintf(message,sizeof(message),"DISPLAY COPY FAILED status=%08x prepare=%u tries=%u",
          (unsigned)status,native_legacy_prepare_reason,native_legacy_prepare_attempts);
        boot_progress_stage(message);
    }
}
bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format) {
    return gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter,display,memory,stride,width,height,format);
}
void native_legacy_gpu_fallback_observed(int status) {
    native_legacy_gpu_last_status=(uint32_t)status;native_legacy_gpu_fallbacks=native_legacy_gpu_fallbacks+1;
}
static uint64_t legacyTicksToUs(uint64_t ticks,uint64_t frequency) {
    if(!frequency)return 0;
    return (ticks/frequency)*1000000ULL+((ticks%frequency)*1000000ULL)/frequency;
}
extern "C" void native_legacy_shell_report(void) {
    char out[512];
    native_legacy_prepare_report(out,sizeof(out));
    printf("TB710FU DISP: %s\n",out);
    uint64_t frequency;__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
    const uint64_t n=native_legacy_copy_n;
    const uint64_t avg=n?native_legacy_copy_sum/n:0;
    printf("TB710FU DISP: copy n=%llu last_us=%llu avg_us=%llu max_us=%llu bytes_last=%llu bytes_sum=%llu\n",
        (unsigned long long)n,(unsigned long long)legacyTicksToUs(native_legacy_copy_last,frequency),
        (unsigned long long)legacyTicksToUs(avg,frequency),(unsigned long long)legacyTicksToUs(native_legacy_copy_max,frequency),
        (unsigned long long)native_legacy_copy_bytes_last,(unsigned long long)native_legacy_copy_bytes_sum);
    printf("TB710FU DISP: transfer calls=%u status=%d swap=%u accepted=%u rejected=%u gpu_fallback=%u gpu_status=%u\n",
        (unsigned)native_legacy_transfer_calls,(int)native_legacy_transfer_status,(unsigned)native_legacy_swap_validation_calls,
        (unsigned)native_legacy_swap_accepted_count,(unsigned)native_legacy_swap_rejected_count,
        (unsigned)native_legacy_gpu_fallbacks,(unsigned)native_legacy_gpu_last_status);
    if (&native_legacy_direct) {
        const volatile uint32_t *d = native_legacy_direct;
        printf("TB710FU DISP: fence waits=%u total_us=%u max_us=%u slow250ms=%u over8ms=%u blanked=%u\n",
               (unsigned)d[9], (unsigned)d[10], (unsigned)d[11], (unsigned)d[12], (unsigned)d[13],
               (unsigned)__atomic_load_n(&native_legacy_panel_blanked, __ATOMIC_ACQUIRE));
    }
    printf("TB710FU DISP: pace calls=%u timeouts=%u disabled=%u\n",
           (unsigned)native_legacy_pace_calls, (unsigned)native_legacy_pace_timeouts,
           gScanoutDisabled ? 1u : 0u);
}
__attribute__((noinline)) void native_legacy_retirement_observed(IOService *display) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(display);
    uint64_t current=0,pending=0;uint32_t completed=0,presented=0,frames=0;
    memcpy(&current,bytes+5472,8);memcpy(&pending,bytes+5480,8);
    memcpy(&completed,bytes+5820,4);memcpy(&presented,bytes+5824,4);memcpy(&frames,bytes+252,4);
    native_legacy_retired_current=current;native_legacy_retired_pending=pending;
    native_legacy_retired_generation=completed;native_legacy_presented_generation=presented;native_legacy_retired_frames=frames;
    native_legacy_retirement_calls=native_legacy_retirement_calls+1;
}
// The display object's properties as they are now (the registration copy above predates setDisplayRefreshProperties and the rest): for the
// UFS log. Returns the bytes written (NUL-terminated).
extern "C" unsigned native_legacy_properties_now(char *out,unsigned cap) {
    if(!out || !cap)return 0;
    out[0]=0;
    IOService *display=reinterpret_cast<IOService *>(native_legacy_object);
    if(!display)return 0;
    OSSerialize *xml=OSSerialize::withCapacity(8192);
    unsigned size=0;
    if(xml && display->serializeProperties(xml)) {
        size=xml->getLength();if(size>=cap)size=cap-1;
        memcpy(out,xml->text(),size);out[size]=0;
    }
    OSSafeReleaseNULL(xml);
    return size;
}
void native_legacy_registration_observed(IOService *display) {
    native_legacy_registration_calls=native_legacy_registration_calls+1;
    OSSerialize *xml=OSSerialize::withCapacity(2048);
    if(xml && display->serializeProperties(xml)) {
        unsigned size=xml->getLength();if(size>=sizeof(native_legacy_properties))size=sizeof(native_legacy_properties)-1;
        memcpy(native_legacy_properties,xml->text(),size);native_legacy_properties[size]=0;native_legacy_properties_length=size;
    }
    OSSafeReleaseNULL(xml);
}
void native_legacy_client_enter(task_t task,uint32_t type) {
    native_legacy_client_calls=native_legacy_client_calls+1;native_legacy_client_task=(uintptr_t)task;
    native_legacy_client_type=type;native_legacy_client_pid=task?proc_pid((proc_t)get_bsdtask_info(task)):0;
}
// Every framebuffer user client seen (object, pid), with what it does: the original client's vtable is copied and two entries (externalMethod, slot 168,
// and registerNotificationPort(port,type,refCon), slot 175) are pointed at wrappers that count and forward to the original function. The original code
// is not touched; only this object's vptr names the copy. XNU's ARM64 vptr points at slot 0 (the original code dispatches with ldr x8,[vptr,#slot*8]).
enum {kSeenClients=8,kSelectors=96,kRegEvents=8,kVtableSlots=256};
struct ClientStat {
    uintptr_t object;int pid;uint32_t calls,fails;uint32_t selector_calls[kSelectors],selector_fails[kSelectors],selector_status[kSelectors];
    unsigned regs;struct {uint32_t type;uint64_t port;uint32_t ref,status;} reg[kRegEvents];
    uint64_t sel6_first[3],sel6_last[3];uint32_t sel6_distinct;uint64_t sel6_seen[8][3];uint32_t sel6_calls[8],sel6_fails[8],sel6_status[8];
    uint32_t seq_count;struct {uint32_t a,b,c,status,done,presented;} seq[24];
    uintptr_t original_external,original_register;
};
static ClientStat seenClients[kSeenClients];static unsigned seenClientCount;
typedef IOReturn (*ExternalFn)(IOUserClient *,uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *);
typedef IOReturn (*RegisterFn)(IOUserClient *,mach_port_t,UInt32,UInt32);
static ClientStat *statFor(IOUserClient *client) {
    for(unsigned i=0;i<seenClientCount;++i)if(seenClients[i].object==(uintptr_t)client)return &seenClients[i];
    return nullptr;
}
static IOReturn wrappedExternal(IOUserClient *client,uint32_t selector,IOExternalMethodArguments *args,IOExternalMethodDispatch *dispatch,OSObject *target,void *ref) {
    ClientStat *stat=statFor(client);
    IOReturn status=stat?reinterpret_cast<ExternalFn>(stat->original_external)(client,selector,args,dispatch,target,ref):kIOReturnNotAttached;
    if(stat) {
        if(selector==6 && args && args->scalarInput && args->scalarInputCount>=3) {
            const uint64_t *in=args->scalarInput;
            if(!stat->sel6_distinct && !stat->sel6_first[0] && !stat->sel6_first[1])memcpy(stat->sel6_first,in,sizeof stat->sel6_first);
            memcpy(stat->sel6_last,in,sizeof stat->sel6_last);
            int at=-1;
            for(unsigned k=0;k<stat->sel6_distinct && k<8;++k)if(!memcmp(stat->sel6_seen[k],in,24))at=(int)k;
            if(at<0 && stat->sel6_distinct<8){at=(int)stat->sel6_distinct++;memcpy(stat->sel6_seen[at],in,24);}
            if(stat->seq_count<24){
                auto &e=stat->seq[stat->seq_count++];e.a=(uint32_t)in[0];e.b=(uint32_t)in[1];e.c=(uint32_t)in[2];e.status=(uint32_t)status;
                const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
                e.done=e.presented=0;if(object){memcpy(&e.done,object+5820,4);memcpy(&e.presented,object+5824,4);}
            }
            if(at>=0){++stat->sel6_calls[at];if(status)++stat->sel6_fails[at];stat->sel6_status[at]=(uint32_t)status;}
        }
        ++stat->calls;if(status)++stat->fails;
        if(selector<kSelectors){++stat->selector_calls[selector];if(status)++stat->selector_fails[selector];stat->selector_status[selector]=(uint32_t)status;}
    }
    return status;
}
static IOReturn wrappedRegister(IOUserClient *client,mach_port_t port,UInt32 type,UInt32 refCon) {
    ClientStat *stat=statFor(client);
    IOReturn status=stat?reinterpret_cast<RegisterFn>(stat->original_register)(client,port,type,refCon):kIOReturnNotAttached;
    if(stat && stat->regs<kRegEvents){auto &e=stat->reg[stat->regs++];e.type=type;e.port=(uint64_t)(uintptr_t)port;e.ref=refCon;e.status=(uint32_t)status;}
    return status;
}
static void interpose(IOUserClient *client,int pid) {
#if __has_feature(ptrauth_calls)
    // The vtable pointer and its entries are signed: a copied vtable would not authenticate. Clients are not interposed.
    (void)client;(void)pid;return;
#endif
    if(seenClientCount>=kSeenClients)return;
    ClientStat &stat=seenClients[seenClientCount];
    memset(&stat,0,sizeof stat);
    uintptr_t *vtable=*reinterpret_cast<uintptr_t **>(client);
    uintptr_t *copy=static_cast<uintptr_t *>(IOMalloc(kVtableSlots*sizeof(uintptr_t)));
    if(!copy)return;
    memcpy(copy,vtable,kVtableSlots*sizeof(uintptr_t));
    stat.object=(uintptr_t)client;stat.pid=pid;stat.original_external=copy[168];stat.original_register=copy[175];
    copy[168]=(uintptr_t)&wrappedExternal;copy[175]=(uintptr_t)&wrappedRegister;
    ++seenClientCount;
    *reinterpret_cast<uintptr_t **>(client)=copy;
}
// The display object's state words the original wait selector tests (offsets 5832..5864, as dwords), for the log.
extern "C" unsigned native_legacy_state_words(char *out,unsigned cap) {
    out[0]=0;
    const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
    if(!object)return 0;
    unsigned at=snprintf(out,cap,"d+5808:");
    for(unsigned o=5808;o<5872 && at+16<cap;o+=4){uint32_t v;memcpy(&v,object+o,4);at+=snprintf(out+at,cap-at," %x",v);}
    return at;
}
extern "C" unsigned native_legacy_clients_dump(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
    for(unsigned c=0;c<seenClientCount && at+120<cap;++c) {
        const ClientStat &s=seenClients[c];
        at+=snprintf(out+at,cap-at,"C%u pid=%d calls=%u fails=%u regs=%u",c,s.pid,s.calls,s.fails,s.regs);
        for(unsigned r=0;r<s.regs && r<kRegEvents && at+60<cap;++r)
            at+=snprintf(out+at,cap-at," reg(t%u,p%llx,r%x)=%x",s.reg[r].type,(unsigned long long)s.reg[r].port,s.reg[r].ref,s.reg[r].status);
        at+=snprintf(out+at,cap-at,"\n");
        for(unsigned k=0;k<s.sel6_distinct && k<8 && at+100<cap;++k)
            at+=snprintf(out+at,cap-at,"  sel6 args %llx %llx %llx: %u calls %u fails last %x\n",(unsigned long long)s.sel6_seen[k][0],(unsigned long long)s.sel6_seen[k][1],(unsigned long long)s.sel6_seen[k][2],s.sel6_calls[k],s.sel6_fails[k],s.sel6_status[k]);
        for(unsigned k=0;k<s.seq_count && at+90<cap;++k)
            at+=snprintf(out+at,cap-at,"  s6#%u %x %x %x -> %x [5820]=%x [5824]=%x\n",k,s.seq[k].a,s.seq[k].b,s.seq[k].c,s.seq[k].status,s.seq[k].done,s.seq[k].presented);
        unsigned n=0;
        for(unsigned sel=0;sel<kSelectors && at+40<cap;++sel) {
            if(!s.selector_calls[sel])continue;
            if(!n)at+=snprintf(out+at,cap-at,"  sel");
            at+=snprintf(out+at,cap-at," %u:%u/%u/%x",sel,s.selector_calls[sel],s.selector_fails[sel],s.selector_status[sel]);
            if(++n%6==0)at+=snprintf(out+at,cap-at,"\n  sel");
        }
        if(n)at+=snprintf(out+at,cap-at,"\n");
    }
    return at;
}
void native_legacy_client_observed(IOReturn status,IOUserClient *client) {
    if(client && !status)interpose(client,native_legacy_client_pid);
    native_legacy_client_status=status;native_legacy_client_object=(uintptr_t)client;
    if(client)strlcpy(native_legacy_client_class,client->getMetaClass()->getClassName(),sizeof(native_legacy_client_class));
    native_legacy_client_checkpoint();
}
__attribute__((noinline)) bool native_legacy_gop_mapping_observed(IOService *object,IOMemoryMap *mapping,uint32_t width,uint32_t height) {
    if((uintptr_t)object!=native_legacy_object)panic("NativeLegacyDisplay: wrong mapping owner");
    native_legacy_gop_map=(uintptr_t)mapping;native_legacy_gop_virtual=mapping->getVirtualAddress();
    native_legacy_gop_physical=mapping->getPhysicalAddress();native_legacy_gop_bytes=mapping->getLength();
    native_legacy_gop_width=width;native_legacy_gop_height=height;
    if(boot_progress_pulse_anchor && !diagnosticAnchorMapping) {
        PE_Video anchorVideo={};
        if(!PE_current_console(&anchorVideo) && anchorVideo.v_depth==32 &&
           anchorVideo.v_rowBytes<=65536 &&
           anchorVideo.v_width==width && anchorVideo.v_height==height &&
           anchorVideo.v_baseAddr==mapping->getPhysicalAddress() && !anchorVideo.v_rotate) {
            mapping->retain();
            if(boot_progress_pulse_anchor(mapping->getVirtualAddress(),mapping->getLength(),width,height,
                (unsigned)anchorVideo.v_rowBytes))diagnosticAnchorMapping=mapping;
            else mapping->release();
        }
    }
    native_legacy_gop_mapping_checkpoint();
    unsigned enabled=0;PE_parse_boot_argn("offline-legacy-unit-scale",&enabled,sizeof(enabled));
    if(!enabled)return true;
    native_legacy_unit_scale_calls=native_legacy_unit_scale_calls+1;native_legacy_unit_scale_status=1;
    unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
    PE_Video video={};
    // The value is the UI scale: logical points = actual scanout pixels / scale (1..3). It changes
    // only the published display-scale; the scanout copy still moves one actual pixel per pixel.
    if(enabled<1 || enabled>3 || phase!=4 || unitScaleChosen || PE_current_console(&video) ||
       video.v_width!=width || video.v_height!=height || video.v_rotate ||
       mapping->getPhysicalAddress()!=video.v_baseAddr)return false;
    // Explicit offline UI policy: `enabled` actual GOP scanout pixels per logical
    // point in each direction (1 = native pixels). This is not physical pixel density,
    // panel timing, an Apple device identity or a synthesized mode list.
    unitScaleChosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    if(!unitScaleChosen || !publishOrMatchWord(unitScaleChosen,"display-scale",enabled,unitScaleAdded) ||
       !publishOrMatchWord(unitScaleChosen,"display-rotation",video.v_rotate,unitRotationAdded)) {
        finishUnitScalePolicy(false);return false;
    }
    OSData *scale=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-scale"));
    OSData *rotation=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-rotation"));
    uint32_t actualScale=0,actualRotation=0;
    if(!scale || !rotation || scale->getLength()!=4 || rotation->getLength()!=4) {
        finishUnitScalePolicy(false);return false;
    }
    memcpy(&actualScale,scale->getBytesNoCopy(),4);memcpy(&actualRotation,rotation->getBytesNoCopy(),4);
    native_legacy_chosen_scale=actualScale;native_legacy_chosen_rotation=actualRotation;
    native_legacy_unit_scale_status=actualScale==enabled && actualRotation==video.v_rotate?0:2;
    if(native_legacy_unit_scale_status){finishUnitScalePolicy(false);return false;}
    return true;
}
__attribute__((noreturn,noinline)) void native_legacy_backend_guard(unsigned slot,void *object,void *caller) {
    native_legacy_guard_slot=slot;native_legacy_guard_object=(uintptr_t)object;native_legacy_guard_caller=(uintptr_t)caller;
    panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u PM=%u swap=%u/%u copy=%08x bytes=%llu retire=%u handoff=%u/%u",
      slot,(uint64_t)(uintptr_t)caller,native_legacy_stage,native_legacy_pm_stage,
      native_legacy_swap_validation_result,native_legacy_swap_validation_reason,
      (unsigned)native_legacy_transfer_status,native_legacy_transfer_bytes,native_legacy_retirement_calls,
      native_legacy_prepare_reason,native_legacy_prepare_attempts);
}
void native_legacy_display_probe(void);
void native_legacy_display_probe(void) {
    // The registration path and optional original-userclient inspection both
    // reach this boot-thread entry. Run class constructors only once; a second
    // postModLoad would attempt to register the same metaclasses again.
    if(native_legacy_stage)return;
    native_legacy_stage=1;void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if(!handle){native_legacy_display_checkpoint();return;}
    native_legacy_display_static_init();native_gop_presenter_static_init();native_legacy_meta_status=OSMetaClass::postModLoad(handle);
    if(native_legacy_meta_status){native_legacy_display_checkpoint();return;}
    PE_Video video={};native_legacy_stage=2;
    if(PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height || video.v_depth!=32
        || video.v_rotate || video.v_width>16384 || video.v_height>16384 || video.v_rowBytes<video.v_width*4
        || video.v_rowBytes>UINT64_MAX/video.v_height){native_legacy_display_checkpoint();return;}
    IOService *display=native_legacy_display_allocate();native_legacy_object=(uintptr_t)display;
    if(!display){native_legacy_display_checkpoint();return;}
    native_legacy_object_size=display->getMetaClass()->getClassSize();
    native_legacy_parent_match=(display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") && display->metaCast("IOService"));
    native_legacy_stage=3;native_legacy_init_result=display->init();
    unsigned phase=1;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
    if(native_legacy_init_result && (phase==2 || phase==3 || phase==4)) {
        // IOSurface matches the real IOBSD resource, published by bsd_autoconf.
        // Retain this actual object until that normal lifecycle boundary.
        pendingLegacyDisplay=display;return;
    }
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_legacy_display_checkpoint();
}
void native_legacy_display_late_probe(void);
extern void native_keystore_probe(void);
// IOKit's busy services while the registry is not quiet: the network configuration names interfaces only once IOKit is quiet (or after its
// 240 s limit), and the TimeSync clock manager waits for quiet too, so a service whose matching never ends holds up the network, TimeSync
// and everything waiting on them (macOS run28: en0 named after 240 s, WindowServer waiting on clocksyncd). Every 10 s for 10 minutes, while
// the root's busy count is not 0, the busy leaves (a busy service none of whose children is busy) are logged when the set changes: class,
// name, busy count, and whether the service's own matching has finished.
// [0] the latest busy set, [1..3] matching threads that are not idle, for the diagnostic page (BootLog.c).
extern "C" {char native_iokit_busy_text[4][192];}
extern "C" void tb710fu_software_aes_probe(void) __attribute__((weak_import));
extern "C" void tb710fu_network_stack_probe(void) __attribute__((weak_import));
extern "C" volatile int tb710fu_software_aes_state __attribute__((weak_import));
extern "C" volatile int tb710fu_netstack_state __attribute__((weak_import));
extern "C" volatile uint32_t tb710fu_netstack_opens __attribute__((weak_import));
extern "C" volatile uint32_t tb710fu_netstack_props __attribute__((weak_import));
extern "C" volatile uint32_t native_aes_registered __attribute__((weak_import));
extern "C" volatile uint32_t native_aes_kat_status __attribute__((weak_import));
extern "C" volatile uint32_t native_aes_completed __attribute__((weak_import));
extern "C" volatile uint32_t native_aes_nonce_key_uses __attribute__((weak_import));
namespace {
void busyReport(void *, wait_result_t) {
    char last[400] = "";
    bool quietReported = false;
    for (unsigned round = 1; round <= 60; ++round) {
        IOSleep(10000);
        IOService *root = IOService::getServiceRoot();
        const UInt32 busy = root ? root->getBusyState() : 0;
        const int aesState = &tb710fu_software_aes_state ? tb710fu_software_aes_state : 0;
        const unsigned aesReg = &native_aes_registered ? native_aes_registered : 0;
        const unsigned aesKat = &native_aes_kat_status ? native_aes_kat_status : 0;
        const int netState = &tb710fu_netstack_state ? tb710fu_netstack_state : 0;
        if (!busy) {
            if (!quietReported) {
                quietReported = true;
                char quiet[240];
                snprintf(quiet, sizeof quiet, "IOKit quiet at %us: aes=%d(reg=%u kat=%u ops=%u nonce=%u) netstack=%d(open=%u prop=%u)",
                         round * 10, aesState, aesReg, aesKat,
                         &native_aes_completed ? native_aes_completed : 0,
                         &native_aes_nonce_key_uses ? native_aes_nonce_key_uses : 0,
                         netState, &tb710fu_netstack_opens ? tb710fu_netstack_opens : 0,
                         &tb710fu_netstack_props ? tb710fu_netstack_props : 0);
                IOLog("%s\n", quiet);
                printf("%s\n", quiet);
                strlcpy(last, quiet, sizeof last);
                snprintf(native_iokit_busy_text[0], sizeof native_iokit_busy_text[0], "%u s %.170s", round * 10, quiet);
            }
        } else {
            char line[400];
            int at = snprintf(line, sizeof line, "IOKit busy %u aes=%d(reg=%u kat=%u) net=%d:", (unsigned)busy, aesState, aesReg, aesKat, netState);
            unsigned shown = 0;
            if (IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
                while (OSObject *object = it->getNextObject()) {
                    IOService *service = OSDynamicCast(IOService, object);
                    if (!service || !service->getBusyState()) continue;
                    bool busyChild = false;
                    if (OSIterator *children = service->getChildIterator(gIOServicePlane)) {
                        while (OSObject *child = children->getNextObject()) {
                            IOService *c = OSDynamicCast(IOService, child);
                            if (c && c->getBusyState()) {busyChild = true; break;}
                        }
                        children->release();
                    }
                    if (busyChild) continue;
                    if (at < (int)sizeof line - 2)
                        at += snprintf(line + at, sizeof line - at, " %s(%s,%u,%c)", service->getName(), service->getMetaClass()->getClassName(),
                                       (unsigned)service->getBusyState(), (service->getState() & kIOServiceMatchedState) ? 'm' : '-');
                    if (++shown >= 8) break;
                }
                it->release();
            }
            if (strcmp(line, last)) {
                IOLog("%s\n", line);
                strlcpy(last, line, sizeof last);
                snprintf(native_iokit_busy_text[0], sizeof native_iokit_busy_text[0], "%u s %.170s", round * 10, line);
            }
        }
        if (!busy && round > 3) break;
    }
    thread_terminate(current_thread());
}
}  // namespace

void native_legacy_display_late_probe(void) {
    // First: register SoftwareAES (IOAESAccelerator) so AppleImage4 finishes matching /defaults and IOKit goes quiet,
    // and IONetworkStack so configd's InterfaceNamer opens it and publishes IOKit-quiet to SCDynamicStore.
    if (tb710fu_software_aes_probe) tb710fu_software_aes_probe();
    if (tb710fu_network_stack_probe) tb710fu_network_stack_probe();
    {thread_t thread = nullptr; if (kernel_thread_start(busyReport, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);}
    native_keystore_probe();
    IOService *display=pendingLegacyDisplay;if(!display){native_legacy_display_checkpoint();return;}pendingLegacyDisplay=nullptr;
    native_legacy_surface_status=OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    // The IOSurface root service: iOS and iPadOS name it IOCoreSurfaceRoot; macOS leaves it unnamed, so its name is its class,
    // IOSurfaceRoot. IONameMatch takes either.
    OSDictionary *matching=OSDictionary::withCapacity(1);
    {
        const OSObject *names[]={OSString::withCString("IOCoreSurfaceRoot"),OSString::withCString("IOSurfaceRoot")};
        OSArray *list=names[0] && names[1]?OSArray::withObjects(names,2):nullptr;
        if(!matching || !list || !matching->setObject(gIONameMatchKey,list))OSSafeReleaseNULL(matching);
        OSSafeReleaseNULL(list);
        for(const OSObject *name:names)if(name)name->release();
    }
    IOService *surface=matching?IOService::waitForMatchingService(matching,5000000000ULL):nullptr;
    native_legacy_surface_found=surface!=nullptr;OSSafeReleaseNULL(surface);OSSafeReleaseNULL(matching);
    PE_Video video={};
    if(!native_legacy_surface_status && native_legacy_surface_found && !PE_current_console(&video)
        && video.v_baseAddr && video.v_width && video.v_height && video.v_depth==32
        && !video.v_rotate && video.v_width<=16384 && video.v_height<=16384
        && video.v_rowBytes>=video.v_width*4 && video.v_rowBytes<=UINT64_MAX/video.v_height) {
        native_legacy_video_base=video.v_baseAddr;native_legacy_video_bytes=video.v_rowBytes*video.v_height;
        // A real firmware framebuffer resource, with addresses and extent
        // obtained from the actual GOP handoff. It has no invented compatible,
        // display list, panel timing, GPU/fence completion or vendor registers.
        // A plain service: an IOPlatformDevice expects the platform expert as its provider (compareName calls it), not the resources.
        native_legacy_stage=4;IOService *nub=new IOService;
        native_legacy_nub=(uintptr_t)nub;bool nubAttached=false,nubStarted=false,attached=false,started=false;
        IORegistryEntry *displayTreeParent=nullptr;bool dtAttached=false;
        IOService *parent=IOService::getResourceService();
        IODeviceMemory *memory=IODeviceMemory::withRange(video.v_baseAddr,video.v_rowBytes*video.v_height);
        OSArray *ranges=OSArray::withCapacity(1);
        if(nub && memory && ranges && parent && nub->init()) {
            ranges->setObject(memory);nub->setDeviceMemory(ranges);nub->setName("NativeGOPFramebuffer");
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
            // macOS: the panel's density (12.4 inch, 3048 x 2032: 294 dots per inch), which the framebuffer reports as its dot pitch
            // and turns into the display's physical size. Without one WindowServer saw a 0 x 0 inch panel and made the unscaled
            // 3048 x 2032 mode the default (macOS run40); with it the default is the 2x mode, 1524 x 1016 points.
            {
                const uint32_t dotsPerInch=294;
                if(OSData *pitch=OSData::withBytes(&dotsPerInch,sizeof(dotsPerInch))){nub->setProperty("dot-pitch",pitch);pitch->release();}
            }
#endif
            nubAttached=nub->attach(parent);if(nubAttached)nubStarted=nub->start(parent);
            if(nubStarted) {
                unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
                if(phase==4) {
                    // This is the actually implemented GOP display subsystem,
                    // attached to its real firmware framebuffer memory resource.
                    // No Apple/vendor compatible or panel timing is supplied.
                    displayTreeParent=IORegistryEntry::fromPath("/arm-io",gIODTPlane);
                    const char type[]="display-subsystem";OSData *data=OSData::withBytes(type,sizeof(type));
                    if(displayTreeParent && data && nub->setProperty("device_type",data)) {
                        nub->setName("gop-display",gIODTPlane);dtAttached=nub->attachToParent(displayTreeParent,gIODTPlane);
                    }
                    OSSafeReleaseNULL(data);native_legacy_dt_attached=dtAttached;
                }
                if(phase==3) {
                    IOService *presenter=native_gop_presenter_create();bool presenterAttached=false;
                    if(presenter && presenter->init() && (presenterAttached=presenter->attach(nub)) && presenter->start(nub)) {
                        // Explicit own transport service only. The incomplete
                        // original framebuffer backend is never published.
                        activeGOPPresenter=presenter;activeGOPNub=nub;nub=nullptr;nubAttached=false;nubStarted=false;
                    } else {if(presenterAttached)presenter->detach(nub);OSSafeReleaseNULL(presenter);}
                } else {
                    SInt32 score=0;native_legacy_probe_match=(phase!=4 || dtAttached) && display->probe(nub,&score)==display;
                    if(native_legacy_probe_match)attached=display->attach(nub);
                    if(attached){native_legacy_stage=5;started=display->start(nub);native_legacy_start_result=started;}
                    if(started && phase==4) {
                        activeLegacyDisplay=display;activeGOPNub=nub;native_legacy_stage=10;
                        {
                            unsigned gpu=0;PE_parse_boot_argn("fb-gpu",&gpu,sizeof gpu);
                            if(gpu==1) {
                                IOService *handoff=native_gop_presenter_create();
                                // Not a child of the display subsystem's node: the original display code enumerates that node's children (int-075/077:
                                // SpringBoard found no display and crashed with the presenter attached there, registered or not).
                                IOService *home=IOService::getResourceService();
                                bool handoffAttached=false;
                                if(handoff && home)native_gop_presenter_set_source(handoff,nub);
                                if(handoff && home && handoff->init() && (handoffAttached=handoff->attach(home)) && handoff->start(home))gpuHandoffPresenter=handoff;
                                else {if(handoffAttached)handoff->detach(home);OSSafeReleaseNULL(handoff);}
                            }
                        }
                        finishUnitScalePolicy(true);
                        OSSafeReleaseNULL(displayTreeParent);
                        native_legacy_display_checkpoint();return;
                    }
                }
            }
        }
        native_legacy_stage=6;finishUnitScalePolicy(false);
        if(started)display->stop(nub);if(attached)display->detach(nub);
        if(dtAttached)nub->detachFromParent(displayTreeParent,gIODTPlane);
        if(nubStarted)nub->stop(parent);if(nubAttached)nub->detach(parent);
        OSSafeReleaseNULL(ranges);OSSafeReleaseNULL(memory);OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_legacy_display_checkpoint();
}
}
